package ph.fluidmotion.app

import android.app.Application
import android.net.Uri
import android.view.Surface
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableDoubleStateOf
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.util.concurrent.Executors
import kotlin.math.round

/** The open video and everything that was set for it. */
class EditorModel(private val app: Application) : AndroidViewModel(app) {
    var video by mutableStateOf<Video?>(null); private set
    var opening by mutableStateOf(false); private set
    var error by mutableStateOf<String?>(null)
    var playing by mutableStateOf(false); private set
    var position by mutableDoubleStateOf(0.0); private set
    var trimIn by mutableDoubleStateOf(0.0); private set
    var trimOut by mutableDoubleStateOf(0.0); private set
    var curved by mutableStateOf(false); private set
    var curve by mutableStateOf(Curve.flat(1.0)); private set
    var speed by mutableDoubleStateOf(Settings.loadSpeed(app)); private set
    var settings by mutableStateOf(Settings.load(app)); private set
    var muted by mutableStateOf(false); private set
    var compare by mutableIntStateOf(0); private set
    var split by mutableFloatStateOf(0.5f); private set

    private var undoSteps by mutableStateOf(listOf<Curve>())
    private var redoSteps by mutableStateOf(listOf<Curve>())
    private var lastEdit = ""
    val canUndo get() = curved && undoSteps.isNotEmpty()
    val canRedo get() = curved && redoSteps.isNotEmpty()

    private val job by derivedStateOf { video?.let { jobFor(it, settings, trimIn, trimOut, speed, curve.takeIf { curved }) } }
    val plan by derivedStateOf { job?.let(::Plan) }
    /** What changes of speed apply to: the part with the playhead, if it lies between two keyframes. */
    val activePart by derivedStateOf { if (curved) curve.partAt(position).takeIf(curve::enclosed) else null }
    val keyframeHere by derivedStateOf { if (curved) curve.markAt(position) else null }
    val shownSpeed get() = if (!curved) speed else activePart?.let(curve::speed) ?: 1.0
    val outputPosition by derivedStateOf { job?.let { Engine.outputAt(it, position) } ?: 0.0 }

    // The player may take a moment to stop. All its commands run one after the other, away from the interface.
    private val commands = Executors.newSingleThreadExecutor()
    private val player = Engine.createPlayer()
    private var refresh: Job? = null
    private var follow: Job? = null
    private var opened = 0

    private fun command(action: () -> Unit) { commands.execute { runCatching(action).onFailure { e -> viewModelScope.launch { error = e.message } } } }

    fun setSurface(surface: Surface?) = Engine.setSurface(player, surface)

    fun open(uri: Uri) {
        stop()
        opening = true
        val turn = ++opened
        viewModelScope.launch {
            val result = withContext(Dispatchers.IO) { runCatching { Files.open(app, uri) } }
            if (turn != opened) return@launch
            opening = false
            val v = result.getOrElse { error = "This video could not be opened. ${it.message ?: ""}"; return@launch }
            command { Engine.setSource(player, v.path) }
            video = v
            trimIn = 0.0; trimOut = v.duration; position = 0.0
            curved = false
            curve = Curve.flat(v.duration)
            undoSteps = listOf(); redoSteps = listOf()
            settings = settings.copy(shortSide = 0)
            showCompare(0)
            edited()
        }
        watchErrors()
    }

    private var watching: Job? = null
    private fun watchErrors() {
        if (watching != null) return
        watching = viewModelScope.launch { while (isActive) { delay(400); Engine.takeError(player)?.let { error = "The preview stopped. $it" } } }
    }

    // ---------------------------------------------------------------- playing

    private fun stop() {
        if (!playing) return
        playing = false
        follow?.cancel()
        command { Engine.pause(player) }
    }

    /** Stops, and shows the picture at this time in full quality. */
    fun pause() {
        if (!playing) return
        stop()
        command { Engine.showFrame(player, Engine.position(player)) }
    }

    fun togglePlay() {
        if (playing) return pause()
        val numbers = job ?: return
        val from = position
        playing = true
        refresh?.cancel()
        command { Engine.setJob(player, numbers); Engine.play(player, from) }
        follow = viewModelScope.launch {
            // Until the command above was carried out, the player still tells the old position.
            withContext(commands.asCoroutineDispatcher()) {}
            while (isActive) {
                position = Engine.position(player)
                if (Engine.takeEnded(player)) {
                    playing = false
                    seek(trimIn)
                    break
                }
                delay(16)
            }
        }
    }

    fun seek(time: Double) {
        val v = video ?: return
        stop()
        position = time.coerceIn(0.0, v.duration)
        val at = position
        command { Engine.showFrame(player, at) }
    }

    /** Snaps to the frames of the result, so what is shown is exactly what will be exported. */
    fun step(frames: Int) {
        val numbers = job ?: return
        val p = plan ?: return
        seek(Engine.sourceAt(numbers, ((round(Engine.outputAt(numbers, position) * p.fps) + frames) / p.fps).coerceIn(0.0, p.length)))
    }

    /** To the next keyframe, or single frames while there are none. */
    fun jump(direction: Int) {
        if (!curved || curve.marks.isEmpty()) return step(direction)
        seek(if (direction < 0) (curve.marks.filter { it < position - 0.005 } + trimIn).max() else (curve.marks.filter { it > position + 0.005 } + trimOut).min())
    }

    fun toggleMuted() { muted = !muted; Engine.setMuted(player, muted) }
    fun showCompare(mode: Int, at: Float = split) { compare = mode; split = at; command { Engine.setCompare(player, mode, at) } }

    // ---------------------------------------------------------------- editing

    private fun edited() {
        val wasPlaying = playing
        stop()
        val numbers = job ?: return
        refresh?.cancel()
        refresh = viewModelScope.launch {
            if (!wasPlaying) delay(30)
            command { Engine.setJob(player, numbers); Engine.showFrame(player, position) }
        }
        settings.save(app, speed)
    }

    fun change(next: Settings) { settings = next; edited() }

    fun reset() {
        speed = DEFAULT_SPEED
        curved = false
        settings = Settings(audio = settings.audio)
        edited()
    }
    val isReset get() = speed == DEFAULT_SPEED && !curved && settings == Settings(audio = settings.audio)

    fun useKeyframes(on: Boolean) { curved = on; edited() }

    fun trim(from: Double, to: Double) {
        val v = video ?: return
        val startMoved = from != trimIn
        trimIn = if (startMoved) from.coerceIn(0.0, trimOut - v.minimumTrim) else trimIn
        trimOut = if (!startMoved) to.coerceIn(trimIn + v.minimumTrim, v.duration) else trimOut
        edited()
        seek(if (startMoved) trimIn else maxOf(trimIn, trimOut - 1 / maxOf(v.frameRate, 1.0)))
    }

    /** Equal names in a row are one step for undo, such as all the positions of one drag. */
    private fun changeCurve(next: Curve, name: String = "") {
        if (next == curve) return
        if (name.isEmpty() || name != lastEdit) {
            undoSteps = (undoSteps + curve).takeLast(100)
            redoSteps = listOf()
        }
        lastEdit = name
        curve = next
        edited()
    }
    fun endEdit() { lastEdit = "" }

    fun undo() { val last = undoSteps.lastOrNull() ?: return; redoSteps += curve; undoSteps = undoSteps.dropLast(1); curve = last; lastEdit = ""; edited() }
    fun redo() { val last = redoSteps.lastOrNull() ?: return; undoSteps += curve; redoSteps = redoSteps.dropLast(1); curve = last; lastEdit = ""; edited() }

    /** The slider and the speed buttons act on the whole video, or on the part with the playhead. */
    fun chooseSpeed(value: Double) {
        if (curved) return activePart?.let { changeCurve(curve.setSpeed(it, value), "speed$it") } ?: Unit
        speed = value
        edited()
    }

    fun toggleKeyframe() {
        if (video == null) return
        pause()
        if (!curved) {      // the first keyframe opens the mode it belongs to
            curved = true
            if (keyframeHere != null) return edited()
        }
        changeCurve(keyframeHere?.let(curve::removeMark) ?: curve.addMark(position))
    }

    fun setRamps(rampIn: Double, rampOut: Double) { activePart?.let { changeCurve(curve.setRamps(it, rampIn, rampOut), "ramps") } }

    /** A part that still runs at normal speed is slowed down first, or nothing would show. */
    fun applyShape(shape: Shape) {
        val part = activePart ?: return
        val slow = if (curve.speed(part) == 1.0) curve.setSpeed(part, DEFAULT_SPEED) else curve
        val (a, b) = shape.ramps(curve.length(part))
        changeCurve(slow.setRamps(part, a, b))
    }

    fun applyPreset(preset: Int) {
        changeCurve(curve.preset(preset, trimIn, trimOut))
        val slow = (0 until curve.parts).firstOrNull { curve.speed(it) < 1 } ?: return
        seek(((curve.start(slow) + curve.end(slow)) / 2).coerceIn(trimIn, trimOut))
    }

    /** False if nothing runs at normal speed any more. */
    fun addSlowPart(): Boolean {
        val next = curve.addSlowPart(trimIn, trimOut, position, DEFAULT_SPEED) ?: return false
        val before = curve.marks
        changeCurve(next)
        val part = (0 until next.parts).first { next.enclosed(it) && next.speed(it) < 1 && (next.start(it) !in before || next.end(it) !in before) }
        if (activePart != part) seek((next.start(part) + next.end(part)) / 2)
        return true
    }

    fun clearActive() { activePart?.let { if (curve.speed(it) < 1) changeCurve(curve.clearPart(it)) } }

    fun dragKeyframe(from: Curve, mark: Int, by: Double) { changeCurve(from.moveMark(mark, from.marks[mark] + by), "drag"); seek(curve.marks[mark]) }
    fun dragPart(from: Curve, part: Int, by: Double, grabbed: Double) { changeCurve(from.moveBy(part, by), "drag"); seek(grabbed + curve.start(part) - from.start(part)) }

    // ---------------------------------------------------------------- exporting

    private fun exportOf(v: Video, numbers: DoubleArray): Export {
        val speedText = if (curved) "keyframes" else String.format(java.util.Locale.ROOT, "%.2fx", speed)
        return Export(v.path, v.name, "${v.name.substringBeforeLast('.')}_${speedText}_${formatRate(Plan(numbers).fps)}fps.mp4", numbers)
    }

    fun export() {
        val v = video ?: return
        pause()         // leaves the processor to the export
        Exports.add(app, listOf(exportOf(v, job!!)))
    }

    /** Several videos with the current settings. Keyframes are stretched to the length of each. */
    fun exportAll(uris: List<Uri>) {
        pause()
        viewModelScope.launch {
            opening = true
            val failed = mutableListOf<String>()
            val exports = withContext(Dispatchers.IO) {
                uris.mapNotNull { uri ->
                    runCatching { Files.open(app, uri).let { v -> exportOf(v, jobFor(v, settings, 0.0, v.duration, speed, if (curved) curve.scaled(v.duration) else null)) } }
                        .onFailure { failed += Files.name(app, uri) }.getOrNull()
                }
            }
            opening = false
            if (failed.isNotEmpty()) error = "Some videos could not be opened: ${failed.joinToString()}"
            if (exports.isNotEmpty()) Exports.add(app, exports)
        }
    }

    /** For tests: what the player did since playback began. */
    fun statistics(): DoubleArray = Engine.statistics(player)

    override fun onCleared() {
        commands.execute { Engine.destroyPlayer(player) }
        commands.shutdown()
    }
}
