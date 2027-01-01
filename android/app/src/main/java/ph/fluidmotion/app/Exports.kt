package ph.fluidmotion.app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableDoubleStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import java.io.File
import java.util.concurrent.atomic.AtomicReference
import kotlin.concurrent.thread

enum class ExportState { Waiting, Running, Done, Failed, Cancelled }

/** One video to render. Its state is only changed on the main thread. */
class Export(val input: String, val title: String, val fileName: String, val job: DoubleArray) {
    var state by mutableStateOf(ExportState.Waiting)
    var done by mutableLongStateOf(0L)
    var total by mutableLongStateOf(0L)
    var rate by mutableDoubleStateOf(0.0)
    var remaining by mutableDoubleStateOf(-1.0)
    var message by mutableStateOf("")
    var result by mutableStateOf<Uri?>(null)
    @Volatile var stop = false
    val fraction get() = if (total > 0) done.toFloat() / total else 0f
    val open get() = state == ExportState.Waiting || state == ExportState.Running
}

/** The queue. Videos are rendered one after the other, because one already uses the whole processor. */
object Exports {
    val items = mutableStateListOf<Export>()
    val busy get() = items.any { it.open }

    fun add(context: Context, exports: List<Export>) {
        items.addAll(exports)
        context.startForegroundService(Intent(context, ExportService::class.java))
    }

    fun cancel(export: Export) {
        export.stop = true
        if (export.state == ExportState.Waiting) export.state = ExportState.Cancelled
    }

    fun clearFinished() { items.removeAll { !it.open } }

    fun retry(context: Context, export: Export) {
        items.remove(export)
        add(context, listOf(Export(export.input, export.title, export.fileName, export.job)))
    }
}

/** Keeps rendering while the app is in the background or the display is off. */
class ExportService : Service() {
    private val main = Handler(Looper.getMainLooper())
    private val manager by lazy { getSystemService(NotificationManager::class.java) }
    private var worker: Thread? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        manager.createNotificationChannel(NotificationChannel(CHANNEL, "Exports", NotificationManager.IMPORTANCE_LOW))
        if (intent?.action == CANCEL) Exports.items.firstOrNull { it.state == ExportState.Running }?.let(Exports::cancel)
        val type = if (Build.VERSION.SDK_INT >= 35) ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROCESSING else ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC
        startForeground(RUNNING, notification(Exports.items.firstOrNull { it.open }), type)
        if (worker == null) next()
        return START_NOT_STICKY
    }

    private fun next() {
        val export = Exports.items.firstOrNull { it.state == ExportState.Waiting }
        if (export == null) {
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return
        }
        export.state = ExportState.Running
        worker = thread(name = "export") {
            val lock = getSystemService(PowerManager::class.java).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "FluidMotion:export")
            lock.acquire(6 * 60 * 60 * 1000L)
            val outcome = try { render(export) } catch (e: Throwable) { { export.message = e.message ?: "Unknown error"; export.state = ExportState.Failed } } finally { lock.release() }
            main.post {
                outcome()
                worker = null
                if (export.state != ExportState.Cancelled) announce(export)
                next()
            }
        }
    }

    /** Returns what to do with the result on the main thread. */
    private fun render(export: Export): () -> Unit {
        val file = File(Files.renders(this), "${System.nanoTime()}.mp4")
        val texts = arrayOfNulls<String>(2)
        val latest = AtomicReference<(() -> Unit)?>()
        var notified = 0L
        val result = try {
            Engine.export(export.input, file.path, export.job, { done, total, rate, remaining ->
                val update = {
                    export.done = done; export.total = total; export.rate = rate; export.remaining = remaining
                    val now = System.currentTimeMillis()
                    if (now - notified > 900) { notified = now; manager.notify(RUNNING, notification(export)) }
                }
                if (latest.getAndSet(update) == null) main.post { latest.getAndSet(null)?.invoke() }
                !export.stop
            }, texts)
        } catch (e: Throwable) { file.delete(); throw e }
        if (result == null) return { export.state = ExportState.Cancelled }
        val uri = Files.publish(this, file, export.fileName)
        return {
            export.done = export.total
            export.result = uri
            export.message = listOfNotNull("${result[3].toInt()}×${result[4].toInt()}, ${formatTime(result[2])}", texts[1]?.takeIf { it.isNotEmpty() }).joinToString(". ")
            export.state = ExportState.Done
        }
    }

    private fun open() = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java).setAction(MainActivity.SHOW_EXPORTS), PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)

    private fun notification(export: Export?): Notification {
        val waiting = Exports.items.count { it.state == ExportState.Waiting }
        val cancel = PendingIntent.getForegroundService(this, 1, Intent(this, ExportService::class.java).setAction(CANCEL), PendingIntent.FLAG_IMMUTABLE)
        return Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_notification).setContentTitle(export?.title ?: "FluidMotion")
            .setContentText(export?.let { describeProgress(it) + if (waiting > 0) ", $waiting more waiting" else "" })
            .setProgress(1000, ((export?.fraction ?: 0f) * 1000).toInt(), (export?.total ?: 0) == 0L)
            .setOngoing(true).setOnlyAlertOnce(true).setContentIntent(open()).setColor(0xFF9D7BF5.toInt())
            .setForegroundServiceBehavior31()
            .addAction(Notification.Action.Builder(null, "Cancel", cancel).build()).build()
    }

    private fun Notification.Builder.setForegroundServiceBehavior31() = apply { if (Build.VERSION.SDK_INT >= 31) setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE) }

    private fun announce(export: Export) {
        val done = export.state == ExportState.Done
        manager.notify(export.fileName.hashCode(), Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_notification)
            .setContentTitle(if (done) "Slow motion is ready" else "Export failed").setContentText(if (done) export.fileName else export.message)
            .setAutoCancel(true).setContentIntent(open()).setColor(0xFF9D7BF5.toInt()).build())
    }

    /** From Android 15 on this kind of work is limited to some hours a day. */
    override fun onTimeout(startId: Int, fgsType: Int) {
        Exports.items.filter { it.open }.forEach { Exports.cancel(it); it.message = "Android stopped this export because it took too long." }
        stopSelf()
    }

    companion object {
        private const val CHANNEL = "exports"
        private const val CANCEL = "ph.fluidmotion.app.CANCEL"
        private const val RUNNING = 1
    }
}

fun describeProgress(export: Export): String {
    if (export.total == 0L) return "Starting"
    val left = if (export.remaining >= 0) ", ${formatTime(export.remaining, false)} left" else ""
    return "${(export.fraction * 100).toInt()} %$left"
}
