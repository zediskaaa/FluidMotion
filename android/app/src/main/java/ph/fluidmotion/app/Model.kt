package ph.fluidmotion.app

import android.content.Context
import java.util.Locale
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.exp
import kotlin.math.floor
import kotlin.math.ln
import kotlin.math.min
import kotlin.math.round

const val MIN_SPEED = 0.05
const val DEFAULT_SPEED = 0.25
val SPEEDS = listOf(1.0, 0.5, 0.25, 0.1)

data class Video(
    val path: String, val name: String, val width: Int, val height: Int, val frameRate: Double, val duration: Double,
    val bitDepth: Int, val hasAudio: Boolean, val interlaced: Boolean, val codec: String,
) {
    val minimumTrim get() = min(duration, maxOf(0.05, 2 / maxOf(frameRate, 1.0)))
}

/** Keyframes and the speed between them. Every change makes a new one, which is what undo keeps. */
class Curve(val data: DoubleArray) {
    val duration get() = data[0]
    val marks: List<Double> = data.slice(2 until 2 + data[1].toInt())
    val parts get() = marks.size + 1
    private val ramps by lazy { Engine.curveRamps(data) }

    fun start(part: Int) = if (part > 0) marks[part - 1] else 0.0
    fun end(part: Int) = if (part < marks.size) marks[part] else duration
    fun length(part: Int) = end(part) - start(part)
    fun speed(part: Int) = data[2 + marks.size + 3 * part]
    fun rampIn(part: Int) = ramps[2 * part]
    fun rampOut(part: Int) = ramps[2 * part + 1]
    fun enclosed(part: Int) = part > 0 && part < marks.size
    fun markAt(time: Double): Int? = Engine.locate(data, time)[0].takeIf { it >= 0 }
    fun partAt(time: Double): Int = Engine.locate(data, time)[1]
    fun sample(from: Double, to: Double, count: Int): DoubleArray = Engine.sampleCurve(data, from, to, count)
    /** A slow part next to a faster one has a ramp that can be dragged. */
    fun hasRamp(part: Int, second: Boolean): Boolean {
        val other = if (second) part + 1 else part - 1
        return other in 0 until parts && length(other) >= MIN_GAP && speed(other) > speed(part)
    }

    private fun edit(what: Int, a: Double = 0.0, b: Double = 0.0, c: Double = 0.0, d: Double = 0.0) = Engine.editCurve(data, what, a, b, c, d)?.let(::Curve)
    fun addMark(time: Double) = edit(0, time)!!
    fun removeMark(mark: Int) = edit(1, mark.toDouble())!!
    fun moveMark(mark: Int, time: Double) = edit(2, mark.toDouble(), time)!!
    fun moveBy(part: Int, seconds: Double) = edit(3, part.toDouble(), seconds)!!
    fun setSpeed(part: Int, speed: Double) = edit(4, part.toDouble(), speed)!!
    fun setRamps(part: Int, rampIn: Double, rampOut: Double) = edit(5, part.toDouble(), rampIn, rampOut)!!
    fun clearPart(part: Int) = edit(6, part.toDouble())!!
    fun preset(preset: Int, from: Double, to: Double) = edit(7, preset.toDouble(), from, to)!!
    fun addSlowPart(from: Double, to: Double, time: Double, speed: Double) = edit(8, from, to, time, speed)
    fun scaled(duration: Double) = edit(9, duration)!!

    override fun equals(other: Any?) = other is Curve && data.contentEquals(other.data)
    override fun hashCode() = data.contentHashCode()

    companion object {
        const val MIN_GAP = 0.02
        fun flat(duration: Double) = Curve(doubleArrayOf(duration, 0.0, 1.0, 0.3, 0.3))
    }
}

/** What the controls say. Numbers are positions in the lists that are shown, in the order the engine uses. */
data class Settings(
    val auto: Boolean = true,
    val mode: Int = 0,
    val quality: Int = 1,
    val artifacts: Int = 60,
    val scene: Boolean = true,
    val sensitivity: Int = 50,
    val fps: Double = 60.0,
    val shortSide: Int = 0,
    val codec: Int = 0,
    val encoder: Int = 0,
    val encodeSpeed: Int = 1,
    val encodeQuality: Int = 80,
    val audio: Int = 0,
) {
    fun save(context: Context, speed: Double) = preferences(context).edit()
        .putBoolean("auto", auto).putInt("mode", mode).putInt("quality", quality).putInt("artifacts", artifacts).putBoolean("scene", scene)
        .putInt("sensitivity", sensitivity).putFloat("fps", fps.toFloat()).putInt("codec", codec).putInt("encoder", encoder)
        .putInt("encodeSpeed", encodeSpeed).putInt("encodeQuality", encodeQuality).putInt("audio", audio).putFloat("speed", speed.toFloat()).apply()

    companion object {
        private fun preferences(context: Context) = context.getSharedPreferences("settings", Context.MODE_PRIVATE)
        fun load(context: Context): Settings {
            val p = preferences(context)
            val d = Settings()
            return Settings(
                p.getBoolean("auto", true), p.getInt("mode", d.mode).coerceIn(0, 3), p.getInt("quality", d.quality).coerceIn(0, 2), p.getInt("artifacts", d.artifacts),
                p.getBoolean("scene", true), p.getInt("sensitivity", d.sensitivity), FRAME_RATES.minBy { abs(it - p.getFloat("fps", 60f)) }, 0, p.getInt("codec", 0).coerceIn(0, 1),
                p.getInt("encoder", 0).coerceIn(0, 2), p.getInt("encodeSpeed", 1).coerceIn(0, 2), p.getInt("encodeQuality", d.encodeQuality), p.getInt("audio", 0).coerceIn(0, 2),
            )
        }
        fun loadSpeed(context: Context) = roundTo(preferences(context).getFloat("speed", DEFAULT_SPEED.toFloat()).toDouble(), 100).coerceIn(MIN_SPEED, 1.0)
    }
}

val FRAME_RATES = listOf(24000 / 1001.0, 24.0, 25.0, 30000 / 1001.0, 30.0, 50.0, 60000 / 1001.0, 60.0, 120.0, 240.0)

/** Everything about one render as the numbers the engine reads, see JobField in jni.cpp. */
fun jobFor(video: Video, settings: Settings, from: Double, to: Double, speed: Double, curve: Curve?): DoubleArray {
    fun Boolean.n() = if (this) 1.0 else 0.0
    return with(settings) {
        doubleArrayOf(
            auto.n(), from, to, (curve != null).n(), speed, mode.toDouble(), quality.toDouble(), artifacts.toDouble(), scene.n(), sensitivity.toDouble(), fps,
            shortSide.toDouble(), codec.toDouble(), encoder.toDouble(), encodeSpeed.toDouble(), encodeQuality.toDouble(), audio.toDouble(),
            video.width.toDouble(), video.height.toDouble(), video.frameRate, video.bitDepth.toDouble(),
        ) + (curve?.data ?: DoubleArray(0))
    }
}

/** What a job comes to, worked out by the engine. */
class Plan(job: DoubleArray) {
    private val d = Engine.describe(job)
    val length get() = d[0]
    val frames get() = d[1].toLong()
    val fps get() = d[2]
    val highQuality get() = d[3] == 2.0
    val hevc get() = d[4] == 1.0
    /** Below two, most of what is shown is estimated. */
    val realFrames get() = d[5]
}

/** How slow motion comes and goes: ramps as fractions of the part, or the default for new parts. */
enum class Shape(val label: String, val rampIn: Double, val rampOut: Double) {
    Smooth("Smooth", -1.0, -1.0), Round("Round", 0.5, 0.5), Instant("Instant", 0.0, 0.0), Drop("Drop, then speed up", 0.0, 0.75), Snap("Slow down, then snap back", 0.75, 0.0);

    fun ramps(length: Double) = if (rampIn < 0) min(0.3, length / 4).let { it to it } else rampIn * length to rampOut * length
}

val PRESETS = listOf(
    "Hero" to "One slow part in the middle", "Bullet" to "A sudden, very slow moment", "Montage" to "Two slow parts",
    "Pulse" to "Three short dips", "Slow start" to "Slow, then normal", "Slow end" to "Normal, then slow",
)

fun roundTo(value: Double, steps: Int) = round(value * steps) / steps
/** The speed slider is logarithmic, so that 0.05 to 0.1 gets as much room as 0.5 to 1. */
fun speedFromSlider(x: Float) = roundTo(MIN_SPEED * exp(x * ln(1 / MIN_SPEED)), 100).coerceIn(MIN_SPEED, 1.0)
fun sliderFromSpeed(speed: Double) = (ln(speed / MIN_SPEED) / ln(1 / MIN_SPEED)).toFloat()
fun snapSpeed(speed: Double): Double {
    val v = speed.coerceIn(MIN_SPEED, 1.0)
    return SPEEDS.firstOrNull { abs(ln(v / it)) < 0.05 } ?: roundTo(v, 100)
}
/** A speed at which enough real frames are left. */
fun saferSpeed(frameRate: Double) = min(1.0, ceil(3 / frameRate * 20) / 20)

fun formatSpeed(speed: Double) = String.format(Locale.ROOT, "%.2f×", speed)
fun formatRate(fps: Double): String = String.format(Locale.ROOT, "%.3f", fps).trimEnd('0').trimEnd('.')
fun formatTime(seconds: Double, fractions: Boolean = true): String {
    val total = if (fractions) floor(maxOf(0.0, seconds) * 100 + 0.5).toLong() else floor(maxOf(0.0, seconds) + 0.5).toLong() * 100
    val h = total / 360000; val m = total / 6000 % 60; val s = total / 100 % 60
    val text = if (h > 0) String.format(Locale.ROOT, "%d:%02d:%02d", h, m, s) else String.format(Locale.ROOT, "%d:%02d", m, s)
    return if (fractions) text + String.format(Locale.ROOT, ".%02d", total % 100) else text
}
