package ph.fluidmotion.app

import android.content.Context
import android.graphics.Bitmap
import android.view.Surface

/** The C++ engine, the same one the desktop app uses. Files are given as content addresses or paths. See android/native/src/jni.cpp. */
object Engine {
    init { System.loadLibrary("fluidmotion") }

    fun interface Progress { fun report(done: Long, total: Long, framesPerSecond: Double, secondsRemaining: Double): Boolean }

    external fun init(context: Context)
    external fun probe(path: String, names: Array<String?>): DoubleArray

    external fun editCurve(curve: DoubleArray, edit: Int, a: Double, b: Double, c: Double, d: Double): DoubleArray?
    external fun sampleCurve(curve: DoubleArray, from: Double, to: Double, count: Int): DoubleArray
    external fun curveRamps(curve: DoubleArray): DoubleArray
    external fun locate(curve: DoubleArray, time: Double): IntArray

    external fun describe(job: DoubleArray): DoubleArray
    external fun outputAt(job: DoubleArray, source: Double): Double
    external fun sourceAt(job: DoubleArray, output: Double): Double
    external fun export(input: String, output: String, job: DoubleArray, progress: Progress, texts: Array<String?>): DoubleArray?

    external fun createPlayer(): Long
    external fun destroyPlayer(player: Long)
    external fun setSurface(player: Long, surface: Surface?)
    external fun setSource(player: Long, path: String)
    external fun setJob(player: Long, job: DoubleArray)
    external fun setMuted(player: Long, muted: Boolean)
    external fun setCompare(player: Long, mode: Int, split: Float)
    external fun showFrame(player: Long, time: Double)
    external fun play(player: Long, time: Double)
    external fun pause(player: Long)
    external fun position(player: Long): Double
    external fun takeEnded(player: Long): Boolean
    external fun takeError(player: Long): String?
    external fun statistics(player: Long): DoubleArray

    external fun openThumbnails(path: String, width: Int, height: Int, exact: Boolean): Long
    external fun closeThumbnails(reader: Long)
    external fun thumbnail(reader: Long, time: Double, bitmap: Bitmap): Boolean
}
