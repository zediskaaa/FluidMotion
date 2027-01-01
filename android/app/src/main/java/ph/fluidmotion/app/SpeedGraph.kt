package ph.fluidmotion.app

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.abs
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow

/** Where the part is drawn. It fills most of the width; a little of its surroundings shows that they stay as they are. */
private class Axes(val area: Rect, val curve: Curve, val part: Int) {
    fun x(t: Double) = area.left + area.width * (0.12f + 0.76f * ((t - curve.start(part)) / curve.length(part)).toFloat())
    fun time(x: Float) = curve.start(part) + ((x - area.left) / area.width - 0.12) / 0.76 * curve.length(part)
    // Logarithmic, so 0.05 to 0.1 gets as much room as 0.5 to 1.
    fun y(speed: Double) = area.top + area.height * (ln(speed) / ln(MIN_SPEED)).toFloat()
    fun speed(y: Float) = MIN_SPEED.pow(((y - area.top) / area.height).coerceIn(0f, 1f).toDouble())
    fun handle(second: Boolean) = Offset(x(if (second) curve.end(part) - curve.rampOut(part) else curve.start(part) + curve.rampIn(part)), y(curve.speed(part)))
}

/** The active part: its line up and down is the speed, the yellow handles sideways make the change gradual or sudden. */
@Composable
fun SpeedGraph(model: EditorModel) {
    val shape = RoundedCornerShape(8.dp)
    Box(Modifier.fillMaxWidth().height(150.dp).background(Look.window, shape).border(1.dp, Look.line, shape), Alignment.Center) {
        val part = model.activePart
        if (part == null) {
            val text = when (model.curve.marks.size) {
                0 -> "Press ◆+ where slow motion should start, and again where it should end. Then choose its speed."
                1 -> "Now go to where slow motion should end and press ◆+ again."
                else -> "Normal speed outside of the keyframes. Tap a part between two keyframes to change it."
            }
            Text(text, Modifier.padding(24.dp), Look.muted, fontSize = 14.sp, textAlign = TextAlign.Center)
            return@Box
        }
        val curve = model.curve
        val now by rememberUpdatedState(part)
        val measurer = rememberTextMeasurer()
        Canvas(Modifier.fillMaxSize().semantics { contentDescription = "Speed graph" }.pointerInput(Unit) {
            fun axes() = Axes(Rect(8.dp.toPx(), 14.dp.toPx(), size.width - 8.dp.toPx(), size.height - 20.dp.toPx()), model.curve, now)
            awaitEachGesture {
                val down = awaitFirstDown()
                val a = axes()
                fun distance(second: Boolean) = if (a.curve.hasRamp(a.part, second)) (a.handle(second) - down.position).getDistance() else Float.MAX_VALUE
                val toIn = distance(false); val toOut = distance(true)
                val ramp = min(toIn, toOut) < 30.dp.toPx()
                // Away from the line and the handles the finger scrolls the page.
                val at = a.time(down.position.x)
                if (!ramp && abs(a.y(a.curve.sample(at, at, 2)[0]) - down.position.y) > 24.dp.toPx()) return@awaitEachGesture
                down.consume()
                model.endEdit()
                // Both at the same place: the side tells which one is meant.
                val second = if (abs(toIn - toOut) < 1) down.position.x > a.handle(false).x else toOut < toIn
                val offset = (if (ramp) a.handle(second) else Offset(0f, a.y(a.curve.speed(a.part)))) - down.position
                while (true) {
                    val change = awaitPointerEvent().changes.first()
                    change.consume()
                    if (!change.pressed) break
                    val p = change.position + offset
                    val b = axes()
                    if (b.part != a.part) break
                    if (!ramp) { if (abs(change.position.y - down.position.y) > 3.dp.toPx()) model.chooseSpeed(snapSpeed(b.speed(p.y))) }
                    else {
                        val length = b.curve.length(b.part); val at = b.time(p.x) - b.curve.start(b.part)
                        val rampIn = b.curve.rampIn(b.part); val rampOut = b.curve.rampOut(b.part)
                        if (second) model.setRamps(rampIn, (length - at).coerceIn(0.0, max(0.0, length - rampIn))) else model.setRamps(at.coerceIn(0.0, max(0.0, length - rampOut)), rampOut)
                    }
                }
                model.endEdit()
            }
        }) {
            val unit = density
            val a = Axes(Rect(8 * unit, 14 * unit, size.width - 8 * unit, size.height - 20 * unit), curve, part)
            val small = TextStyle(Look.muted, 11.sp)
            for (v in listOf(1.0, 0.5, 0.25, 0.1, 0.05)) {
                drawLine(Look.line, Offset(a.area.left, a.y(v)), Offset(a.area.right, a.y(v)), unit)
                if (v > 0.05) drawText(measurer, formatRate(v) + "×", Offset(a.area.left, a.y(v)), small)
            }
            val from = a.x(curve.start(part)); val to = a.x(curve.end(part))
            val first = max(a.area.left, a.x(0.0)); val last = min(a.area.right, a.x(curve.duration))
            val points = curve.sample(a.time(first), a.time(last), 240).mapIndexed { i, speed -> Offset(first + (last - first) * i / 239, a.y(speed)) }
            val line = Path().apply { points.forEachIndexed { i, p -> if (i == 0) moveTo(p.x, p.y) else lineTo(p.x, p.y) } }
            val below = Path().apply { addPath(line); lineTo(last, a.area.bottom); lineTo(first, a.area.bottom); close() }
            clipRect(from, 0f, to, size.height) { drawPath(below, Brush.verticalGradient(listOf(Look.accent.copy(alpha = 0.31f), Look.accent.copy(alpha = 0.05f)), a.area.top, a.area.bottom)) }
            drawPath(line, Color(0xFF5D5A6C), style = Stroke(2 * unit, join = StrokeJoin.Round))
            clipRect(from - unit, 0f, to + unit, size.height) { drawPath(line, Look.accent, style = Stroke(2.5f * unit, join = StrokeJoin.Round)) }
            for (x in listOf(from, to)) {
                val y = a.area.bottom + 9 * unit
                drawLine(Look.faint, Offset(x, a.area.top), Offset(x, y - 6 * unit), unit, pathEffect = PathEffect.dashPathEffect(floatArrayOf(4 * unit, 4 * unit)))
                drawPath(Path().apply { moveTo(x, y - 5 * unit); lineTo(x + 5 * unit, y); lineTo(x, y + 5 * unit); lineTo(x - 5 * unit, y); close() }, Look.text)
            }
            val y = a.y(curve.speed(part))
            val label = measurer.measure(formatSpeed(curve.speed(part)), TextStyle(Look.text, 12.sp))
            drawText(label, topLeft = Offset((from + to - label.size.width) / 2, if (y > a.area.center.y) y - label.size.height - 5 * unit else y + 5 * unit))
            for (second in listOf(false, true)) if (curve.hasRamp(part, second)) drawCircle(Look.warning, 8 * unit, a.handle(second))
        }
    }
}

/** A small picture of a speed curve, made from speeds on the logarithmic axis. */
@Composable
fun CurvePicture(curve: Curve, from: Double, to: Double, color: Color, modifier: Modifier) {
    val speeds = remember(curve, from, to) { curve.sample(from, to, 60) }
    Canvas(modifier) {
        val path = Path()
        speeds.forEachIndexed { i, speed ->
            val x = size.width * i / (speeds.size - 1); val y = size.height * (ln(speed) / ln(0.1)).toFloat().coerceIn(0f, 1f)
            if (i == 0) path.moveTo(x, y) else path.lineTo(x, y)
        }
        drawPath(path, color, style = Stroke(1.8f * density, cap = StrokeCap.Round, join = StrokeJoin.Round))
    }
}

/** What the picture of a shape button shows. */
@Composable
fun ShapePicture(shape: Shape, color: Color) {
    val curve = remember(shape) {
        val (a, b) = if (shape == Shape.Smooth) 0.3 to 0.3 else shape.ramps(1.0)
        Curve.flat(3.0).addMark(1.0).addMark(2.0).setSpeed(1, 0.1).setRamps(1, a, b)
    }
    CurvePicture(curve, 0.8, 2.2, color, Modifier.size(28.dp, 15.dp))
}
