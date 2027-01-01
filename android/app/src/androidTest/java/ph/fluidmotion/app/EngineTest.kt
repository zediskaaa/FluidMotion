package ph.fluidmotion.app

import android.graphics.Bitmap
import android.graphics.PixelFormat
import android.media.ImageReader
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.util.Collections
import kotlin.math.abs
import kotlin.math.sqrt

/**
 * Renders clips in which a white disc crosses a moving texture at constant speed. Its centre is at
 * 0.15 + 0.14 t of the width after t seconds, so every frame that was made up can be checked against the truth.
 */
@RunWith(AndroidJUnit4::class)
class EngineTest {
    private val context = InstrumentationRegistry.getInstrumentation().targetContext
    /** "-e short true" renders a fraction, for an emulator that has to translate the ARM code. */
    private val share = if (InstrumentationRegistry.getArguments().getString("short") == "true") 0.15 else 1.0
    private val folder = File(context.cacheDir, "test").apply { mkdirs() }

    private fun clip(name: String): Video {
        val file = File(folder, name)
        if (!file.exists()) InstrumentationRegistry.getInstrumentation().context.assets.open(name).use { from -> file.outputStream().use(from::copyTo) }
        val names = arrayOfNulls<String>(1)
        val d = Engine.probe(file.path, names)
        return Video(file.path, name, d[0].toInt(), d[1].toInt(), d[2], d[3], d[4].toInt(), d[5] != 0.0, d[6] != 0.0, names[0]!!)
    }

    private class Result(val video: Video, val numbers: DoubleArray, val encoder: String, val warning: String)

    private fun render(name: String, video: Video, settings: Settings, to: Double, speed: Double = 0.25, curve: Curve? = null): Result {
        val out = File(folder, "out_$name.mp4")
        val texts = arrayOfNulls<String>(2)
        val r = Engine.export(video.path, out.path, jobFor(video, settings, 0.0, to, speed, curve), { _, _, _, _ -> true }, texts)
        assertNotNull(r)
        Log.i("FluidTest", "$name: ${r!![0].toInt()} frames in ${"%.1f".format(r[1])} s = ${"%.1f".format(r[0] / r[1])} fps, ${r[3].toInt()}x${r[4].toInt()}, ${texts[0]}, ${out.length() / 1024} KB, [${texts[1]}]")
        return Result(clip("out_$name.mp4"), r, texts[0]!!, texts[1]!!)
    }

    /** Centres of the disc in `count` frames in a row, as fractions of the width. */
    private fun centres(video: Video, count: Int, fps: Double = 60.0): List<Double> {
        val bitmap = Bitmap.createBitmap(video.width, video.height, Bitmap.Config.ARGB_8888)
        val reader = Engine.openThumbnails(video.path, video.width, video.height, true)
        val band = IntArray(video.width * 20)
        try {
            return (0 until count).map { i ->
                assertTrue(Engine.thumbnail(reader, i / fps + 0.001, bitmap))
                bitmap.getPixels(band, 0, video.width, 0, video.height / 2 - 10, video.width, 20)
                // By brightness above the background, which finds the place to a fraction of a pixel.
                var sum = 0.0; var weight = 0.0
                for (k in band.indices) { val v = ((band[k] shr 8) and 255) - 170; if (v > 0) { sum += v * (k % video.width + 0.5); weight += v } }
                sum / weight / video.width
            }
        } finally { Engine.closeThumbnails(reader) }
    }

    private fun checkSmooth(name: String, r: Result, count: Int, where: (Int) -> Double) {
        val found = centres(r.video, count)
        val errors = found.mapIndexed { i, x -> (x - where(i)) * r.video.width }
        val steps = found.zipWithNext { a, b -> (b - a) * r.video.width }
        val wanted = (0 until count - 1).map { (where(it + 1) - where(it)) * r.video.width }
        val worst = errors.maxOf { abs(it) }
        val uneven = steps.zip(wanted) { a, b -> abs(a - b) }.max()
        Log.i("FluidTest", "$name: position off by at most ${"%.2f".format(worst)} px, typically ${"%.2f".format(sqrt(errors.sumOf { it * it } / count))} px; step ${"%.2f".format(wanted.average())} px, off by at most ${"%.2f".format(uneven)} px; frames standing still: ${steps.zip(wanted).count { (a, b) -> a < b * 0.3 }}")
        assertTrue("position $worst", worst < 1.0)
        assertTrue("steps $uneven", uneven < 0.6)
    }

    @Test fun smoothWithTheEncoderOfTheApp() {
        val r = render("software", clip("hd720.mp4"), Settings(auto = false, quality = 2, encoder = 1), share)
        assertEquals("", r.warning)
        assertEquals("libx264", r.encoder)
        assertEquals(240 * share, r.numbers[0], 0.5)
        assertEquals(60.0, r.video.frameRate, 0.01)
        assertEquals(4 * share, r.video.duration, 0.02)
        assertEquals(4 * share, r.numbers[6], 0.1)
        checkSmooth("software", r, (230 * share).toInt()) { 0.15 + 0.14 * it / 60 * 0.25 }
    }

    @Test fun smoothWithTheEncoderOfThePhone() {
        val r = render("automatic", clip("full1080.mp4"), Settings(), 0.5 * share)
        assertEquals("", r.warning)
        assertEquals(1920, r.video.width)
        assertEquals(1080, r.video.height)
        checkSmooth("automatic", r, (110 * share).toInt()) { 0.15 + 0.14 * it / 60 * 0.25 }
    }

    @Test fun blocksAreSmoothToo() = checkSmooth("blocks", render("blocks", clip("hd720.mp4"), Settings(auto = false, mode = 1), 0.5 * share), (110 * share).toInt()) { 0.15 + 0.14 * it / 60 * 0.25 }

    @Test fun keyframesSlowOnlyTheirPart() {
        val clip = clip("hd720.mp4")
        val curve = Curve.flat(clip.duration).addMark(0.5).addMark(1.0).setSpeed(1, 0.25)
        val job = jobFor(clip, Settings(), 0.0, 1.5, 1.0, curve)
        val r = render("keyframes", clip, Settings(), 1.5, 1.0, curve)
        assertEquals("", r.warning)
        assertTrue(Plan(job).length > 2.2)
        checkSmooth("keyframes", r, r.numbers[0].toInt() - 5) { 0.15 + 0.14 * Engine.sourceAt(job, it / 60.0) }
    }

    @Test fun rotatedVideoComesOutUpright() {
        val clip = clip("rotated.mp4")
        assertEquals(720, clip.width)
        assertEquals(1280, clip.height)
        val r = render("rotated", clip, Settings(), 0.3 * share)
        assertEquals("", r.warning)
        assertEquals(720, r.video.width)
        assertEquals(1280, r.video.height)
    }

    @Test fun tenBitStaysTenBit() {
        val clip = clip("hdr10bit.mp4")
        assertEquals(10, clip.bitDepth)
        val r = render("tenbit", clip, Settings(), 0.3 * share)
        assertEquals("", r.warning)
        assertEquals("hevc", r.video.codec)
        assertEquals(10, r.video.bitDepth)
    }

    @Test fun cancellingLeavesNothingBehind() {
        val clip = clip("hd720.mp4")
        val out = File(folder, "cancelled.mp4")
        assertNull(Engine.export(clip.path, out.path, jobFor(clip, Settings(), 0.0, 1.0, 0.25, null), { done, _, _, _ -> done < 10 }, arrayOfNulls(2)))
        assertFalse(out.exists())
    }

    @Test fun curvesSurviveTheTrip() {
        val curve = Curve.flat(10.0).addMark(2.0).addMark(4.0).setSpeed(1, 0.1).setRamps(1, 0.5, 0.2)
        assertEquals(listOf(2.0, 4.0), curve.marks)
        assertEquals(0.1, curve.speed(1), 1e-9)
        assertEquals(0.5, curve.rampIn(1), 1e-9)
        assertEquals(1.0, curve.speed(0), 1e-9)
        assertEquals(0, curve.markAt(2.01))
        assertEquals(1, curve.partAt(3.0))
        assertEquals(Curve.flat(10.0), curve.clearPart(1))
        assertNotNull(curve.addSlowPart(0.0, 10.0, 7.0, 0.25))
    }

    /** Counts when pictures really arrive at a surface. */
    @Test fun previewKeepsItsPace() {
        val clip = clip("hd720.mp4")
        val times = Collections.synchronizedList(mutableListOf<Long>())
        val thread = HandlerThread("images").apply { start() }
        val images = ImageReader.newInstance(960, 540, PixelFormat.RGBX_8888, 4)
        images.setOnImageAvailableListener({ it.acquireLatestImage()?.let { image -> times += System.nanoTime(); image.close() } }, Handler(thread.looper))
        val player = Engine.createPlayer()
        try {
            Engine.setSurface(player, images.surface)
            Engine.setSource(player, clip.path)
            Engine.setJob(player, jobFor(clip, Settings(), 0.0, clip.duration, 0.25, null))
            repeat(2) { round ->        // the second time with what was learnt in the first
                times.clear()
                Engine.play(player, 0.5)
                Thread.sleep(5000)
                val s = Engine.statistics(player)
                val at = Engine.position(player)
                Engine.pause(player)
                assertNull(Engine.takeError(player))
                val gaps = times.toList().zipWithNext { a, b -> (b - a) / 1e6 }.drop(5)
                Log.i("FluidTest", "preview $round: ${s[0].toInt()} shown, ${s[1].toInt()} skipped, ${s[2].toInt()} waits, aims at ${s[3]} fps, next size ${s[4].toInt()}x${s[5].toInt()}, reached ${"%.2f".format(at)} s, gaps ${"%.1f".format(gaps.average())} ms, longest ${"%.0f".format(gaps.maxOrNull() ?: -1.0)} ms")
                assertTrue("only ${times.size} pictures", times.size > 20)
                assertTrue(at > 0.6)
            }
        } finally {
            Engine.setSurface(player, null)
            Engine.destroyPlayer(player)
            thread.quitSafely()
            images.close()
        }
    }
}
