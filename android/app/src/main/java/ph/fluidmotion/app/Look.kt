package ph.fluidmotion.app

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/** The colours of the desktop app. */
object Look {
    val window = Color(0xFF121216)
    val panel = Color(0xFF19191F)
    val raised = Color(0xFF24242C)
    val line = Color(0xFF2E2E38)
    val text = Color(0xFFE9E8EF)
    val muted = Color(0xFF9A98A8)
    val faint = Color(0xFF62606E)
    val accent = Color(0xFF9D7BF5)
    val onAccent = Color(0xFF14101F)
    val chosen = Color(0xFF3A3157)
    val warning = Color(0xFFE8B05C)
    val error = Color(0xFFF07A7A)
    val success = Color(0xFF74C69D)
}

@Composable
fun FluidMotionTheme(content: @Composable () -> Unit) = MaterialTheme(
    colorScheme = darkColorScheme(
        primary = Look.accent, onPrimary = Look.onAccent, primaryContainer = Look.chosen, onPrimaryContainer = Look.text, secondaryContainer = Look.chosen, onSecondaryContainer = Look.text,
        background = Look.window, onBackground = Look.text, surface = Look.panel, onSurface = Look.text, onSurfaceVariant = Look.muted, surfaceVariant = Look.raised,
        surfaceContainer = Look.raised, surfaceContainerLow = Look.panel, surfaceContainerHigh = Look.raised, surfaceContainerHighest = Look.raised,
        outline = Look.line, outlineVariant = Look.line, error = Look.error,
    ),
    content = content,
)

object Glyphs {
    private fun glyph(vararg paths: String) = ImageVector.Builder("", 24.dp, 24.dp, 24f, 24f).apply { paths.forEach { addPath(PathParser().parsePathString(it).toNodes(), fill = SolidColor(Color.White)) } }.build()
    val play = glyph("M8,5v14l11,-7z")
    val pause = glyph("M6,19h4V5H6v14zM14,5v14h4V5h-4z")
    val volume = glyph("M3,9v6h4l5,5V4L7,9H3zM16.5,12c0,-1.77 -1.02,-3.29 -2.5,-4.03v8.05c1.48,-0.73 2.5,-2.25 2.5,-4.02zM14,3.23v2.06c2.89,0.86 5,3.54 5,6.71s-2.11,5.85 -5,6.71v2.06c4.01,-0.91 7,-4.49 7,-8.77s-2.99,-7.86 -7,-8.77z")
    val mutedVolume = glyph("M3,9v6h4l5,5V4L7,9H3zM21,9.41L19.59,8 17.5,10.09 15.41,8 14,9.41 16.09,11.5 14,13.59 15.41,15 17.5,12.91 19.59,15 21,13.59 18.91,11.5z")
    val undo = glyph("M12.5,8c-2.65,0 -5.05,0.99 -6.9,2.6L2,7v9h9l-3.62,-3.62c1.39,-1.16 3.16,-1.88 5.12,-1.88 3.54,0 6.55,2.31 7.6,5.5l2.37,-0.78C21.08,11.03 17.15,8 12.5,8z")
    val redo = glyph("M18.4,10.6C16.55,8.99 14.15,8 11.5,8c-4.65,0 -8.58,3.03 -9.96,7.22L3.9,16c1.05,-3.19 4.05,-5.5 7.6,-5.5 1.95,0 3.73,0.72 5.12,1.88L13,16h9V7l-3.6,3.6z")
    val back = glyph("M15.41,7.41L14,6l-6,6 6,6 1.41,-1.41L10.83,12z")
    val forward = glyph("M10,6L8.59,7.41 13.17,12l-4.58,4.59L10,18l6,-6z")
    val backToKey = glyph("M20.41,7.41L19,6l-6,6 6,6 1.41,-1.41L15.83,12z", "M6.5,7.5L11,12 6.5,16.5 2,12z")
    val forwardToKey = glyph("M5,6L3.59,7.41 8.17,12l-4.58,4.59L5,18l6,-6z", "M17.5,7.5L22,12 17.5,16.5 13,12z")
    val addKey = glyph("M9,4L1,12 9,20 17,12zM9,6.83L14.17,12 9,17.17 3.83,12z", "M18,3h2v3h3v2h-3v3h-2V8h-3V6h3z")
    val removeKey = glyph("M9,4L1,12 9,20 17,12z", "M15,6h8v2h-8z")
    val more = glyph("M12,8a2,2 0,1 0,0 -4a2,2 0,1 0,0 4zM12,14a2,2 0,1 0,0 -4a2,2 0,1 0,0 4zM12,20a2,2 0,1 0,0 -4a2,2 0,1 0,0 4z")
    val close = glyph("M19,6.41L17.59,5 12,10.59 6.41,5 5,6.41 10.59,12 5,17.59 6.41,19 12,13.41 17.59,19 19,17.59 13.41,12z")
    val share = glyph("M18,16.08c-0.76,0 -1.44,0.3 -1.96,0.77L8.91,12.7c0.05,-0.23 0.09,-0.46 0.09,-0.7s-0.04,-0.47 -0.09,-0.7l7.05,-4.11c0.54,0.5 1.25,0.81 2.04,0.81 1.66,0 3,-1.34 3,-3s-1.34,-3 -3,-3 -3,1.34 -3,3c0,0.24 0.04,0.47 0.09,0.7L8.04,9.81C7.5,9.31 6.79,9 6,9c-1.66,0 -3,1.34 -3,3s1.34,3 3,3c0.79,0 1.5,-0.31 2.04,-0.81l7.12,4.16c-0.05,0.21 -0.08,0.43 -0.08,0.65 0,1.61 1.31,2.92 2.92,2.92s2.92,-1.31 2.92,-2.92 -1.31,-2.92 -2.92,-2.92z")
    val movie = glyph("M18,4l2,4h-3l-2,-4h-2l2,4h-3l-2,-4H8l2,4H7L5,4H4c-1.1,0 -1.99,0.9 -1.99,2L2,18c0,1.1 0.9,2 2,2h16c1.1,0 2,-0.9 2,-2V4h-4z")
    val retry = glyph("M17.65,6.35C16.2,4.9 14.21,4 12,4c-4.42,0 -7.99,3.58 -7.99,8s3.57,8 7.99,8c3.73,0 6.84,-2.55 7.73,-6h-2.08c-0.82,2.33 -3.04,4 -5.65,4 -3.31,0 -6,-2.69 -6,-6s2.69,-6 6,-6c1.66,0 3.14,0.69 4.22,1.78L13,11h7V4l-2.35,2.35z")
}

@Composable
fun GlyphButton(glyph: ImageVector, label: String, enabled: Boolean = true, tint: Color = Look.text, size: Dp = 24.dp, onClick: () -> Unit) =
    IconButton(onClick, Modifier.size(44.dp), enabled) { Icon(glyph, label, Modifier.size(size), if (enabled) tint else Look.faint) }

/** A row of joined buttons of which one is chosen, or none. */
@Composable
fun Segments(labels: List<String>, chosen: Int, modifier: Modifier = Modifier, enabled: Boolean = true, onChoose: (Int) -> Unit) =
    SegmentRow(labels, chosen, modifier, enabled, onChoose) { i, color -> Text(labels[i], color = color, fontSize = 14.sp, maxLines = 1, textAlign = TextAlign.Center) }

@Composable
fun SegmentRow(names: List<String>, chosen: Int, modifier: Modifier = Modifier, enabled: Boolean = true, onChoose: (Int) -> Unit, content: @Composable RowScope.(Int, Color) -> Unit) =
    Row(modifier.height(40.dp).clip(RoundedCornerShape(8.dp)).background(Look.raised).border(1.dp, Look.line, RoundedCornerShape(8.dp))) {
        names.forEachIndexed { i, name ->
            val on = i == chosen
            Row(
                Modifier.weight(1f).fillMaxHeight().background(if (on) Look.chosen else Color.Transparent)
                    .selectable(on, enabled, Role.RadioButton) { onChoose(i) }.semantics { contentDescription = name },
                Arrangement.Center, Alignment.CenterVertically,
            ) { content(i, if (!enabled) Look.faint else if (on) Look.text else Look.muted) }
        }
    }

@Composable
fun Line(label: String, content: @Composable RowScope.() -> Unit) = Row(Modifier.fillMaxWidth().defaultMinSize(minHeight = 40.dp), Arrangement.SpaceBetween, Alignment.CenterVertically) {
    Text(label, fontSize = 14.sp, modifier = Modifier.padding(end = 12.dp))
    content()
}

@Composable
fun Choice(label: String, options: List<String>, chosen: Int, enabled: Boolean = true, onChoose: (Int) -> Unit) = Line(label) {
    var open by remember { mutableStateOf(false) }
    Box {
        Row(
            Modifier.clip(RoundedCornerShape(8.dp)).background(Look.raised).clickable(enabled, role = Role.DropdownList) { open = true }.padding(horizontal = 14.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(options.getOrElse(chosen) { "" }, fontSize = 14.sp, color = if (enabled) Look.text else Look.faint, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text("  ▾", color = Look.muted, fontSize = 12.sp)
        }
        DropdownMenu(open, { open = false }) {
            options.forEachIndexed { i, option -> DropdownMenuItem({ Text(option, color = if (i == chosen) Look.accent else Look.text) }, { open = false; onChoose(i) }) }
        }
    }
}

@Composable
fun Dial(label: String, value: Int, from: Int, to: Int, shown: String = value.toString(), onChange: (Int) -> Unit) {
    Line(label) { Text(shown, color = Look.muted, fontSize = 14.sp) }
    SmoothSlider((value - from).toFloat() / (to - from), label) { onChange(from + Math.round(it * (to - from))) }
}

@Composable
fun SmoothSlider(value: Float, label: String, enabled: Boolean = true, onDone: () -> Unit = {}, onChange: (Float) -> Unit) = Slider(
    value, onChange, Modifier.fillMaxWidth().height(32.dp).semantics { contentDescription = label }, enabled, onValueChangeFinished = onDone,
    colors = SliderDefaults.colors(thumbColor = Look.text, activeTrackColor = Look.accent, inactiveTrackColor = Look.line, disabledThumbColor = Look.faint, disabledActiveTrackColor = Look.faint),
)

@Composable
fun PlainButton(label: String, modifier: Modifier = Modifier, enabled: Boolean = true, onClick: () -> Unit) =
    OutlinedButton(onClick, modifier, enabled, RoundedCornerShape(8.dp), ButtonDefaults.outlinedButtonColors(Look.raised, Look.text, Look.raised, Look.faint), border = BorderStroke(1.dp, Look.line)) { Text(label, maxLines = 1) }

@Composable
fun MainButton(label: String, modifier: Modifier = Modifier, enabled: Boolean = true, onClick: () -> Unit) =
    Button(onClick, modifier.height(48.dp), enabled, RoundedCornerShape(10.dp)) { Text(label, fontSize = 16.sp, fontWeight = FontWeight.SemiBold, maxLines = 1) }

@Composable
fun Heading(text: String) = Text(text, Modifier.padding(top = 10.dp, bottom = 2.dp), fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
