package io.github.denysformiga.mkf

import android.Manifest
import android.content.ClipboardManager
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.PixelFormat
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.WindowManager

/**
 * Sends what is copied on the phone to the computers without a tap.
 *
 * Android only lets the app in front read the clipboard. But when something
 * is copied, the system logs that it did not tell MKF (its clipboard listener
 * is not allowed to know): MKF reads the system log (READ_LOGS, granted once
 * from a computer with adb), and on that line puts a 1-pixel window over the
 * screen for an instant, which makes it the app in front ("appear on top"),
 * reads the clipboard and removes the window.
 *
 * Since Android 13 the system asks the user before an app reads the log; it
 * asks only while MKF is in front, so after the phone restarts the user opens
 * MKF once and taps Allow. The log reader then runs until the app is closed.
 */
class AutoCopy(private val context: Context, private val onText: (String) -> Unit) {

    companion object {
        fun hasLogPermission(context: Context) =
            context.checkSelfPermission(Manifest.permission.READ_LOGS) == PackageManager.PERMISSION_GRANTED

        fun canDrawOverlay(context: Context) = Settings.canDrawOverlays(context)

        /** Whether the log reader sees system lines (the user allowed it). */
        @Volatile var working = false
            private set
    }

    private val main = Handler(Looper.getMainLooper())
    private val clipboard = context.getSystemService(ClipboardManager::class.java)
    private val listener = ClipboardManager.OnPrimaryClipChangedListener { readClipboard() }
    @Volatile private var process: Process? = null
    @Volatile private var ownClipAt = 0L
    private var window: View? = null
    private var lastSeen = ""

    val running get() = process?.isAlive == true

    /** Starts reading the log (asks the user on Android 13+ if MKF is in front). */
    fun start() {
        if (running) return
        working = false
        // the system logs a line for this listener on every copy (when MKF is not in front)
        main.post { runCatching { clipboard.removePrimaryClipChangedListener(listener) }; clipboard.addPrimaryClipChangedListener(listener) }
        val started = try {
            ProcessBuilder(
                "logcat", "-T", "1", "-v", "brief", "ClipboardService:*", "ActivityTaskManager:I", "ActivityManager:I", "*:S",
            ).redirectErrorStream(true).start()
        } catch (e: Exception) {
            Log.w("MKF", "não foi possível ler o log: $e")
            return
        }
        process = started
        Thread({ readLog(started) }, "mkf-autocopy").apply { isDaemon = true }.start()
    }

    fun stop() {
        process?.destroy()
        process = null
        working = false
        main.post { runCatching { clipboard.removePrimaryClipChangedListener(listener) }; removeWindow() }
    }

    /** MKF itself changed the clipboard (something copied on a computer): not an event to send back. */
    fun ownChange() {
        ownClipAt = System.currentTimeMillis()
    }

    private fun readLog(process: Process) {
        val ours = "Denying clipboard access to ${context.packageName}"
        try {
            process.inputStream.bufferedReader().forEachLine { line ->
                // lines of other processes only arrive when reading the log is allowed
                if (!working && (line.contains("ActivityTaskManager") || line.contains("ActivityManager") || line.contains("ClipboardService"))) {
                    working = true
                    Status.log("Cópia automática do celular ligada")
                }
                if (line.contains(ours)) main.post { readWithWindow() }
            }
        } catch (_: Exception) {
        }
        working = false
    }

    /** Becomes the app in front for an instant to read the clipboard. */
    private fun readWithWindow() {
        if (window != null || System.currentTimeMillis() - ownClipAt < 2000 || !canDrawOverlay(context)) return
        val view = object : View(context) {
            override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
                super.onWindowFocusChanged(hasWindowFocus)
                if (hasWindowFocus) {
                    readClipboard()
                    removeWindow()
                }
            }
        }
        val params = WindowManager.LayoutParams(
            1, 1, WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL or WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM,
            PixelFormat.TRANSPARENT,
        ).apply { gravity = Gravity.TOP or Gravity.START }
        try {
            context.getSystemService(WindowManager::class.java).addView(view, params)
            window = view
            main.postDelayed({ removeWindow() }, 1500)
        } catch (e: Exception) {
            Log.w("MKF", "não foi possível abrir a janela invisível: $e")
        }
    }

    private fun removeWindow() {
        val view = window ?: return
        window = null
        runCatching { context.getSystemService(WindowManager::class.java).removeView(view) }
    }

    private fun readClipboard() {
        if (System.currentTimeMillis() - ownClipAt < 2000) return
        val clip = runCatching { clipboard.primaryClip }.getOrNull() ?: return
        if (clip.itemCount == 0) return
        val item = clip.getItemAt(0)
        if (item.uri != null) return // images and files: one tap (the tile), they go to Downloads
        val text = item.coerceToText(context)?.toString() ?: return
        if (text.isEmpty() || text == lastSeen) return
        lastSeen = text
        onText(text)
    }
}
