package io.github.denysformiga.mkf

import android.content.Context
import android.net.wifi.WifiManager
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.ByteArrayOutputStream
import java.io.Closeable
import java.io.IOException
import java.math.BigInteger
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.Socket
import java.net.SocketTimeoutException
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.MessageDigest
import java.security.Principal
import java.security.PrivateKey
import java.security.cert.X509Certificate
import java.security.spec.ECGenParameterSpec
import java.util.Date
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLEngine
import javax.net.ssl.SSLSocket
import javax.net.ssl.X509ExtendedKeyManager
import javax.net.ssl.X509TrustManager
import javax.security.auth.x500.X500Principal

fun sha256(bytes: ByteArray): ByteArray = MessageDigest.getInstance("SHA-256").digest(bytes)

fun ByteArray.hex(): String = joinToString("") { "%02x".format(it) }

fun String.unhex(): ByteArray = chunked(2).map { it.toInt(16).toByte() }.toByteArray()

/** Same code as the computer shows (fileshare/PhoneLink.cpp): a different code means someone is in the middle. */
fun pairingCode(computerFingerprint: ByteArray, phoneFingerprint: ByteArray): String {
    val hash = sha256(computerFingerprint + phoneFingerprint)
    val value = ((hash[0].toLong() and 0xff) shl 24) or ((hash[1].toLong() and 0xff) shl 16) or
        ((hash[2].toLong() and 0xff) shl 8) or (hash[3].toLong() and 0xff)
    val digits = "%06d".format(value % 1_000_000)
    return digits.substring(0, 3) + " " + digits.substring(3)
}

/** The phone's own TLS certificate, kept in the Android Keystore. */
object Identity : X509ExtendedKeyManager() {
    private const val ALIAS = "mkf-identity"
    private val keyStore: KeyStore by lazy { KeyStore.getInstance("AndroidKeyStore").apply { load(null) } }

    @Synchronized
    fun ensure() {
        if (keyStore.containsAlias(ALIAS)) return
        val now = System.currentTimeMillis()
        val spec = KeyGenParameterSpec.Builder(ALIAS, KeyProperties.PURPOSE_SIGN)
            .setAlgorithmParameterSpec(ECGenParameterSpec("secp256r1"))
            .setDigests(
                KeyProperties.DIGEST_NONE, KeyProperties.DIGEST_SHA256,
                KeyProperties.DIGEST_SHA384, KeyProperties.DIGEST_SHA512,
            )
            .setCertificateSubject(X500Principal("CN=MKF Android"))
            .setCertificateSerialNumber(BigInteger.valueOf(now))
            .setCertificateNotBefore(Date(now - 86_400_000L))
            .setCertificateNotAfter(Date(now + 30L * 365 * 86_400_000L))
            .build()
        KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, "AndroidKeyStore").run {
            initialize(spec)
            generateKeyPair()
        }
    }

    fun fingerprint(): ByteArray {
        ensure()
        return sha256(keyStore.getCertificate(ALIAS).encoded)
    }

    private fun chain(): Array<X509Certificate> {
        ensure()
        return keyStore.getCertificateChain(ALIAS).map { it as X509Certificate }.toTypedArray()
    }

    override fun chooseClientAlias(keyType: Array<out String>?, issuers: Array<out Principal>?, socket: Socket?) = ALIAS
    override fun chooseEngineClientAlias(keyType: Array<out String>?, issuers: Array<out Principal>?, engine: SSLEngine?) = ALIAS
    override fun getClientAliases(keyType: String?, issuers: Array<out Principal>?) = arrayOf(ALIAS)
    override fun getCertificateChain(alias: String?) = chain()
    override fun getPrivateKey(alias: String?): PrivateKey {
        ensure()
        return keyStore.getKey(ALIAS, null) as PrivateKey
    }
    override fun getServerAliases(keyType: String?, issuers: Array<out Principal>?) = null
    override fun chooseServerAlias(keyType: String?, issuers: Array<out Principal>?, socket: Socket?) = null
}

/** The computer's certificate is checked against the fingerprint saved at pairing, not against CAs. */
private object AcceptAnyCertificate : X509TrustManager {
    override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) {}
    override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {}
    override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
}

class WrongComputerException : IOException("o certificado do computador não é o que foi pareado")

/** A TLS connection to a computer speaking MKF's line-delimited JSON. */
class Link private constructor(private val socket: SSLSocket, val peerFingerprint: ByteArray) : Closeable {
    private val input = BufferedInputStream(socket.inputStream, 256 * 1024)
    private val output = BufferedOutputStream(socket.outputStream, 256 * 1024)
    private val writeLock = Any()

    companion object {
        private val context: SSLContext by lazy {
            SSLContext.getInstance("TLS").apply { init(arrayOf(Identity), arrayOf(AcceptAnyCertificate), null) }
        }

        /** Connects and checks the computer's certificate fingerprint (hex) when [expected] is given. */
        fun open(host: String, port: Int, expected: String?): Link {
            val socket = context.socketFactory.createSocket() as SSLSocket
            try {
                socket.connect(InetSocketAddress(host, port), 5000)
                socket.soTimeout = 15000
                socket.startHandshake()
                val fingerprint = sha256(socket.session.peerCertificates[0].encoded)
                if (expected != null && !expected.equals(fingerprint.hex(), ignoreCase = true))
                    throw WrongComputerException()
                return Link(socket, fingerprint)
            } catch (e: Exception) {
                runCatching { socket.close() }
                throw e
            }
        }
    }

    fun send(message: JSONObject) {
        val bytes = (message.toString() + "\n").toByteArray()
        synchronized(writeLock) {
            output.write(bytes)
            output.flush()
        }
    }

    /** Raw bytes after a stream header (one writer only). */
    fun write(buffer: ByteArray, length: Int) = output.write(buffer, 0, length)

    fun flush() = output.flush()

    /** One JSON line, or null when the computer closed the connection. Throws SocketTimeoutException. */
    fun receive(timeoutMs: Int): JSONObject? {
        socket.soTimeout = timeoutMs
        val line = ByteArrayOutputStream()
        while (true) {
            val c = input.read()
            if (c < 0) return null
            if (c == '\n'.code) break
            line.write(c)
            if (line.size() > 64 * 1024 * 1024) throw IOException("linha grande demais")
        }
        return JSONObject(line.toString(Charsets.UTF_8.name()))
    }

    fun read(buffer: ByteArray, length: Int, timeoutMs: Int): Int {
        socket.soTimeout = timeoutMs
        return input.read(buffer, 0, length)
    }

    override fun close() {
        runCatching { socket.close() }
    }
}

data class Found(val id: String, val name: String, val os: String, val host: String, val port: Int)

/** Finds the computers running MKF on the local network (UDP broadcast on the file share port + 1). */
object Discovery {
    const val DEFAULT_PORT = 24802

    fun scan(context: Context, timeoutMs: Long = 1500): List<Found> {
        val wifi = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        val lock = wifi.createMulticastLock("mkf-discovery").apply {
            setReferenceCounted(false)
            acquire()
        }
        val found = linkedMapOf<String, Found>()
        try {
            DatagramSocket().use { socket ->
                socket.broadcast = true
                socket.soTimeout = 250
                val payload = """{"t":"discover","v":1}""".toByteArray()
                for (address in broadcastAddresses()) {
                    runCatching { socket.send(DatagramPacket(payload, payload.size, address, DEFAULT_PORT + 1)) }
                }
                val buffer = ByteArray(4096)
                val deadline = System.currentTimeMillis() + timeoutMs
                while (System.currentTimeMillis() < deadline) {
                    try {
                        val packet = DatagramPacket(buffer, buffer.size)
                        socket.receive(packet)
                        val reply = JSONObject(String(packet.data, 0, packet.length))
                        if (reply.optString("t") != "mkf") continue
                        val id = reply.getString("fp")
                        found[id] = Found(
                            id, reply.optString("name", "computador"), reply.optString("os"),
                            packet.address.hostAddress ?: continue, reply.optInt("port", DEFAULT_PORT),
                        )
                    } catch (_: SocketTimeoutException) {
                    } catch (_: Exception) {
                    }
                }
            }
        } finally {
            lock.release()
        }
        return found.values.toList()
    }

    private fun broadcastAddresses(): List<InetAddress> {
        val addresses = mutableListOf<InetAddress>()
        runCatching {
            for (networkInterface in NetworkInterface.getNetworkInterfaces()) {
                if (!networkInterface.isUp || networkInterface.isLoopback) continue
                for (address in networkInterface.interfaceAddresses) address.broadcast?.let { addresses += it }
            }
        }
        addresses += InetAddress.getByName("255.255.255.255")
        return addresses.distinct()
    }
}
