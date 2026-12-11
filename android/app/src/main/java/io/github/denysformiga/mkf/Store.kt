package io.github.denysformiga.mkf

import android.content.Context
import android.content.Intent
import android.os.Build
import android.provider.Settings
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.pm.ShortcutInfoCompat
import androidx.core.content.pm.ShortcutManagerCompat
import androidx.core.graphics.drawable.IconCompat
import org.json.JSONArray
import org.json.JSONObject

/**
 * A paired computer. [id] is the SHA-256 of its certificate (hex).
 * [addrs] are all its addresses (Tailscale included), to reach it away from home.
 * [mac] wakes it (Wake-on-LAN): reported by the computer unless [macCustom].
 * [state] is what the computer said last: "on", "sleep", "shutdown" or "closed", at [stateAt].
 * [powerActions] is what the phone may ask it: "sleep", "hibernate".
 */
data class Computer(
    val id: String,
    val name: String,
    val os: String,
    val host: String,
    val port: Int,
    val addrs: List<String> = emptyList(),
    val mac: String = "",
    val macCustom: Boolean = false,
    val state: String = "",
    val stateAt: Long = 0,
    val powerActions: List<String> = emptyList(),
) {
    val isMac get() = os == "macos"

    /** Where to try connecting: the last address that worked first. */
    val hosts get() = (listOf(host) + addrs).filter { it.isNotBlank() }.distinct()

    fun toJson(): JSONObject = JSONObject()
        .put("id", id).put("name", name).put("os", os).put("host", host).put("port", port)
        .put("addrs", JSONArray(addrs)).put("mac", mac).put("macCustom", macCustom)
        .put("state", state).put("stateAt", stateAt).put("power", JSONArray(powerActions))

    companion object {
        fun fromJson(o: JSONObject) = Computer(
            o.getString("id"), o.optString("name"), o.optString("os"), o.optString("host"),
            o.optInt("port", Discovery.DEFAULT_PORT),
            o.optJSONArray("addrs")?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: emptyList(),
            o.optString("mac"), o.optBoolean("macCustom"), o.optString("state"), o.optLong("stateAt"),
            o.optJSONArray("power")?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: emptyList(),
        )

        /** The MAC to wake a computer with, from the cards it reports: wired first. */
        fun preferredMac(cards: JSONArray?): String {
            if (cards == null) return ""
            val list = (0 until cards.length()).map { cards.getJSONObject(it) }
            return (list.firstOrNull { !it.optBoolean("wifi") } ?: list.firstOrNull())?.optString("mac").orEmpty()
        }
    }
}

/** The relay at home (see relay/ in the repository), reached over Tailscale. */
data class Relay(val host: String, val token: String) {
    val configured get() = host.isNotBlank() && token.isNotBlank()
}

/** A Tuya / Smart Life smart plug, switched through the Tuya cloud API. */
data class Plug(val endpoint: String, val accessId: String, val secret: String, val deviceId: String) {
    val configured get() = endpoint.isNotBlank() && accessId.isNotBlank() && secret.isNotBlank() && deviceId.isNotBlank()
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

    /** Changes a saved computer, if it is still paired. */
    @Synchronized
    fun update(context: Context, id: String, change: (Computer) -> Computer): Computer? {
        val current = find(context, id) ?: return null
        val updated = change(current)
        if (updated != current) upsert(context, updated)
        return updated
    }

    fun relay(context: Context) = prefs(context).let { Relay(it.getString("relayHost", "")!!, it.getString("relayToken", "")!!) }

    fun setRelay(context: Context, relay: Relay) =
        prefs(context).edit().putString("relayHost", relay.host.trim()).putString("relayToken", relay.token.trim()).apply()

    fun plug(context: Context) = prefs(context).let {
        Plug(
            it.getString("plugEndpoint", "https://openapi.tuyaus.com")!!, it.getString("plugAccessId", "")!!,
            it.getString("plugSecret", "")!!, it.getString("plugDevice", "")!!,
        )
    }

    fun setPlug(context: Context, plug: Plug) = prefs(context).edit()
        .putString("plugEndpoint", plug.endpoint.trim()).putString("plugAccessId", plug.accessId.trim())
        .putString("plugSecret", plug.secret.trim()).putString("plugDevice", plug.deviceId.trim()).apply()

    fun deviceName(context: Context): String =
        prefs(context).getString("name", null)
            ?: Settings.Global.getString(context.contentResolver, Settings.Global.DEVICE_NAME)
            ?: Build.MODEL

    fun setDeviceName(context: Context, name: String) = prefs(context).edit().putString("name", name.trim()).apply()

    /** Put on the phone's clipboard what is copied on the computers. */
    fun receiveClipboard(context: Context) = prefs(context).getBoolean("clipReceive", true)

    fun setReceiveClipboard(context: Context, value: Boolean) = prefs(context).edit().putBoolean("clipReceive", value).apply()

    /** Send what is copied on the phone to the computers without a tap (AutoCopy). */
    fun autoCopy(context: Context) = prefs(context).getBoolean("autoCopy", false)

    fun setAutoCopy(context: Context, value: Boolean) = prefs(context).edit().putBoolean("autoCopy", value).apply()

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

    /** Apps that switch the server's smart plug, in order of preference: package and name. */
    private val plugApps = listOf(
        "com.tuya.smartlife" to "Smart Life",
        "com.google.android.apps.chromecast.app" to "Google Home",
        "com.amazon.dee.app" to "Alexa",
        "com.tuya.smart" to "Tuya Smart",
    )

    /** The installed app to switch on the plug with, as (launch intent, name). */
    fun plugApp(context: Context): Pair<Intent, String>? = plugApps.firstNotNullOfOrNull { (pkg, name) ->
        context.packageManager.getLaunchIntentForPackage(pkg)?.let { it.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK) to name }
    }
}

/** What the screens show: connection state and transfers. Written from service threads. */
object Status {
    val connected = mutableStateMapOf<String, Boolean>()
    val messages = mutableStateListOf<String>()

    /** The computer being woken (Ligar), what is happening, and whether the user must switch on the plug. */
    var waking by mutableStateOf<String?>(null)
    var wakeText by mutableStateOf("")
    var wakeNeedsPlug by mutableStateOf(false)

    fun log(message: String) {
        messages.add(0, message)
        while (messages.size > 20) messages.removeAt(messages.size - 1)
    }
}
