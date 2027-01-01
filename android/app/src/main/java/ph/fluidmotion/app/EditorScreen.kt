package ph.fluidmotion.app

import android.net.Uri
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import kotlin.math.abs

@Composable
fun EditorScreen(model: EditorModel, actions: Actions, showExports: Boolean, onShowExports: (Boolean) -> Unit) = CompositionLocalProvider(LocalContentColor provides Look.text) {
    val video = model.video
    // Watching slow motion, or waiting for it, needs no touch.
    val view = LocalView.current
    val awake = model.playing || (showExports && Exports.busy)
    DisposableEffect(awake) { view.keepScreenOn = awake; onDispose { view.keepScreenOn = false } }

    // Leaving the app keeps what was edited.
    BackHandler(video != null, actions.hide)

    Column(Modifier.fillMaxSize().background(Look.window).windowInsetsPadding(WindowInsets.safeDrawing)) {
        TopBar(model, actions, video) { onShowExports(true) }
        if (video == null) Welcome(model.opening, actions, Modifier.weight(1f))
        else BoxWithConstraints(Modifier.weight(1f)) {
            val tall = maxHeight; val wide = maxWidth
            if (maxWidth > 600.dp && maxWidth > maxHeight) Row(Modifier.fillMaxSize()) {
                Column(Modifier.weight(1f).fillMaxHeight()) {
                    Preview(model, video, Modifier.weight(1f).fillMaxWidth())
                    Transport(model)
                    Timeline(model, video)
                }
                Column(Modifier.width(330.dp).fillMaxHeight().background(Look.panel)) { Controls(model, video, actions) }
            } else Column(Modifier.fillMaxSize()) {
                // As high as the picture needs, but never more than what leaves room for the controls.
                val wanted = wide * video.height / video.width
                Preview(model, video, Modifier.fillMaxWidth().height(minOf(wanted, tall * 0.42f)))
                Transport(model)
                Timeline(model, video)
                Column(Modifier.weight(1f).fillMaxWidth().padding(top = 8.dp).background(Look.panel)) { Controls(model, video, actions) }
            }
        }
    }
    model.error?.let { AlertDialog({ model.error = null }, { TextButton({ model.error = null }) { Text("OK") } }, text = { Text(it) }, containerColor = Look.raised) }
    if (showExports) ExportSheet(actions) { onShowExports(false) }
}

@Composable
private fun TopBar(model: EditorModel, actions: Actions, video: Video?, onExports: () -> Unit) = Row(Modifier.fillMaxWidth().height(52.dp).padding(start = 16.dp, end = 4.dp), verticalAlignment = Alignment.CenterVertically) {
    Column(Modifier.weight(1f)) {
        Text(video?.name ?: "FluidMotion", fontWeight = FontWeight.SemiBold, fontSize = if (video == null) 18.sp else 14.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
        if (video != null) Text("${video.width}×${video.height}, ${formatRate(video.frameRate)} fps, ${video.codec.uppercase()}${if (video.interlaced) ", interlaced" else ""}", color = Look.muted, fontSize = 12.sp, maxLines = 1)
    }
    if (model.opening && video != null) CircularProgressIndicator(Modifier.size(22.dp), strokeWidth = 2.dp)
    if (Exports.items.isNotEmpty()) TextButton(onExports) { Text(Exports.items.count { it.open }.let { if (it > 0) "Exports ($it)" else "Exports" }) }
    if (video != null) GlyphButton(Glyphs.movie, "Open another video", onClick = actions.open)
    var menu by remember { mutableStateOf(false) }
    Box {
        GlyphButton(Glyphs.more, "More") { menu = true }
        DropdownMenu(menu, { menu = false }) {
            DropdownMenuItem({ Text("Open from files") }, { menu = false; actions.browse() })
            DropdownMenuItem({ Column { Text("Export several videos"); Text("With the current settings", color = Look.muted, fontSize = 12.sp) } }, { menu = false; actions.batch() })
        }
    }
}

@Composable
private fun Welcome(opening: Boolean, actions: Actions, modifier: Modifier) = Column(modifier.fillMaxWidth().padding(32.dp), Arrangement.Center, Alignment.CenterHorizontally) {
    if (opening) return@Column CircularProgressIndicator()
    Text("Smooth slow motion", fontSize = 24.sp, fontWeight = FontWeight.SemiBold, textAlign = TextAlign.Center)
    Text("New frames are calculated between the real ones, on your phone. Nothing is uploaded.", Modifier.padding(top = 10.dp, bottom = 28.dp), Look.muted, fontSize = 15.sp, textAlign = TextAlign.Center)
    MainButton("Choose a video", Modifier.width(240.dp), onClick = actions.open)
}

// ---------------------------------------------------------------- picture

@Composable
private fun Preview(model: EditorModel, video: Video, modifier: Modifier) = Box(modifier.background(Color.Black), Alignment.Center) {
    val ratio = video.width.toFloat() / video.height
    BoxWithConstraints(Modifier.fillMaxSize(), Alignment.Center) {
        Box(Modifier.aspectRatio(ratio, matchHeightConstraintsFirst = maxWidth / maxHeight > ratio)) {
            AndroidView({ context ->
                SurfaceView(context).apply {
                    holder.addCallback(object : SurfaceHolder.Callback {
                        override fun surfaceCreated(holder: SurfaceHolder) = model.setSurface(holder.surface)
                        override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) = Unit
                        override fun surfaceDestroyed(holder: SurfaceHolder) = model.setSurface(null)
                    })
                }
            }, Modifier.fillMaxSize().clickable(remember { MutableInteractionSource() }, null, onClickLabel = "Play or pause") { model.togglePlay() })
            if (model.compare == 1) Canvas(Modifier.fillMaxSize().pointerInput(Unit) {
                detectHorizontalDragGestures { change, _ -> change.consume(); model.showCompare(1, (change.position.x / size.width).coerceIn(0f, 1f)) }
            }) {
                val x = size.width * model.split
                drawLine(Color.White, Offset(x, 0f), Offset(x, size.height), 2 * density)
                drawCircle(Color.White, 9 * density, Offset(x, size.height / 2))
            }
        }
    }
    if (model.compare == 1) {
        Tag("Processed", Modifier.align(Alignment.TopStart))
        Tag("Original", Modifier.align(Alignment.TopEnd))
    } else if (model.compare == 2) Tag("Original", Modifier.align(Alignment.TopEnd))
}

@Composable
private fun Tag(text: String, modifier: Modifier) = Text(text, modifier.padding(8.dp).background(Color(0x99000000), RoundedCornerShape(4.dp)).padding(horizontal = 6.dp, vertical = 2.dp), fontSize = 11.sp)

@Composable
private fun Transport(model: EditorModel) = Row(Modifier.fillMaxWidth().height(48.dp).padding(horizontal = 6.dp), verticalAlignment = Alignment.CenterVertically) {
    val jumps = model.curved && model.curve.marks.isNotEmpty()
    GlyphButton(if (jumps) Glyphs.backToKey else Glyphs.back, if (jumps) "Previous keyframe" else "Previous frame") { model.jump(-1) }
    GlyphButton(if (model.playing) Glyphs.pause else Glyphs.play, if (model.playing) "Pause" else "Play", size = 30.dp) { model.togglePlay() }
    GlyphButton(if (jumps) Glyphs.forwardToKey else Glyphs.forward, if (jumps) "Next keyframe" else "Next frame") { model.jump(1) }
    val here = model.keyframeHere != null
    GlyphButton(if (here) Glyphs.removeKey else Glyphs.addKey, if (here) "Remove this keyframe" else "Add a keyframe", tint = if (here) Look.warning else Look.text) { model.toggleKeyframe() }
    Clock(model, Modifier.weight(1f))
    if (model.curved) {
        GlyphButton(Glyphs.undo, "Undo", model.canUndo) { model.undo() }
        GlyphButton(Glyphs.redo, "Redo", model.canRedo) { model.redo() }
    }
    GlyphButton(if (model.muted) Glyphs.mutedVolume else Glyphs.volume, if (model.muted) "Turn sound on" else "Mute the preview") { model.toggleMuted() }
}

/** On its own, because it changes with every frame. */
@Composable
private fun Clock(model: EditorModel, modifier: Modifier) {
    val length = formatTime(model.plan?.length ?: 0.0)
    val short = model.curved      // undo and redo take the room
    Text(formatTime(model.outputPosition) + (if (short) "\n" else " / ") + length, modifier, Look.muted, fontSize = 12.sp, lineHeight = 15.sp, textAlign = TextAlign.Center, maxLines = 2)
}

// ---------------------------------------------------------------- controls

@Composable
private fun ColumnScope.Controls(model: EditorModel, video: Video, actions: Actions) {
    Column(Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(horizontal = 16.dp, vertical = 12.dp), Arrangement.spacedBy(8.dp)) {
        SpeedControls(model, video)
        QualityControls(model, video)
    }
    MainButton("Export", Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp), onClick = actions.export)
}

@Composable
private fun SpeedControls(model: EditorModel, video: Video) {
    val usable = !model.curved || model.activePart != null
    Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween, Alignment.CenterVertically) {
        Text(formatSpeed(model.shownSpeed), fontSize = 28.sp, fontWeight = FontWeight.SemiBold)
        Segments(listOf("Constant", "Keyframes"), if (model.curved) 1 else 0, Modifier.width(210.dp)) { model.useKeyframes(it == 1) }
    }
    SmoothSlider(sliderFromSpeed(model.shownSpeed), "Playback speed", usable, model::endEdit) { model.chooseSpeed(speedFromSlider(it)) }
    Segments(SPEEDS.map { "${formatRate(it)}×" }, if (usable) SPEEDS.indexOfFirst { abs(it - model.shownSpeed) < 0.001 } else -1, Modifier.fillMaxWidth(), usable) {
        model.endEdit(); model.chooseSpeed(SPEEDS[it]); model.endEdit()
    }
    if (model.curved) {
        Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp)) {
            var full by remember { mutableStateOf(false) }
            PlainButton("Add slow part", Modifier.weight(1f)) { full = !model.addSlowPart() }
            Box(Modifier.weight(1f)) {
                var menu by remember { mutableStateOf(false) }
                PlainButton("Presets", Modifier.fillMaxWidth()) { menu = true }
                DropdownMenu(menu, { menu = false }) {
                    PRESETS.forEachIndexed { i, (name, what) ->
                        DropdownMenuItem({ Column { Text(name); Text(what, color = Look.muted, fontSize = 12.sp) } }, { menu = false; model.applyPreset(i) },
                            leadingIcon = { CurvePicture(remember { Curve.flat(10.0).preset(i, 0.0, 10.0) }, 0.0, 10.0, Look.accent, Modifier.size(48.dp, 20.dp)) })
                    }
                }
            }
            if (full) AlertDialog({ full = false }, { TextButton({ full = false }) { Text("OK") } }, text = { Text("There is no room left at normal speed.") }, containerColor = Look.raised)
        }
        SpeedGraph(model)
        val part = model.activePart
        val ramps = part != null && (model.curve.hasRamp(part, false) || model.curve.hasRamp(part, true))
        SegmentRow(Shape.entries.map { it.label }, if (ramps) chosenShape(model.curve, part!!) else -1, Modifier.fillMaxWidth(), part != null, { model.applyShape(Shape.entries[it]) }) { i, color -> ShapePicture(Shape.entries[i], color) }
        if (part != null && model.curve.speed(part) < 1) TextButton({ model.clearActive() }, contentPadding = PaddingValues(0.dp)) { Text("Back to normal speed here") }
    }
    val plan = model.plan ?: return
    Text("${formatTime(model.trimOut - model.trimIn)} becomes ${formatTime(plan.length)}, ${java.text.NumberFormat.getIntegerInstance().format(plan.frames)} frames", color = Look.muted, fontSize = 13.sp)
    if (plan.realFrames < 2) Text(
        "Only ${formatRate(roundTo(plan.realFrames, 10))} real frames per second ${if (model.curved) "in the slowest part" else "at this speed"}, so fast motion can look wrong. ${formatSpeed(saferSpeed(video.frameRate))} or faster is safer.",
        color = Look.warning, fontSize = 13.sp,
    )
}

private fun chosenShape(curve: Curve, part: Int) = Shape.entries.indexOfFirst {
    val (a, b) = it.ramps(curve.length(part))
    (!curve.hasRamp(part, false) || abs(curve.rampIn(part) - a) < 0.002) && (!curve.hasRamp(part, true) || abs(curve.rampOut(part) - b) < 0.002)
}

@Composable
private fun QualityControls(model: EditorModel, video: Video) {
    val s = model.settings
    Row(Modifier.fillMaxWidth().padding(top = 8.dp), Arrangement.SpaceBetween, Alignment.CenterVertically) {
        Segments(listOf("Auto", "Customize"), if (s.auto) 0 else 1, Modifier.width(210.dp)) { model.change(s.copy(auto = it == 0)) }
        TextButton(model::reset, enabled = !model.isReset) { Text("Reset") }
    }
    if (s.auto) model.plan?.let { Text("Optical flow, ${if (it.highQuality) "high" else "balanced"}, ${formatRate(it.fps)} fps, ${if (it.hevc) "HEVC 10-bit" else "H.264"}", color = Look.muted, fontSize = 13.sp) }
    else {
        Heading("Interpolation")
        Choice("Method", listOf("Optical flow", "Motion compensated", "Frame blending", "Frame repetition"), s.mode) { model.change(s.copy(mode = it)) }
        if (s.mode < 2) {
            Segments(listOf("Fast", "Balanced", "High"), s.quality, Modifier.fillMaxWidth()) { model.change(s.copy(quality = it)) }
            Dial("Artifact reduction", s.artifacts, 0, 100, if (s.artifacts == 0) "Off" else s.artifacts.toString()) { model.change(s.copy(artifacts = it)) }
        }
        if (s.mode < 3) {
            Line("Detect scene changes") { Switch(s.scene, { model.change(s.copy(scene = it)) }) }
            if (s.scene) Dial("Scene sensitivity", s.sensitivity, 0, 100) { model.change(s.copy(sensitivity = it)) }
        }
        Heading("Output")
        Choice("Frame rate", FRAME_RATES.map(::formatRate), FRAME_RATES.indexOfFirst { abs(it - s.fps) < 0.001 }) { model.change(s.copy(fps = FRAME_RATES[it])) }
        val sizes = listOf(0) + listOf(2160, 1440, 1080, 720, 480).filter { it < minOf(video.width, video.height) }
        Choice("Resolution", sizes.map { if (it == 0) "Source (${video.width}×${video.height})" else "${it}p" }, sizes.indexOf(s.shortSide).coerceAtLeast(0)) { model.change(s.copy(shortSide = sizes[it])) }
        Choice("Format", listOf("MP4, H.264", "MP4, HEVC"), s.codec) { model.change(s.copy(codec = it)) }
        Dial("Quality", s.encodeQuality, 20, 100) { model.change(s.copy(encodeQuality = it)) }
        Choice("Encoder", listOf("Automatic", "App (better quality)", "Phone (faster)"), s.encoder) { model.change(s.copy(encoder = it)) }
        Choice("Encoding", listOf("Faster", "Balanced", "Smaller files"), s.encodeSpeed) { model.change(s.copy(encodeSpeed = it)) }
    }
    // Only the user knows whether sound is wanted, so this stays visible in Auto.
    if (video.hasAudio) Choice("Audio", listOf("Keep pitch", "Lower pitch", "No audio"), s.audio) { model.change(s.copy(audio = it)) }
    Line("Preview") { Segments(listOf("Processed", "Wipe", "Original"), model.compare, Modifier.width(250.dp)) { model.showCompare(it) } }
}

// ---------------------------------------------------------------- exports

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun ExportSheet(actions: Actions, onClose: () -> Unit) = ModalBottomSheet(onClose, sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true), containerColor = Look.panel, contentColor = Look.text) {
    Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp).navigationBarsPadding()) {
        Row(Modifier.fillMaxWidth().height(48.dp), Arrangement.SpaceBetween, Alignment.CenterVertically) {
            Text("Exports", fontSize = 18.sp, fontWeight = FontWeight.SemiBold)
            if (Exports.items.any { !it.open }) TextButton({ Exports.clearFinished(); if (Exports.items.isEmpty()) onClose() }) { Text("Clear finished") }
        }
        if (Exports.items.isEmpty()) Text("Nothing here yet.", Modifier.padding(bottom = 16.dp), Look.muted)
        LazyColumn(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) { items(Exports.items.asReversed()) { ExportRow(it, actions) } }
        if (Exports.busy) Text("You can leave the app. Rendering goes on and a notification shows the progress.", Modifier.padding(top = 12.dp), Look.muted, fontSize = 13.sp)
        Spacer(Modifier.height(16.dp))
    }
}

@Composable
private fun ExportRow(export: Export, actions: Actions) = Column(Modifier.fillMaxWidth().background(Look.raised, RoundedCornerShape(10.dp)).padding(12.dp)) {
    val context = LocalContext.current
    Row(verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(export.fileName, fontSize = 14.sp, maxLines = 1, overflow = TextOverflow.MiddleEllipsis)
            val (text, color) = when (export.state) {
                ExportState.Waiting -> "Waiting" to Look.muted
                ExportState.Running -> describeProgress(export) + (if (export.rate > 0) ", ${formatRate(roundTo(export.rate, 10))} fps" else "") to Look.muted
                ExportState.Done -> "Saved in Movies/FluidMotion. ${export.message}" to Look.success
                ExportState.Failed -> export.message to Look.error
                ExportState.Cancelled -> export.message.ifEmpty { "Cancelled" } to Look.muted
            }
            Text(text, color = color, fontSize = 13.sp)
        }
        when {
            export.open -> GlyphButton(Glyphs.close, "Cancel") { Exports.cancel(export) }
            export.state != ExportState.Done -> GlyphButton(Glyphs.retry, "Try again") { Exports.retry(context, export) }
        }
    }
    if (export.state == ExportState.Running) LinearProgressIndicator({ export.fraction }, Modifier.fillMaxWidth().padding(top = 10.dp), Look.accent, Look.line)
    export.result?.let { uri: Uri ->
        Row(Modifier.padding(top = 10.dp), Arrangement.spacedBy(8.dp)) {
            MainButton("Play", Modifier.weight(1f)) { actions.play(uri) }
            PlainButton("Share", Modifier.weight(1f).height(48.dp)) { actions.share(uri) }
        }
    }
}
