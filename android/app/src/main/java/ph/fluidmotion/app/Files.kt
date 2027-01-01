package ph.fluidmotion.app

import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.system.Os
import android.system.OsConstants
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException

/** Getting videos in and finished files out. */
object Files {
    private fun imports(context: Context) = File(context.cacheDir, "imports").apply { mkdirs() }
    /** Exports are written here and only go to the gallery when they are complete. */
    fun renders(context: Context) = File(context.noBackupFilesDir, "renders").apply { mkdirs() }

    /** Leftovers of a run that was cut short. */
    fun clean(context: Context) { renders(context).deleteRecursively(); imports(context).deleteRecursively() }

    fun name(context: Context, uri: Uri): String = runCatching {
        context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { if (it.moveToFirst()) it.getString(0) else null }
    }.getOrNull() ?: uri.lastPathSegment?.substringAfterLast('/') ?: "Video"

    /** Blocks. */
    fun open(context: Context, uri: Uri): Video {
        // Keeps the permission for exports that run after the app was left.
        runCatching { context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) }
        val name = name(context, uri)
        val path = readable(context, uri, name)
        val names = arrayOfNulls<String>(1)
        val d = Engine.probe(path, names)
        return Video(path, name, d[0].toInt(), d[1].toInt(), d[2], d[3], d[4].toInt(), d[5] != 0.0, d[6] != 0.0, names[0] ?: "")
    }

    /** The engine jumps around in a file. Some providers, such as cloud storage, only hand it out from start to end: those get copied. */
    private fun readable(context: Context, uri: Uri, name: String): String {
        if (uri.scheme == "file") return uri.path!!
        val file = context.contentResolver.openFileDescriptor(uri, "r") ?: throw IOException("This video cannot be opened.")
        file.use {
            if (runCatching { Os.lseek(it.fileDescriptor, 0, OsConstants.SEEK_CUR) }.isSuccess) return uri.toString()
            val copy = File.createTempFile("video", "." + name.substringAfterLast('.', "mp4"), imports(context))
            try { FileInputStream(it.fileDescriptor).use { input -> FileOutputStream(copy).use(input::copyTo) } }
            catch (e: IOException) { copy.delete(); throw e }
            return copy.path
        }
    }

    /** Moves a finished file into Movies/FluidMotion, where the gallery finds it. */
    fun publish(context: Context, file: File, name: String): Uri {
        val resolver = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Video.Media.DISPLAY_NAME, name)
            put(MediaStore.Video.Media.MIME_TYPE, "video/mp4")
            put(MediaStore.Video.Media.RELATIVE_PATH, Environment.DIRECTORY_MOVIES + "/FluidMotion")
            put(MediaStore.Video.Media.IS_PENDING, 1)
        }
        val uri = resolver.insert(MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), values) ?: throw IOException("The gallery did not accept the video.")
        try {
            resolver.openFileDescriptor(uri, "w")!!.use { target ->
                FileInputStream(file).channel.use { from ->
                    FileOutputStream(target.fileDescriptor).channel.use { to ->
                        var at = 0L
                        while (at < from.size()) at += from.transferTo(at, 16L shl 20, to).also { if (it <= 0) throw IOException("The video could not be saved.") }
                    }
                }
            }
            resolver.update(uri, ContentValues().apply { put(MediaStore.Video.Media.IS_PENDING, 0) }, null, null)
        } catch (e: Exception) {
            resolver.delete(uri, null, null)
            throw e
        }
        file.delete()
        return uri
    }
}
