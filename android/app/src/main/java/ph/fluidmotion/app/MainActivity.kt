package ph.fluidmotion.app

import android.Manifest
import android.app.Application
import android.content.Intent
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.result.contract.ActivityResultContracts.PickVisualMedia.VideoOnly
import androidx.activity.viewModels
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.IntentCompat

/** What the screen can ask of the system. */
class Actions(val open: () -> Unit, val browse: () -> Unit, val batch: () -> Unit, val export: () -> Unit, val play: (Uri) -> Unit, val share: (Uri) -> Unit, val hide: () -> Unit)

class MainActivity : ComponentActivity() {
    private val model by viewModels<EditorModel>()
    private var showExports by mutableStateOf(false)

    private val pick = registerForActivityResult(ActivityResultContracts.PickVisualMedia()) { it?.let(model::open) }
    private val browse = registerForActivityResult(ActivityResultContracts.OpenDocument()) { it?.let(model::open) }
    private val pickMany = registerForActivityResult(ActivityResultContracts.PickMultipleVisualMedia(50)) { if (it.isNotEmpty()) batch(it) }
    private val askNotifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) {}

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge(SystemBarStyle.dark(Color.TRANSPARENT), SystemBarStyle.dark(Color.TRANSPARENT))
        if (savedInstanceState == null) handle(intent)
        val actions = Actions(
            open = { pick.launch(PickVisualMediaRequest(VideoOnly)) },
            browse = { browse.launch(arrayOf("video/*", "application/octet-stream")) },
            batch = { pickMany.launch(PickVisualMediaRequest(VideoOnly)) },
            export = { notifications(); model.export(); showExports = true },
            play = { view(Intent(Intent.ACTION_VIEW).setDataAndType(it, "video/mp4")) },
            share = { view(Intent.createChooser(Intent(Intent.ACTION_SEND).setType("video/mp4").putExtra(Intent.EXTRA_STREAM, it).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), null)) },
            hide = { moveTaskToBack(true) },
        )
        setContent { FluidMotionTheme { EditorScreen(model, actions, showExports) { showExports = it } } }
    }

    override fun onNewIntent(intent: Intent) { super.onNewIntent(intent); handle(intent) }

    private fun handle(intent: Intent) {
        when (intent.action) {
            SHOW_EXPORTS -> showExports = true
            Intent.ACTION_VIEW, Intent.ACTION_EDIT -> intent.data?.let(model::open)
            Intent.ACTION_SEND -> IntentCompat.getParcelableExtra(intent, Intent.EXTRA_STREAM, Uri::class.java)?.let(model::open)
            Intent.ACTION_SEND_MULTIPLE -> IntentCompat.getParcelableArrayListExtra(intent, Intent.EXTRA_STREAM, Uri::class.java)?.let { if (it.size == 1) model.open(it[0]) else if (it.isNotEmpty()) batch(it) }
        }
    }

    private fun batch(uris: List<Uri>) { notifications(); model.exportAll(uris); showExports = true }

    private fun view(intent: Intent) { runCatching { startActivity(intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)) }.onFailure { model.error = "No app can open this video." } }

    private fun notifications() { if (Build.VERSION.SDK_INT >= 33) askNotifications.launch(Manifest.permission.POST_NOTIFICATIONS) }

    override fun onStop() { super.onStop(); model.pause() }

    companion object { const val SHOW_EXPORTS = "ph.fluidmotion.app.EXPORTS" }
}

class App : Application() {
    override fun onCreate() {
        super.onCreate()
        Engine.init(this)
        Files.clean(this)
    }
}
