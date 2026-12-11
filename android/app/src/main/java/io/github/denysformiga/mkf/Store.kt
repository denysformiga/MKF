package io.github.denysformiga.mkf

import android.content.Context
import android.content.Intent
import android.os.Build
import android.provider.Settings
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.core.content.pm.ShortcutInfoCompat
import androidx.core.content.pm.ShortcutManagerCompat
import androidx.core.graphics.drawable.IconCompat
import org.json.JSONArray
import org.json.JSONObject

/** A paired computer. [id] is the SHA-256 of its certificate (hex). */
data class Computer(val id: String, val name: String, val os: String, val host: String, val port: Int) {
    val isMac get() = os == "macos"

    fun toJson(): JSONObject = JSONObject()
        .put("id", id).put("name", name).put("os", os).put("host", host).put("port", port)

    companion object {
        fun fromJson(o: JSONObject) = Computer(
            o.getString("id"), o.optString("name"), o.optString("os"), o.optString("host"),
            o.optInt("port", Discovery.DEFAULT_PORT),
        )
    }
}

object Store {
    private const val SHARE_CATEGORY = "io.github.denysformiga.mkf.SHARE_TARGET"

    private fun prefs(context: Context) = context.getSharedPreferences("mkf", Context.MODE_PRIVATE)

    @Synchronized
    fun computers(context: Context): List<Computer> {
        val array = JSONArray(prefs(context).getString("computers", "[]"))
        return (0 until array.length()).map { Computer.fromJson(array.getJSONObject(it)) }
    }

    @Synchronized
    private fun save(context: Context, list: List<Computer>) {
        prefs(context).edit().putString("computers", JSONArray(list.map { it.toJson() }).toString()).apply()
        publishShareTargets(context, list)
    }

    @Synchronized
    fun upsert(context: Context, computer: Computer) {
        val list = computers(context).filter { it.id != computer.id } + computer
        save(context, list)
    }

    @Synchronized
    fun remove(context: Context, id: String) = save(context, computers(context).filter { it.id != id })

    fun find(context: Context, id: String?) = computers(context).firstOrNull { it.id == id }

    fun deviceName(context: Context): String =
        prefs(context).getString("name", null)
            ?: Settings.Global.getString(context.contentResolver, Settings.Global.DEVICE_NAME)
            ?: Build.MODEL

    fun setDeviceName(context: Context, name: String) = prefs(context).edit().putString("name", name.trim()).apply()

    fun startOnBoot(context: Context) = prefs(context).getBoolean("boot", true)

    fun setStartOnBoot(context: Context, value: Boolean) = prefs(context).edit().putBoolean("boot", value).apply()

    /** The computers appear in Android's share sheet, with a desktop or laptop icon. */
    fun publishShareTargets(context: Context, list: List<Computer> = computers(context)) {
        val shortcuts = list.take(ShortcutManagerCompat.getMaxShortcutCountPerActivity(context).coerceAtMost(4))
            .map { computer ->
                ShortcutInfoCompat.Builder(context, "computer-${computer.id}")
                    .setShortLabel(computer.name)
                    .setLongLabel("Enviar para ${computer.name}")
                    .setIcon(IconCompat.createWithResource(context, if (computer.isMac) R.drawable.ic_laptop else R.drawable.ic_desktop))
                    .setIntent(Intent(context, ShareActivity::class.java).setAction(Intent.ACTION_DEFAULT))
                    .setCategories(setOf(SHARE_CATEGORY))
                    .setLongLived(true)
                    .build()
            }
        runCatching { ShortcutManagerCompat.setDynamicShortcuts(context, shortcuts) }
    }

    fun computerIdFromShortcut(shortcutId: String?) = shortcutId?.removePrefix("computer-")
}

/** What the screens show: connection state and transfers. Written from service threads. */
object Status {
    val connected = mutableStateMapOf<String, Boolean>()
    val messages = mutableStateListOf<String>()

    fun log(message: String) {
        messages.add(0, message)
        while (messages.size > 20) messages.removeAt(messages.size - 1)
    }
}
