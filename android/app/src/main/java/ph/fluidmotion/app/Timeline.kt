package ph.fluidmotion.app

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.systemGestureExclusion
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableDoubleStateOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.RoundRect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withContext
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.ln
import kotlin.math.log2
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.roundToLong

private enum class Grab { Seek, TrimIn, TrimOut, Key, Part, Zoom }

private val STEPS = listOf(0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0, 1800.0, 3600.0)

/** Neutral at normal speed, more purple the slower it gets. */
private fun speedColor(speed: Double): Color {
    val slow = (ln(speed) / ln(MIN_SPEED)).toFloat()
    return if (slow < 0.005f) Look.raised else lerp(Color(0xFF3B335E), Color(0xFF8A5CF0), slow.coerceIn(0f, 1f))
}

/** Thumbnails, trim handles and playhead, and below them on the same time axis the speed keyframes. Two fingers zoom. */
@Composable
fun Timeline(model: EditorModel, video: Video, modifier: Modifier = Modifier) {
    val density = LocalDensity.current.density
    val measurer = rememberTextMeasurer()
    val pictures = remember(video) { mutableStateMapOf<Long, ImageBitmap>() }
    var viewStart by remember(video) { mutableDoubleStateOf(0.0) }
    var viewSpan by remember(video) { mutableDoubleStateOf(max(video.duration, 0.05)) }
    var size by remember { mutableStateOf(IntSize.Zero) }

    val margin = 18 * density; val ruler = 20 * density; val stripHeight = 54 * density; val laneTop = ruler + stripHeight + 10 * density; val laneHeight = 32 * density; val handle = 12 * density
    val width = max(1f, size.width - 2 * margin)
    fun xAt(t: Double) = margin + ((t - viewStart) / viewSpan * width).toFloat()
    fun timeAt(x: Float) = (viewStart + (x - margin) / width * viewSpan).coerceIn(0.0, video.duration)
    val pictureWidth = (stripHeight * video.width / video.height).coerceIn(20 * density, 110 * density)
    // Powers of two, so zooming and moving reuse pictures.
    val step = if (size.width == 0) 0.0 else 2.0.pow(ceil(log2(viewSpan / (width / pictureWidth))))

    LaunchedEffect(video, step, (viewStart / max(step, 1e-3)).toInt(), size.width) {
        if (step <= 0) return@LaunchedEffect
        delay(120)
        val missing = generateSequence(floor(viewStart / step) * step) { it + step }.takeWhile { it < viewStart + viewSpan }.map { (it * 1000).roundToLong() }.filter { it !in pictures }.toList()
        if (missing.isEmpty()) return@LaunchedEffect
        val h = stripHeight.toInt().coerceAtLeast(2) and 1.inv()
        val w = (h.toDouble() * video.width / video.height).toInt().coerceAtLeast(2) and 1.inv()
        withContext(Dispatchers.IO) {
            // Unreadable videos are reported by the preview. Here the pictures just stay away.
            val reader = runCatching { Engine.openThumbnails(video.path, w, h, step < 3) }.getOrDefault(0L)
            if (reader == 0L) return@withContext
            try {
                for (ms in missing) {
                    if (!isActive) break
                    val bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
                    if (runCatching { Engine.thumbnail(reader, ms / 1000.0, bitmap) }.getOrDefault(false)) withContext(Dispatchers.Main) {
                        if (pictures.size > 400) pictures.clear()
                        pictures[ms] = bitmap.asImageBitmap()
                    }
                }
            } finally { Engine.closeThumbnails(reader) }
        }
    }
    LaunchedEffect(model.playing) {
        // Follows the playhead while zoomed in.
        while (model.playing) {
            if (model.position !in viewStart..viewStart + viewSpan) viewStart = (model.position - viewSpan * 0.1).coerceIn(0.0, max(0.0, video.duration - viewSpan))
            delay(100)
        }
    }

    Canvas(
        // The ends of the video are at the edges of the screen, where a swipe would otherwise mean "back".
        modifier.fillMaxWidth().height(if (model.curved) 124.dp else 82.dp).systemGestureExclusion().onSizeChanged { size = it }.semantics { contentDescription = "Timeline" }
            .pointerInput(video) {
                awaitEachGesture {
                    val down = awaitFirstDown()
                    down.consume()
                    val at = down.position
                    val start = model.curve
                    val reach = 24 * density
                    var grab = Grab.Seek
                    var index = -1
                    val fromIn = at.x - xAt(model.trimIn); val fromOut = at.x - xAt(model.trimOut)
                    if (at.y < ruler) Unit
                    else if (model.curved && at.y > laneTop - 5 * density) {
                        val key = start.marks.indices.minByOrNull { abs(xAt(start.marks[it]) - at.x) }
                        if (key != null && abs(xAt(start.marks[key]) - at.x) < reach) { grab = Grab.Key; index = key }
                        else start.partAt(timeAt(at.x)).let { if (start.enclosed(it) && start.speed(it) < 1) { grab = Grab.Part; index = it } }
                    }
                    // The handles stand outside of the range. Inside, little of it counts, so that the playhead can be moved to the edge.
                    else if (fromIn in -reach..8 * density && (fromOut < -reach || -fromIn > fromOut)) grab = Grab.TrimIn
                    else if (fromOut in -8 * density..reach) grab = Grab.TrimOut

                    model.endEdit()
                    when (grab) {
                        Grab.Key -> model.seek(start.marks[index])
                        Grab.Seek, Grab.Part -> model.seek(timeAt(at.x))
                        else -> Unit
                    }
                    var moved = false
                    var spread = 0f; var middle = 0f
                    while (true) {
                        val event = awaitPointerEvent()
                        val fingers = event.changes.filter { it.pressed }
                        event.changes.forEach { it.consume() }
                        if (fingers.isEmpty()) break
                        if (fingers.size >= 2) {
                            val a = fingers[0].position.x; val b = fingers[1].position.x
                            val newSpread = max(abs(a - b), 30 * density); val newMiddle = (a + b) / 2
                            if (grab != Grab.Zoom) grab = Grab.Zoom
                            else {
                                val held = viewStart + (middle - margin) / width * viewSpan
                                viewSpan = (viewSpan * spread / newSpread).coerceIn(min(0.5, video.duration), video.duration)
                                viewStart = (held - (newMiddle - margin) / width * viewSpan).coerceIn(0.0, max(0.0, video.duration - viewSpan))
                            }
                            spread = newSpread; middle = newMiddle
                            continue
                        }
                        val x = fingers[0].position.x
                        if (!moved && abs(x - at.x) < 4 * density) continue
                        moved = true
                        val by = ((x - at.x) / width * viewSpan)
                        when (grab) {
                            Grab.Seek -> model.seek(timeAt(x))
                            Grab.TrimIn -> model.trim(timeAt(x - fromIn), model.trimOut)
                            Grab.TrimOut -> model.trim(model.trimIn, timeAt(x - fromOut))
                            Grab.Key -> model.dragKeyframe(start, index, by)
                            Grab.Part -> model.dragPart(start, index, by, timeAt(at.x))
                            Grab.Zoom -> Unit       // one of two fingers was lifted
                        }
                    }
                    model.endEdit()
                }
            },
    ) {
        if (size.width == 0) return@Canvas
        val small = TextStyle(Look.muted, 11.sp)
        // Ruler
        val major = STEPS.firstOrNull { it / viewSpan * width >= 64 * density } ?: 7200.0
        var t = ceil(viewStart / major) * major
        while (t <= viewStart + viewSpan + 1e-9) {
            val x = xAt(t)
            drawLine(Look.faint, Offset(x, ruler - 5 * density), Offset(x, ruler - density), density)
            if (x + 40 * density < size.width) drawText(measurer, if (major < 1) String.format(java.util.Locale.ROOT, "%.1f", t) else formatTime(t, false), Offset(x + 4 * density, 0f), small)
            t += major
        }
        // Thumbnails
        val strip = Rect(margin, ruler, margin + width, ruler + stripHeight)
        clipPath(Path().apply { addRoundRect(RoundRect(strip, CornerRadius(6 * density))) }) {
            drawRect(Look.raised, strip.topLeft, strip.size)
            var at = floor(viewStart / step) * step
            val cell = (step / viewSpan * width).toFloat()
            while (at < viewStart + viewSpan) {
                pictures[(at * 1000).roundToLong()]?.let { picture ->
                    // Fills the cell, cropping the picture rather than stretching it.
                    val scale = max(cell / picture.width, stripHeight / picture.height)
                    val w = (cell / scale).toInt().coerceIn(1, picture.width); val h = (stripHeight / scale).toInt().coerceIn(1, picture.height)
                    drawImage(picture, IntOffset((picture.width - w) / 2, (picture.height - h) / 2), IntSize(w, h), IntOffset(xAt(at).roundToInt(), ruler.roundToInt()), IntSize(ceil(cell).toInt() + 1, ceil(stripHeight).toInt()))
                }
                at += step
            }
            val shade = Color(0xCD0C0C0F)
            drawRect(shade, strip.topLeft, Size(max(0f, xAt(model.trimIn) - strip.left), stripHeight))
            drawRect(shade, Offset(xAt(model.trimOut), ruler), Size(max(0f, strip.right - xAt(model.trimOut)), stripHeight))
        }
        if (model.curved) drawLane(model, Rect(margin, laneTop, margin + width, laneTop + laneHeight), density, ::xAt, ::timeAt) { text, color -> measurer.measure(text, TextStyle(color, 12.sp)) }

        // Trim range
        val left = xAt(model.trimIn); val right = xAt(model.trimOut)
        clipRect(margin - handle - density, 0f, margin + width + handle + density, size.height.toFloat()) {
            for (y in listOf(strip.top, strip.bottom)) drawLine(Look.accent, Offset(left, y), Offset(right, y), 1.5f * density)
            for (x in listOf(left - handle, right)) {
                drawRoundRect(Look.accent, Offset(x, strip.top - density), Size(handle, stripHeight + 2 * density), CornerRadius(4 * density))
                drawLine(Look.onAccent, Offset(x + handle / 2, strip.center.y - 8 * density), Offset(x + handle / 2, strip.center.y + 8 * density), 2 * density)
            }
        }
        // Playhead
        val x = xAt(model.position)
        if (x in margin - 1..margin + width + 1) {
            drawRect(Color.White, Offset(x - density, ruler - 4 * density), Size(2 * density, size.height - ruler + 4 * density))
            drawPath(Path().apply { moveTo(x - 7 * density, ruler - 14 * density); lineTo(x + 7 * density, ruler - 14 * density); lineTo(x + 7 * density, ruler - 8 * density); lineTo(x, ruler - density); lineTo(x - 7 * density, ruler - 8 * density); close() }, Color.White)
        }
    }
}

private fun DrawScope.drawLane(model: EditorModel, lane: Rect, unit: Float, xAt: (Double) -> Float, timeAt: (Float) -> Double, measure: (String, Color) -> androidx.compose.ui.text.TextLayoutResult) {
    val curve = model.curve
    clipPath(Path().apply { addRoundRect(RoundRect(lane, CornerRadius(6 * unit))) }) {
        val slice = 2 * unit
        val count = (lane.width / slice).toInt() + 1
        curve.sample(timeAt(lane.left), timeAt(lane.right), count).forEachIndexed { i, speed -> drawRect(speedColor(speed), Offset(lane.left + i * slice, lane.top), Size(slice + 1, lane.height)) }
        for (part in 0 until curve.parts) {
            val from = max(lane.left, xAt(curve.start(part))); val to = min(lane.right, xAt(curve.end(part)))
            val speed = curve.speed(part)
            val text = measure(if (curve.marks.isEmpty()) "No keyframes yet" else formatSpeed(speed), if (speed < 1) Look.text else Look.muted)
            if (to - from > text.size.width + 12 * unit) drawText(text, topLeft = Offset((from + to - text.size.width) / 2, lane.center.y - text.size.height / 2f))
        }
        val shade = Color(0xAA0C0C0F)
        drawRect(shade, lane.topLeft, Size(max(0f, xAt(model.trimIn) - lane.left), lane.height))
        drawRect(shade, Offset(xAt(model.trimOut), lane.top), Size(max(0f, lane.right - xAt(model.trimOut)), lane.height))
        model.activePart?.let {
            val from = max(lane.left + unit, xAt(curve.start(it))); val to = min(lane.right - unit, xAt(curve.end(it)))
            if (to > from) drawRoundRect(Look.accent, Offset(from, lane.top + unit), Size(to - from, lane.height - 2 * unit), CornerRadius(5 * unit), Stroke(2 * unit))
        }
    }
    val here = model.keyframeHere
    for (i in curve.marks.indices.sortedBy { it == here }) {
        val x = xAt(curve.marks[i])
        if (x !in lane.left - 2..lane.right + 2) continue
        val r = (if (i == here) 10 else 8) * unit
        val diamond = Path().apply { moveTo(x, lane.center.y - r); lineTo(x + r, lane.center.y); lineTo(x, lane.center.y + r); lineTo(x - r, lane.center.y); close() }
        drawPath(diamond, if (i == here) Look.warning else Look.text)
        drawPath(diamond, Look.window, style = Stroke(1.5f * unit))
    }
}
