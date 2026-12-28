package io.github.denysformiga.mkf

import android.app.DownloadManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.net.Uri
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import java.io.File
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.net.SocketTimeoutException
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.Executors

/**
 * Keeps a connection to every paired computer while the screen is on, and
 * none while it is off, so it costs almost no battery. Receives the files the
 * computers send ("Enviar para o celular") into Download/, and sends what is
 * shared to a computer from the Android share sheet.
 */
class MkfService : Service() {

    companion object {
        const val ACTION_SEND = "io.github.denysformiga.mkf.SEND"
        const val ACTION_REFRESH = "io.github.denysformiga.mkf.REFRESH"
        const val ACTION_DOWNLOAD_CLIP = "io.github.denysformiga.mkf.DOWNLOAD_CLIP"
        /** The app is in front or the setting changed: (re)start the automatic copy. */
        const val ACTION_AUTOCOPY = "io.github.denysformiga.mkf.AUTOCOPY"
        const val EXTRA_COMPUTER = "computer"
        /** EXTRA_COMPUTER value: every connected computer (text copied on the phone). */
        const val ALL_COMPUTERS = "*"
        const val EXTRA_TEXT = "text"
        const val EXTRA_CLIP = "clip"
        /** Wakes a computer (EXTRA_COMPUTER): runs here, so it goes on while the user is in another app. */
        const val ACTION_WAKE = "io.github.denysformiga.mkf.WAKE"
        /** Asks a computer to sleep or hibernate (EXTRA_COMPUTER, EXTRA_POWER). */
        const val ACTION_POWER = "io.github.denysformiga.mkf.POWER"
        const val EXTRA_POWER = "power"

        private const val CHANNEL_STATUS = "status"
        private const val CHANNEL_TRANSFERS = "transfers"
        private const val CHANNEL_CLIPBOARD = "copied-files"
        private const val CLIP_FILES_ID = 2
        private const val AUTOCOPY_ID = 3
        private const val STATUS_ID = 1
        private const val CHUNK = 256 * 1024

        fun start(context: Context, intent: Intent = Intent(context, MkfService::class.java)) {
            ContextCompat.startForegroundService(context, intent.setClass(context, MkfService::class.java))
        }

        fun refresh(context: Context) = start(context, Intent(ACTION_REFRESH))

        /**
         * Texts that went between this phone and the computers lately. The
         * computers pass the clipboard to each other too (mouse and keyboard
         * sharing), so the same text can come back from another computer:
         * it must not replace what was copied on the phone since.
         */
        private val recentTexts = ArrayDeque<String>()

        @Synchronized
        fun rememberText(text: String) {
            recentTexts.remove(text)
            recentTexts.addLast(text)
            while (recentTexts.size > 10) recentTexts.removeFirst()
        }

        @Synchronized
        fun isRecentText(text: String) = recentTexts.contains(text)
    }

    private class Upload(
        val id: String, val computerId: String, val uris: List<Uri>, val names: List<String>, val sizes: List<Long>,
    )

    private val executor = Executors.newCachedThreadPool()
    private val links = ConcurrentHashMap<String, ComputerLink>()
    private val uploads = ConcurrentHashMap<String, Upload>()
    private val main = Handler(Looper.getMainLooper())
    private var autoCopy: AutoCopy? = null
    @Volatile private var screenOn = true
    private lateinit var notifications: NotificationManager

    private val screenReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            when (intent.action) {
                Intent.ACTION_SCREEN_OFF -> {
                    screenOn = false
                    disconnectAll()
                }
                Intent.ACTION_SCREEN_ON, Intent.ACTION_USER_PRESENT -> {
                    screenOn = true
                    connectAll()
                }
            }
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        notifications = getSystemService(NotificationManager::class.java)
        notifications.createNotificationChannel(
            NotificationChannel(CHANNEL_STATUS, "Conexão", NotificationManager.IMPORTANCE_MIN).apply {
                description = "Mostra a quais computadores o MKF está conectado"
                setShowBadge(false)
            },
        )
        notifications.createNotificationChannel(
            NotificationChannel(CHANNEL_TRANSFERS, "Envios e recebimentos", NotificationManager.IMPORTANCE_DEFAULT),
        )
        notifications.createNotificationChannel(
            // shown apart from the connection notice (so a tap downloads), without sound
            NotificationChannel(CHANNEL_CLIPBOARD, "Arquivos copiados no computador", NotificationManager.IMPORTANCE_DEFAULT).apply {
                description = "Avisa quando você copia arquivos no computador, para baixá-los no celular"
                setSound(null, null)
                enableVibration(false)
            },
        )
        startForeground(STATUS_ID, statusNotification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        ContextCompat.registerReceiver(
            this, screenReceiver,
            IntentFilter().apply {
                addAction(Intent.ACTION_SCREEN_ON)
                addAction(Intent.ACTION_SCREEN_OFF)
                addAction(Intent.ACTION_USER_PRESENT)
            },
            ContextCompat.RECEIVER_NOT_EXPORTED,
        )
        screenOn = getSystemService(PowerManager::class.java).isInteractive
        Identity.ensure()
        Store.publishShareTargets(this)
        updateAutoCopy(false)
    }

    /** Runs the automatic copy when it is on and allowed. From the app (in front) it may ask the user. */
    private fun updateAutoCopy(fromApp: Boolean) {
        val wanted = Store.autoCopy(this) && AutoCopy.hasLogPermission(this) && AutoCopy.canDrawOverlay(this)
        if (!wanted) {
            autoCopy?.stop()
            autoCopy = null
            return
        }
        val current = autoCopy ?: AutoCopy(this) { text -> sendTextToAll(text) }.also { autoCopy = it }
        // a reader started in the background (after a restart) is not allowed to see the log: start
        // it again while the app is in front, so that Android asks the user
        if (!current.running || (fromApp && !AutoCopy.working)) {
            current.stop()
            current.start()
        }
        if (fromApp) {
            notifications.cancel(AUTOCOPY_ID)
        } else {
            // started in the background (the phone restarted): Android only asks while MKF is in front
            main.postDelayed({
                if (Store.autoCopy(this) && !AutoCopy.working) {
                    val open = PendingIntent.getActivity(
                        this, AUTOCOPY_ID, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE,
                    )
                    notifyTransfer(AUTOCOPY_ID, "Cópia automática do celular pausada", "Toque para ligar de novo", open)
                }
            }, 30_000)
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_SEND) {
            screenOn = true // the user is sharing, so the screen is on
            handleSend(intent)
        } else if (intent?.action == ACTION_WAKE) {
            Store.find(this, intent.getStringExtra(EXTRA_COMPUTER))?.let { computer ->
                if (Status.waking == null) {
                    Status.waking = computer.id
                    executor.execute { runWake(computer) }
                }
            }
        } else if (intent?.action == ACTION_POWER) {
            val computer = Store.find(this, intent.getStringExtra(EXTRA_COMPUTER))
            val action = intent.getStringExtra(EXTRA_POWER)
            if (computer != null && action != null) {
                links[computer.id]?.post(JSONObject().put("t", "powerdo").put("action", action))
                Status.log("${computer.name}: pedido para ${if (action == "hibernate") "hibernar" else "dormir"}")
            }
        } else if (intent?.action == ACTION_AUTOCOPY) {
            updateAutoCopy(true)
        } else if (intent?.action == ACTION_DOWNLOAD_CLIP) {
            screenOn = true
            notifications.cancel(CLIP_FILES_ID)
            val computer = Store.find(this, intent.getStringExtra(EXTRA_COMPUTER))
            val clip = intent.getStringExtra(EXTRA_CLIP)?.let { runCatching { JSONObject(it) }.getOrNull() }
            if (computer != null && clip != null) executor.execute { receivePush(computer, clip) }
        }
        connectAll()
        return START_STICKY
    }

    override fun onDestroy() {
        unregisterReceiver(screenReceiver)
        autoCopy?.stop()
        disconnectAll()
        executor.shutdownNow()
        super.onDestroy()
    }

    // ---------------------------------------------------------------- links

    private fun connectAll() {
        if (!screenOn) return
        val computers = Store.computers(this)
        for ((id, link) in links) if (computers.none { it.id == id }) {
            link.stop()
            links.remove(id)
        }
        for (computer in computers) links.computeIfAbsent(computer.id) { ComputerLink(computer).also { it.start() } }
        updateStatus()
    }

    private fun disconnectAll() {
        for (link in links.values) link.stop()
        links.clear()
        Status.connected.clear()
        updateStatus()
    }

    private inner class ComputerLink(@Volatile var computer: Computer) {
        @Volatile private var running = true
        @Volatile private var link: Link? = null
        private val pending = ConcurrentLinkedQueue<JSONObject>()

        fun start() = executor.execute { run() }

        fun stop() {
            running = false
            link?.close()
        }

        /** Sends now, or as soon as the computer is connected (never on the main thread). */
        fun post(message: JSONObject) {
            executor.execute {
                val current = link
                if (current == null || runCatching { current.send(message) }.isFailure) pending.add(message)
            }
        }

        private fun run() {
            var delay = 2000L
            while (running && screenOn) {
                try {
                    val current = connect()
                    link = current
                    current.send(
                        JSONObject().put("t", "hello").put("v", 1).put("kind", "phone")
                            .put("name", Store.deviceName(this@MkfService)),
                    )
                    val hello = current.receive(20000) ?: throw IOException("o computador fechou a conexão")
                    if (hello.optString("t") == "error") {
                        if (hello.optString("code") == "unpaired") {
                            notifyTransfer(computer.id.hashCode(), "Pareie de novo com ${computer.name}", hello.optString("err"))
                            running = false
                        }
                        throw IOException(hello.optString("err"))
                    }
                    val addrs = hello.optJSONArray("addrs")?.let { a -> (0 until a.length()).map { a.getString(it) } }
                    val mac = Computer.preferredMac(hello.optJSONArray("macs"))
                    val power = hello.optJSONArray("power")?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: emptyList()
                    Store.update(this@MkfService, computer.id) { saved ->
                        saved.copy(
                            name = hello.optString("name", saved.name),
                            os = hello.optString("os", saved.os),
                            host = computer.host,
                            addrs = addrs ?: saved.addrs,
                            mac = if (saved.macCustom || mac.isEmpty()) saved.mac else mac,
                            state = "on",
                            stateAt = System.currentTimeMillis(),
                            powerActions = power,
                        )
                    }?.let { computer = it }
                    Status.connected[computer.id] = true
                    updateStatus()
                    delay = 2000L
                    while (true) current.send(pending.poll() ?: break)

                    while (running) {
                        val message = try {
                            current.receive(30000)
                        } catch (_: SocketTimeoutException) {
                            current.send(JSONObject().put("t", "ping"))
                            continue
                        } ?: break
                        handle(message)
                    }
                } catch (e: WrongComputerException) {
                    Log.w("MKF", "${computer.name}: ${e.message}")
                    notifyTransfer(computer.id.hashCode(), "Não conectado a ${computer.name}", e.message ?: "")
                    running = false
                } catch (e: Exception) {
                    Log.i("MKF", "${computer.name} (${computer.host}:${computer.port}): $e")
                } finally {
                    link?.close()
                    if (link != null) {
                        // remember when it was last seen (unless it said it went to sleep or off)
                        Store.update(this@MkfService, computer.id) {
                            if (it.state == "on") it.copy(stateAt = System.currentTimeMillis()) else it
                        }?.let { computer = it }
                    }
                    link = null
                    Status.connected[computer.id] = false
                    updateStatus()
                }
                val until = System.currentTimeMillis() + delay
                while (running && screenOn && System.currentTimeMillis() < until) Thread.sleep(250)
                delay = (delay * 2).coerceAtMost(30_000L)
            }
        }

        /**
         * The saved addresses (home network, then Tailscale), or find the
         * computer again by its certificate when its address changed.
         */
        private fun connect(): Link {
            var failure: Exception? = null
            for (host in computer.hosts) {
                try {
                    val link = Link.open(host, computer.port, computer.id)
                    if (host != computer.host) computer = computer.copy(host = host)
                    return link
                } catch (e: WrongComputerException) {
                    throw e
                } catch (e: Exception) {
                    failure = e
                }
            }
            try {
                throw failure ?: IOException("sem endereço")
            } catch (e: Exception) {
                val found = Discovery.scan(this@MkfService).firstOrNull { it.id == computer.id } ?: throw e
                computer = computer.copy(host = found.host, port = found.port, name = found.name)
                Store.upsert(this@MkfService, computer)
                return Link.open(computer.host, computer.port, computer.id)
            }
        }

        private fun handle(message: JSONObject) {
            val snapshot = computer
            when (message.optString("t")) {
                "push" -> executor.execute { receivePush(snapshot, message) }
                "clip" -> if (Store.receiveClipboard(this@MkfService)) executor.execute { receiveClip(snapshot, message) }
                "power" -> {
                    val state = message.optString("state")
                    Store.update(this@MkfService, snapshot.id) { it.copy(state = state, stateAt = System.currentTimeMillis()) }
                        ?.let { computer = it }
                    Status.log("${snapshot.name}: ${Power.describeState(computer, false)}")
                }
                "pull" -> executor.execute { servePull(snapshot, message) }
                "powerdo" -> if (!message.optBoolean("ok")) {
                    notifyTransfer(snapshot.id.hashCode(), "${snapshot.name} não pode ${if (message.optString("action") == "hibernate") "hibernar" else "dormir"}", "O sistema dele não permite agora.")
                }
                "received" -> uploads.remove(message.optString("id"))?.let { upload ->
                    notifyTransfer(upload.id.hashCode(), "Enviado para ${snapshot.name}", describe(upload.names))
                    Status.log("Enviado para ${snapshot.name}: ${describe(upload.names)}")
                }
                "failed" -> uploads.remove(message.optString("id"))?.let { upload ->
                    notifyTransfer(upload.id.hashCode(), "Não foi possível enviar para ${snapshot.name}", message.optString("err"))
                }
            }
        }
    }

    // ------------------------------------------------------------ sending

    private fun handleSend(intent: Intent) {
        if (intent.getStringExtra(EXTRA_COMPUTER) == ALL_COMPUTERS) {
            intent.getStringExtra(EXTRA_TEXT)?.let { sendTextToAll(it) }
            return
        }
        val computer = Store.find(this, intent.getStringExtra(EXTRA_COMPUTER)) ?: return
        val uris = mutableListOf<Uri>()
        intent.clipData?.let { clip -> for (i in 0 until clip.itemCount) clip.getItemAt(i).uri?.let { uris += it } }
        val text = intent.getStringExtra(EXTRA_TEXT)
        connectAll()
        val link = links[computer.id] ?: return

        if (uris.isEmpty()) {
            if (!text.isNullOrEmpty()) {
                rememberText(text)
                link.post(JSONObject().put("t", "text").put("text", text))
                Status.log("Texto enviado para ${computer.name}")
            }
            return
        }
        executor.execute {
            val names = mutableListOf<String>()
            val sizes = mutableListOf<Long>()
            for (uri in uris) {
                var name = queryName(uri)
                var n = 2
                val base = name.substringBeforeLast('.')
                val ext = name.substringAfterLast('.', "").let { if (it.isEmpty()) "" else ".$it" }
                while (names.contains(name)) name = "$base (${n++})$ext"
                names += name
                sizes += querySize(uri)
            }
            val upload = Upload(UUID.randomUUID().toString(), computer.id, uris, names, sizes)
            uploads[upload.id] = upload
            notifyProgress(upload.id.hashCode(), "Enviando para ${computer.name}", describe(names), 0, 0)
            link.post(
                JSONObject().put("t", "send").put("id", upload.id).put("names", JSONArray(names))
                    .put("count", names.size).put("bytes", sizes.sum()),
            )
        }
    }

    /** Ligar: wakes the computer and shows the progress (with the plug app's button when needed). */
    private fun runWake(computer: Computer) {
        val id = ("wake" + computer.id).hashCode()
        Status.wakeNeedsPlug = false
        Status.wakeText = "Ligando ${computer.name}…"
        fun show(text: String) {
            Status.wakeText = text
            val plugApp = if (Status.wakeNeedsPlug) Store.plugApp(this) else null
            notifications.notify(
                id,
                NotificationCompat.Builder(this, CHANNEL_TRANSFERS)
                    .setSmallIcon(R.drawable.ic_notification)
                    .setContentTitle("Ligando ${computer.name}")
                    .setContentText(text)
                    .setOnlyAlertOnce(true)
                    .setOngoing(true)
                    .setProgress(0, 0, true)
                    .apply {
                        if (plugApp != null) {
                            addAction(
                                0, "Abrir ${plugApp.second}",
                                PendingIntent.getActivity(this@MkfService, id, plugApp.first, PendingIntent.FLAG_IMMUTABLE),
                            )
                        }
                    }
                    .build(),
            )
        }
        val ok = try {
            Power.wake(this, computer, needPlug = { Status.wakeNeedsPlug = true }, progress = ::show)
        } catch (e: Exception) {
            show("Erro: ${e.message}")
            false
        }
        Status.wakeNeedsPlug = false
        Status.waking = null
        notifyTransfer(id, if (ok) "${computer.name} ligado" else "Não foi possível ligar ${computer.name}", Status.wakeText)
        Status.log(Status.wakeText)
        if (ok) connectAll()
    }

    /** Puts a text copied on the phone on the clipboard of every computer. */
    private fun sendTextToAll(text: String) {
        if (text.isEmpty() || isRecentText(text)) return
        rememberText(text)
        connectAll()
        val computers = Store.computers(this)
        for (computer in computers) links[computer.id]?.post(JSONObject().put("t", "text").put("text", text))
        Status.log("Texto copiado em ${computers.joinToString { it.name }}")
    }

    /** The computer asks for the shared files: open a data connection and stream them. */
    private fun servePull(computer: Computer, pull: JSONObject) {
        val upload = uploads[pull.optString("id")] ?: return
        val total = upload.sizes.sum()
        try {
            Link.open(computer.host, computer.port, computer.id).use { data ->
                data.send(JSONObject().put("t", "pput").put("req", pull.optString("req")))
                val files = JSONArray()
                for (i in upload.uris.indices) {
                    files.put(JSONObject().put("p", upload.names[i]).put("s", upload.sizes[i]).put("d", false).put("m", 0))
                }
                data.send(JSONObject().put("ok", true).put("files", files))

                val buffer = ByteArray(CHUNK)
                val startIndex = pull.optInt("index", 0)
                var offset = pull.optLong("offset", 0)
                var done = upload.sizes.take(startIndex).sum() + offset
                var lastUpdate = 0L
                for (i in startIndex until upload.uris.size) {
                    contentResolver.openInputStream(upload.uris[i]).use { input ->
                        input ?: throw IOException("não foi possível ler ${upload.names[i]}")
                        var skip = offset
                        while (skip > 0) {
                            val skipped = input.skip(skip)
                            if (skipped <= 0) throw IOException("não foi possível retomar ${upload.names[i]}")
                            skip -= skipped
                        }
                        var remaining = upload.sizes[i] - offset
                        while (remaining > 0) {
                            val n = input.read(buffer, 0, minOf(buffer.size.toLong(), remaining).toInt())
                            if (n < 0) throw IOException("${upload.names[i]} mudou durante o envio")
                            data.write(buffer, n)
                            remaining -= n
                            done += n
                            val now = System.currentTimeMillis()
                            if (now - lastUpdate > 500) {
                                lastUpdate = now
                                notifyProgress(upload.id.hashCode(), "Enviando para ${computer.name}", describe(upload.names), done, total)
                            }
                        }
                    }
                    offset = 0
                }
                data.flush()
                // the computer closes the connection once it has everything
                runCatching { data.receive(60000) }
            }
        } catch (_: Exception) {
            // the computer asks again (resuming) or reports a failure
        }
    }

    private fun queryName(uri: Uri): String {
        runCatching {
            contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) cursor.getString(0)?.let { if (it.isNotBlank()) return it }
            }
        }
        return uri.lastPathSegment?.substringAfterLast('/') ?: "arquivo"
    }

    private fun querySize(uri: Uri): Long {
        runCatching {
            contentResolver.query(uri, arrayOf(OpenableColumns.SIZE), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst() && !cursor.isNull(0)) return cursor.getLong(0)
            }
        }
        // unknown size: count the bytes
        var size = 0L
        contentResolver.openInputStream(uri)?.use { input ->
            val buffer = ByteArray(CHUNK)
            while (true) {
                val n = input.read(buffer)
                if (n < 0) break
                size += n
            }
        }
        return size
    }

    // ---------------------------------------------------------- receiving

    /** A computer sends files ("Enviar para o celular"): save them in Download/. */
    private fun receivePush(computer: Computer, push: JSONObject) {
        val id = push.optString("id")
        val names = push.optJSONArray("names")?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: emptyList()
        val notificationId = id.hashCode()
        notifyProgress(notificationId, "Recebendo de ${computer.name}", describe(names), 0, 0)

        var index = 0
        var saved = 0
        var error = ""
        var attempts = 0
        while (attempts++ < 5) {
            try {
                Link.open(computer.host, computer.port, computer.id).use { data ->
                    data.send(JSONObject().put("t", "pget").put("id", id).put("index", index).put("offset", 0))
                    val header = data.receive(120000) ?: throw IOException("o computador fechou a conexão")
                    if (!header.optBoolean("ok")) {
                        error = header.optString("err", "o computador recusou o envio")
                        attempts = Int.MAX_VALUE
                        return@use
                    }
                    val files = header.getJSONArray("files")
                    val total = (0 until files.length()).sumOf { files.getJSONObject(it).optLong("s") }
                    var done = (0 until index).sumOf { files.getJSONObject(it).optLong("s") }
                    val buffer = ByteArray(CHUNK)
                    var lastUpdate = 0L
                    while (index < files.length()) {
                        val entry = files.getJSONObject(index)
                        if (entry.optBoolean("d")) {
                            index++
                            continue
                        }
                        val path = entry.getString("p").split('/').filter { it.isNotEmpty() }.map(::safeName)
                        val values = ContentValues().apply {
                            put(MediaStore.MediaColumns.DISPLAY_NAME, path.last())
                            put(MediaStore.MediaColumns.RELATIVE_PATH, (listOf("Download") + path.dropLast(1)).joinToString("/") + "/")
                            put(MediaStore.MediaColumns.IS_PENDING, 1)
                        }
                        val uri = contentResolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
                            ?: throw IOException("não foi possível criar ${path.last()} em Download")
                        try {
                            contentResolver.openOutputStream(uri).use { output ->
                                output ?: throw IOException("não foi possível gravar ${path.last()}")
                                var remaining = entry.optLong("s")
                                while (remaining > 0) {
                                    val n = data.read(buffer, minOf(buffer.size.toLong(), remaining).toInt(), 60000)
                                    if (n < 0) throw IOException("a conexão caiu")
                                    output.write(buffer, 0, n)
                                    remaining -= n
                                    done += n
                                    val now = System.currentTimeMillis()
                                    if (now - lastUpdate > 500) {
                                        lastUpdate = now
                                        notifyProgress(notificationId, "Recebendo de ${computer.name}", describe(names), done, total)
                                    }
                                }
                            }
                            contentResolver.update(uri, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
                        } catch (e: Exception) {
                            contentResolver.delete(uri, null, null)
                            throw e
                        }
                        index++
                        saved++
                    }
                    error = ""
                    attempts = Int.MAX_VALUE // done
                }
            } catch (e: Exception) {
                error = e.message ?: "a conexão caiu"
                Thread.sleep(2000L * attempts)
            }
            if (attempts == Int.MAX_VALUE) break
        }

        if (saved > 0 && error.isEmpty()) {
            links[computer.id]?.post(JSONObject().put("t", "received").put("id", id))
            val open = PendingIntent.getActivity(
                this, notificationId,
                Intent(DownloadManager.ACTION_VIEW_DOWNLOADS).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                PendingIntent.FLAG_IMMUTABLE,
            )
            notifyTransfer(notificationId, "Recebido de ${computer.name}", "${describe(names)} — em Download", open)
            Status.log("Recebido de ${computer.name}: ${describe(names)}")
        } else {
            notifyTransfer(notificationId, "Não foi possível receber de ${computer.name}", error)
        }
    }

    /** Something was copied on a computer: put it on the phone's clipboard (files: offer to download them). */
    private fun receiveClip(computer: Computer, clip: JSONObject) {
        val names = clip.optJSONArray("names")?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: emptyList()
        when (clip.optString("kind")) {
            "text" -> {
                val text = clip.optString("text")
                if (text.isEmpty() || isRecentText(text)) return
                rememberText(text)
                setClipboard(ClipData.newPlainText("MKF", text))
                Status.log("Copiado de ${computer.name}: texto")
            }
            "image" -> {
                val file = downloadClipImage(computer, clip.optString("id"), names.firstOrNull() ?: "imagem.png") ?: return
                val uri = FileProvider.getUriForFile(this, "$packageName.files", file)
                setClipboard(ClipData(ClipDescription("MKF", arrayOf("image/png")), ClipData.Item(uri)))
                Status.log("Copiado de ${computer.name}: imagem")
            }
            "files" -> {
                val download = PendingIntent.getForegroundService(
                    this, CLIP_FILES_ID,
                    Intent(this, MkfService::class.java).setAction(ACTION_DOWNLOAD_CLIP)
                        .putExtra(EXTRA_COMPUTER, computer.id).putExtra(EXTRA_CLIP, clip.toString()),
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
                )
                val count = clip.optInt("count", names.size)
                val text = if (count > names.size) "${names.firstOrNull() ?: ""} e mais ${count - 1}" else describe(names)
                notifications.notify(
                    CLIP_FILES_ID,
                    NotificationCompat.Builder(this, CHANNEL_CLIPBOARD)
                        .setSmallIcon(R.drawable.ic_notification)
                        .setContentTitle("Copiado em ${computer.name}")
                        .setContentText("$text — toque para baixar")
                        .setContentIntent(download)
                        .setAutoCancel(true)
                        .setTimeoutAfter(10 * 60 * 1000L)
                        .addAction(0, "Baixar no celular", download)
                        .build(),
                )
            }
        }
    }

    private fun setClipboard(clip: ClipData) {
        autoCopy?.ownChange()
        main.post {
            runCatching { getSystemService(ClipboardManager::class.java).setPrimaryClip(clip) }
                .onFailure { Log.w("MKF", "não foi possível pôr na área de transferência: $it") }
        }
    }

    /** The copied image, in the app's cache (only the latest one is kept). */
    private fun downloadClipImage(computer: Computer, id: String, name: String): File? {
        val folder = File(cacheDir, "clip")
        folder.deleteRecursively()
        folder.mkdirs()
        val file = File(folder, safeName(name))
        for (attempt in 1..3) {
            try {
                Link.open(computer.host, computer.port, computer.id).use { data ->
                    data.send(JSONObject().put("t", "pget").put("id", id).put("index", 0).put("offset", 0))
                    val header = data.receive(60000) ?: throw IOException("o computador fechou a conexão")
                    if (!header.optBoolean("ok")) return null
                    var remaining = header.getJSONArray("files").getJSONObject(0).optLong("s")
                    file.outputStream().use { output ->
                        val buffer = ByteArray(CHUNK)
                        while (remaining > 0) {
                            val n = data.read(buffer, minOf(buffer.size.toLong(), remaining).toInt(), 60000)
                            if (n < 0) throw IOException("a conexão caiu")
                            output.write(buffer, 0, n)
                            remaining -= n
                        }
                    }
                }
                return file
            } catch (e: Exception) {
                Log.i("MKF", "imagem copiada em ${computer.name}: $e")
                Thread.sleep(1000L * attempt)
            }
        }
        return null
    }

    private fun safeName(name: String): String =
        name.replace(Regex("[\\\\/:*?\"<>|\\u0000-\\u001f]"), "_").trim().ifEmpty { "_" }.let { if (it == "." || it == "..") "_" else it }

    // ------------------------------------------------------ notifications

    private fun describe(names: List<String>) = when (names.size) {
        0 -> ""
        1 -> names[0]
        else -> "${names[0]} e mais ${names.size - 1}"
    }

    private fun updateStatus() {
        notifications.notify(STATUS_ID, statusNotification())
    }

    private fun statusNotification(): Notification {
        val computers = Store.computers(this)
        val connected = computers.filter { Status.connected[it.id] == true }.map { it.name }
        val text = when {
            computers.isEmpty() -> "Abra o MKF para parear com um computador"
            !screenOn -> "Em espera (tela desligada)"
            connected.isEmpty() -> "Procurando ${computers.joinToString { it.name }}…"
            else -> "Conectado a ${connected.joinToString()}"
        }
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE,
        )
        val sendClipboard = PendingIntent.getActivity(
            this, 1,
            Intent(this, ClipboardSendActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
            PendingIntent.FLAG_IMMUTABLE,
        )
        return NotificationCompat.Builder(this, CHANNEL_STATUS)
            .setSmallIcon(R.drawable.ic_notification)
            .setContentTitle("MKF")
            .setContentText(text)
            .setContentIntent(open)
            .setOngoing(true)
            .setSilent(true)
            .setPriority(NotificationCompat.PRIORITY_MIN)
            .apply { if (computers.isNotEmpty()) addAction(0, "Enviar área de transferência", sendClipboard) }
            .build()
    }

    private fun notifyProgress(id: Int, title: String, text: String, done: Long, total: Long) {
        val percent = if (total > 0) (done * 100 / total).toInt() else 0
        notifications.notify(
            id,
            NotificationCompat.Builder(this, CHANNEL_TRANSFERS)
                .setSmallIcon(R.drawable.ic_notification)
                .setContentTitle(title)
                .setContentText(text)
                .setOnlyAlertOnce(true)
                .setOngoing(true)
                .setProgress(100, percent, total <= 0)
                .build(),
        )
    }

    private fun notifyTransfer(id: Int, title: String, text: String, action: PendingIntent? = null) {
        notifications.notify(
            id,
            NotificationCompat.Builder(this, CHANNEL_TRANSFERS)
                .setSmallIcon(R.drawable.ic_notification)
                .setContentTitle(title)
                .setContentText(text)
                .setStyle(NotificationCompat.BigTextStyle().bigText(text))
                .setAutoCancel(true)
                .apply { if (action != null) setContentIntent(action) }
                .build(),
        )
    }
}
