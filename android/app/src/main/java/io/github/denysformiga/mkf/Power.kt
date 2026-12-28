package io.github.denysformiga.mkf

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.net.Socket
import java.net.URL
import java.security.MessageDigest
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec
import javax.net.ssl.HttpsURLConnection
import kotlin.concurrent.thread

/**
 * Waking computers: Wake-on-LAN on the home network, through the relay at
 * home when away (over Tailscale), and switching on the relay's smart plug
 * first when the relay itself is off.
 */
object Power {
    const val RELAY_PORT = 24805

    // ----------------------------------------------------------- Wake-on-LAN

    fun magicPacket(mac: String): ByteArray {
        val digits = mac.filter { it.isLetterOrDigit() }
        require(digits.length == 12) { "endereço MAC inválido: $mac" }
        val address = digits.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
        return ByteArray(6) { 0xff.toByte() } + (1..16).flatMap { address.toList() }
    }

    /** Broadcasts the magic packet on the networks the phone is on (works at home). */
    fun sendLocal(mac: String) {
        val packet = magicPacket(mac)
        runCatching {
            DatagramSocket().use { socket ->
                socket.broadcast = true
                repeat(3) {
                    for (address in Discovery.broadcastAddresses()) for (port in listOf(9, 7)) {
                        runCatching { socket.send(DatagramPacket(packet, packet.size, address, port)) }
                    }
                    Thread.sleep(150)
                }
            }
        }
    }

    // ----------------------------------------------------------------- relay

    private fun relayRequest(relay: Relay, request: JSONObject, timeoutMs: Int = 5000): JSONObject {
        val host = relay.host.substringBefore(':')
        val port = relay.host.substringAfter(':', "").toIntOrNull() ?: RELAY_PORT
        Socket().use { socket ->
            socket.connect(InetSocketAddress(host, port), timeoutMs)
            socket.soTimeout = timeoutMs
            socket.getOutputStream().write((request.put("token", relay.token).toString() + "\n").toByteArray())
            val reply = socket.getInputStream().bufferedReader().readLine() ?: throw IOException("a ponte não respondeu")
            val json = JSONObject(reply)
            if (!json.optBoolean("ok")) throw RelayRefusedException(json.optString("err", "a ponte recusou o pedido"))
            return json
        }
    }

    /** The relay is on, but does not accept the request (e.g. wrong code). */
    class RelayRefusedException(message: String) : IOException(message)

    /** The relay's name when it answers, null when it does not. Throws [RelayRefusedException]. */
    fun relayHello(relay: Relay): String? = try {
        relayRequest(relay, JSONObject().put("t", "hello"), 3000).optString("name")
    } catch (e: RelayRefusedException) {
        throw e
    } catch (_: Exception) {
        null
    }

    fun relayWake(relay: Relay, mac: String) {
        relayRequest(relay, JSONObject().put("t", "wake").put("mac", mac))
    }

    /** Whether the relay sees the computer on the home network (null: relay unreachable). */
    fun relayProbe(relay: Relay, computer: Computer): Boolean? = runCatching {
        val lan = computer.hosts.filter { !isTailscale(it) }
        relayRequest(relay, JSONObject().put("t", "probe").put("hosts", JSONArray(lan)).put("port", computer.port))
            .optBoolean("up")
    }.getOrNull()

    fun isTailscale(address: String): Boolean {
        val parts = address.split('.').mapNotNull { it.toIntOrNull() }
        return parts.size == 4 && parts[0] == 100 && parts[1] in 64..127
    }

    /**
     * Whether MKF answers on the computer, at home or over Tailscale. All its
     * addresses are tried at once: a computer that is off answers on none.
     */
    fun isReachable(computer: Computer, timeoutMs: Int = 1500): Boolean {
        val hosts = computer.hosts.filter { !it.startsWith("169.254.") }
        val up = AtomicBoolean(false)
        hosts.map { host ->
            thread {
                if (runCatching { Socket().use { it.connect(InetSocketAddress(host, computer.port), timeoutMs) } }.isSuccess) {
                    up.set(true)
                }
            }
        }.forEach { it.join() }
        return up.get()
    }

    /** Why a computer that got the packet may still not have started. */
    fun wakeAdvice(computer: Computer): String =
        if (computer.isMac) {
            "Macs dormindo no Wi-Fi nem sempre acordam pela rede, e desligados nunca acordam."
        } else {
            "O pedido foi enviado, mas ele não ligou. O Windows não deixa a placa de rede pronta para acordar quando " +
                "é desligado em Iniciar → Desligar. Para ligar pelo celular, use Hibernar ou Dormir em vez de Desligar."
        }

    // ---------------------------------------------------------- Tuya plug

    /** Tuya cloud API (Smart Life devices): https://developer.tuya.com */
    object Tuya {
        private fun sha256Hex(data: ByteArray) =
            MessageDigest.getInstance("SHA-256").digest(data).joinToString("") { "%02x".format(it) }

        private fun hmac(secret: String, text: String): String {
            val mac = Mac.getInstance("HmacSHA256").apply { init(SecretKeySpec(secret.toByteArray(), "HmacSHA256")) }
            return mac.doFinal(text.toByteArray()).joinToString("") { "%02X".format(it) }
        }

        private fun call(plug: Plug, method: String, path: String, body: String?, token: String?): JSONObject {
            val t = System.currentTimeMillis().toString()
            val nonce = UUID.randomUUID().toString()
            val stringToSign = "$method\n${sha256Hex((body ?: "").toByteArray())}\n\n$path"
            val sign = hmac(plug.secret, plug.accessId + (token ?: "") + t + nonce + stringToSign)
            val connection = URL(plug.endpoint.trimEnd('/') + path).openConnection() as HttpsURLConnection
            connection.requestMethod = method
            connection.connectTimeout = 10000
            connection.readTimeout = 10000
            connection.setRequestProperty("client_id", plug.accessId)
            connection.setRequestProperty("sign", sign)
            connection.setRequestProperty("t", t)
            connection.setRequestProperty("nonce", nonce)
            connection.setRequestProperty("sign_method", "HMAC-SHA256")
            if (token != null) connection.setRequestProperty("access_token", token)
            if (body != null) {
                connection.doOutput = true
                connection.setRequestProperty("Content-Type", "application/json")
                connection.outputStream.use { it.write(body.toByteArray()) }
            }
            val text = (if (connection.responseCode < 400) connection.inputStream else connection.errorStream)
                ?.bufferedReader()?.readText() ?: "{}"
            val json = JSONObject(text)
            if (!json.optBoolean("success")) throw IOException("Tuya: ${json.optString("msg", "erro ${connection.responseCode}")}")
            return json
        }

        private fun token(plug: Plug): String =
            call(plug, "GET", "/v1.0/token?grant_type=1", null, null).getJSONObject("result").getString("access_token")

        /** The plug's switch codes and values, e.g. "switch_1=true". */
        fun status(plug: Plug): String {
            val result = call(plug, "GET", "/v1.0/iot-03/devices/${plug.deviceId}/status", null, token(plug))
                .getJSONArray("result")
            return (0 until result.length()).map { result.getJSONObject(it) }
                .filter { it.optString("code").startsWith("switch") }
                .joinToString { "${it.optString("code")}=${it.opt("value")}" }
        }

        fun setSwitch(plug: Plug, on: Boolean) {
            val body = JSONObject().put(
                "commands", JSONArray().put(JSONObject().put("code", "switch_1").put("value", on)),
            ).toString()
            call(plug, "POST", "/v1.0/iot-03/devices/${plug.deviceId}/commands", body, token(plug))
        }
    }

    // ------------------------------------------------------ one tap wake

    /**
     * Wakes [computer] from wherever the phone is: on the home network
     * directly; away through the relay, switching on its smart plug and
     * waiting for it to boot when it is off. Without a plug configured,
     * [needPlug] asks the user to switch the plug on (Smart Life, Google
     * Home, Alexa) and the relay is awaited. Blocking: call on a background
     * thread. [progress] gets a short status text; returns true once the
     * computer answers.
     */
    fun wake(context: Context, computer: Computer, needPlug: () -> Unit = {}, progress: (String) -> Unit): Boolean {
        // the packet goes first: it does no harm to a computer that is on, and
        // finding out that one is off takes seconds
        val relay = Store.relay(context)
        val plug = Store.plug(context)
        progress("Acordando ${computer.name}…")
        if (computer.mac.isNotBlank()) sendLocal(computer.mac)
        if (isReachable(computer)) {
            progress("${computer.name} já está ligado")
            return true
        }
        if (computer.mac.isBlank()) {
            progress("Falta o endereço MAC de ${computer.name}")
            return false
        }

        if (relay.configured) {
            var relayName = try {
                relayHello(relay)
            } catch (e: RelayRefusedException) {
                progress("A ponte recusou o pedido: ${e.message}. Confira o código da ponte nas configurações do MKF.")
                return false
            }
            if (relayName == null && plug.configured) {
                progress("Ligando a tomada do servidor…")
                try {
                    Tuya.setSwitch(plug, true)
                } catch (e: Exception) {
                    progress("Não foi possível ligar a tomada: ${e.message}")
                    return false
                }
                val started = System.currentTimeMillis()
                while (relayName == null && System.currentTimeMillis() - started < 5 * 60_000) {
                    progress("Esperando o servidor ligar… ${(System.currentTimeMillis() - started) / 1000}s")
                    Thread.sleep(10_000)
                    relayName = relayHello(relay)
                }
            }
            if (relayName == null && !plug.configured) {
                // at home the packet above may have been enough
                val local = System.currentTimeMillis()
                while (System.currentTimeMillis() - local < 15_000) {
                    if (isReachable(computer)) {
                        progress("${computer.name} ligado")
                        return true
                    }
                    Thread.sleep(3000)
                }
                // the relay is off: the user switches its plug on, MKF waits for it to boot
                needPlug()
                val started = System.currentTimeMillis()
                while (relayName == null && System.currentTimeMillis() - started < 8 * 60_000) {
                    progress("Ligue a tomada do servidor. Esperando a ponte… ${(System.currentTimeMillis() - started) / 1000}s")
                    Thread.sleep(10_000)
                    relayName = relayHello(relay)
                }
                if (relayName == null) {
                    progress("A ponte não respondeu em 8 minutos. Confira se o Tailscale está ligado no celular, a tomada do servidor e se ele liga sozinho quando recebe energia.")
                    return false
                }
            }
            if (relayName != null) {
                progress("Acordando ${computer.name} pela ponte ($relayName)…")
                runCatching { relayWake(relay, computer.mac) }.onFailure { progress("Ponte: ${it.message}") }
            } else {
                progress("O servidor não ligou a tempo")
                return false
            }
        }

        val started = System.currentTimeMillis()
        var lastPacket = started
        while (System.currentTimeMillis() - started < 4 * 60_000) {
            if (isReachable(computer) || (relay.configured && relayProbe(relay, computer) == true)) {
                progress("${computer.name} ligado")
                return true
            }
            progress("Esperando ${computer.name} ligar… ${(System.currentTimeMillis() - started) / 1000}s")
            if (System.currentTimeMillis() - lastPacket > 30_000) {
                lastPacket = System.currentTimeMillis()
                sendLocal(computer.mac)
                if (relay.configured) runCatching { relayWake(relay, computer.mac) }
            }
            Thread.sleep(5000)
        }
        progress(wakeAdvice(computer))
        return false
    }

    fun describeState(computer: Computer, connected: Boolean): String {
        if (connected) return "Ligado"
        if (computer.stateAt <= 0) return "Sem resposta"
        val sameDay = SimpleDateFormat("yyyyMMdd", Locale.ROOT).let {
            it.format(Date()) == it.format(Date(computer.stateAt))
        }
        val time = SimpleDateFormat(if (sameDay) "HH:mm" else "dd/MM HH:mm", Locale.ROOT).format(Date(computer.stateAt))
        return when (computer.state) {
            "sleep" -> "Dormindo desde $time"
            "shutdown" -> "Desligado desde $time"
            "closed" -> "MKF fechado desde $time"
            else -> "Sem resposta (visto ${if (sameDay) "às" else "em"} $time)"
        }
    }
}
