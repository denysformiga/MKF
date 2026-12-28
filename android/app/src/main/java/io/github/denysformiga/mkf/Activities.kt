package io.github.denysformiga.mkf

import android.Manifest
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.clickable
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.dp
import androidx.core.content.IntentCompat
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.IOException

@Composable
private fun MkfTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = if (isSystemInDarkTheme()) darkColorScheme() else lightColorScheme()) {
        Surface(color = MaterialTheme.colorScheme.background, content = content)
    }
}

@Composable
private fun ComputerIcon(os: String) {
    Icon(
        painterResource(if (os == "macos") R.drawable.ic_laptop else R.drawable.ic_desktop),
        contentDescription = null, modifier = Modifier.size(32.dp), tint = MaterialTheme.colorScheme.primary,
    )
}

/** Pairs with a computer: both show the same code, the user confirms on the computer. */
object Pairing {
    sealed class Event {
        data class Code(val code: String) : Event()
        data object Paired : Event()
        data class Failed(val reason: String) : Event()
    }

    /** Blocking: call on a background thread. */
    fun pair(context: Context, host: String, port: Int, expectedId: String?, onEvent: (Event) -> Unit) {
        try {
            Link.open(host, port, expectedId).use { link ->
                val computer = link.peerFingerprint
                val code = pairingCode(computer, Identity.fingerprint())
                link.send(
                    JSONObject().put("t", "hello").put("v", 1).put("kind", "phone")
                        .put("name", Store.deviceName(context)).put("pair", true),
                )
                while (true) {
                    val message = link.receive(100_000) ?: throw IOException("o computador fechou a conexão")
                    when (message.optString("t")) {
                        "pairing" -> {
                            if (message.optString("code") != code) {
                                onEvent(Event.Failed("os códigos não conferem: a conexão pode estar sendo interceptada"))
                                return
                            }
                            onEvent(Event.Code(code))
                        }
                        "hello" -> {
                            Store.upsert(
                                context,
                                Computer(computer.hex(), message.optString("name", host), message.optString("os"), host, port),
                            )
                            onEvent(Event.Paired)
                            return
                        }
                        "error" -> {
                            onEvent(Event.Failed(message.optString("err", "recusado")))
                            return
                        }
                    }
                }
            }
        } catch (e: Exception) {
            onEvent(Event.Failed(e.message ?: "não foi possível conectar"))
        }
    }
}

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
        MkfService.start(this)
        setContent { MkfTheme { MainScreen() } }
    }

    override fun onResume() {
        super.onResume()
        // in front: the automatic copy may start reading the log (Android asks the user)
        MkfService.start(this, Intent(MkfService.ACTION_AUTOCOPY))
    }
}

@Composable
private fun MainScreen() {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var computers by remember { mutableStateOf(Store.computers(context)) }
    var found by remember { mutableStateOf<List<Found>>(emptyList()) }
    var searching by remember { mutableStateOf(false) }
    var dialog by remember { mutableStateOf<String?>(null) }
    var address by remember { mutableStateOf("") }
    var name by remember { mutableStateOf(Store.deviceName(context)) }
    var boot by remember { mutableStateOf(Store.startOnBoot(context)) }
    var receiveClipboard by remember { mutableStateOf(Store.receiveClipboard(context)) }
    var autoCopy by remember { mutableStateOf(Store.autoCopy(context)) }
    var tick by remember { mutableStateOf(0) }
    var details by remember { mutableStateOf<Computer?>(null) }
    var powerAsk by remember { mutableStateOf<Pair<Computer, String>?>(null) }
    var relay by remember { mutableStateOf(Store.relay(context)) }
    var plug by remember { mutableStateOf(Store.plug(context)) }
    var relayResult by remember { mutableStateOf("") }
    var plugResult by remember { mutableStateOf("") }

    fun reload() {
        computers = Store.computers(context)
        MkfService.refresh(context)
    }

    var showWake by remember { mutableStateOf(false) }

    fun wake(computer: Computer) {
        // the service does it, so it goes on while you switch the plug on in another app
        showWake = true
        MkfService.start(context, Intent(MkfService.ACTION_WAKE).putExtra(MkfService.EXTRA_COMPUTER, computer.id))
    }

    fun search() = scope.launch {
        searching = true
        found = withContext(Dispatchers.IO) { Discovery.scan(context, 2000) }
        searching = false
    }

    fun pair(host: String, port: Int, id: String?) {
        dialog = "Conectando a $host…"
        scope.launch(Dispatchers.IO) {
            Pairing.pair(context, host, port, id) { event ->
                scope.launch {
                    dialog = when (event) {
                        is Pairing.Event.Code -> "No computador, confira o código e clique em Parear:\n\n${event.code}"
                        is Pairing.Event.Paired -> {
                            reload()
                            null
                        }
                        is Pairing.Event.Failed -> "Não foi possível parear: ${event.reason}"
                    }
                }
            }
        }
    }

    LaunchedEffect(Unit) { search() }
    // the service updates the computers (addresses, MAC, power state): show it
    LaunchedEffect(Unit) {
        while (true) {
            delay(2000)
            val latest = Store.computers(context)
            if (latest != computers) computers = latest
            tick++ // permissions and the automatic copy state
        }
    }

    Column(
        Modifier.fillMaxSize().safeDrawingPadding().verticalScroll(rememberScrollState()).padding(20.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text("MKF", style = MaterialTheme.typography.headlineMedium)
        Text("Mouse, Keyboard & Files", style = MaterialTheme.typography.bodyMedium)

        Spacer(Modifier.height(8.dp))
        Text("Computadores pareados", style = MaterialTheme.typography.titleMedium)
        if (computers.isEmpty()) {
            Text("Nenhum ainda. Com o MKF aberto no computador e o celular no mesmo Wi-Fi, toque em Parear abaixo.")
        }
        for (computer in computers) {
            val connected = Status.connected[computer.id] == true
            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(12.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        ComputerIcon(computer.os)
                        Column(Modifier.weight(1f).padding(horizontal = 12.dp)) {
                            Text(computer.name, style = MaterialTheme.typography.titleSmall)
                            Text(Power.describeState(computer, connected))
                        }
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                        if (!connected) {
                            Button(onClick = { wake(computer) }) { Text("Ligar") }
                        }
                        TextButton(onClick = { details = computer }) { Text("Detalhes") }
                        TextButton(onClick = {
                            Store.remove(context, computer.id)
                            reload()
                        }) { Text("Esquecer") }
                    }
                    if (connected && computer.powerActions.isNotEmpty()) {
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            if ("sleep" in computer.powerActions) {
                                OutlinedButton(onClick = { powerAsk = computer to "sleep" }) { Text("Dormir") }
                            }
                            if ("hibernate" in computer.powerActions) {
                                OutlinedButton(onClick = { powerAsk = computer to "hibernate" }) { Text("Hibernar") }
                            }
                        }
                    }
                }
            }
        }

        Spacer(Modifier.height(8.dp))
        Text("Computadores no Wi-Fi", style = MaterialTheme.typography.titleMedium)
        Button(onClick = { search() }, enabled = !searching) { Text(if (searching) "Procurando…" else "Procurar") }
        val newOnes = found.filter { f -> computers.none { it.id == f.id } }
        for (computer in newOnes) {
            Card(Modifier.fillMaxWidth()) {
                Row(Modifier.padding(12.dp), verticalAlignment = Alignment.CenterVertically) {
                    ComputerIcon(computer.os)
                    Column(Modifier.weight(1f).padding(horizontal = 12.dp)) {
                        Text(computer.name, style = MaterialTheme.typography.titleSmall)
                        Text(computer.host)
                    }
                    Button(onClick = { pair(computer.host, computer.port, computer.id) }) { Text("Parear") }
                }
            }
        }
        if (!searching && newOnes.isEmpty()) {
            Text("Nenhum computador novo encontrado. Confira se o MKF está aberto nele e se os dois estão no mesmo Wi-Fi.")
        }

        Spacer(Modifier.height(8.dp))
        Text("Adicionar pelo endereço", style = MaterialTheme.typography.titleMedium)
        OutlinedTextField(
            value = address, onValueChange = { address = it.trim() }, singleLine = true,
            label = { Text("IP do computador, ex.: 192.168.0.10") }, modifier = Modifier.fillMaxWidth(),
        )
        Button(enabled = address.isNotEmpty(), onClick = {
            val host = address.substringBefore(':')
            val port = address.substringAfter(':', "").toIntOrNull() ?: Discovery.DEFAULT_PORT
            pair(host, port, null)
        }) { Text("Parear") }

        Spacer(Modifier.height(8.dp))
        Text("Ligar o PC fora de casa", style = MaterialTheme.typography.titleMedium)
        Text(
            "Em casa, o botão Ligar acorda o computador direto pelo Wi-Fi. Fora de casa ele usa a ponte: " +
                "um computador da sua casa com o Tailscale e a ponte do MKF instalada (veja o README).",
            style = MaterialTheme.typography.bodySmall,
        )
        OutlinedTextField(
            value = relay.host, singleLine = true, modifier = Modifier.fillMaxWidth(),
            onValueChange = { relay = relay.copy(host = it); Store.setRelay(context, relay) },
            label = { Text("Endereço da ponte no Tailscale (IP ou nome)") },
        )
        OutlinedTextField(
            value = relay.token, singleLine = true, modifier = Modifier.fillMaxWidth(),
            onValueChange = { relay = relay.copy(token = it); Store.setRelay(context, relay) },
            label = { Text("Código da ponte") },
        )
        Row(verticalAlignment = Alignment.CenterVertically) {
            Button(enabled = relay.configured, onClick = {
                relayResult = "Testando…"
                scope.launch(Dispatchers.IO) {
                    val result = try {
                        Power.relayHello(relay)?.let { "Ponte OK ($it)" }
                            ?: "A ponte não respondeu. O Tailscale está ligado no celular?"
                    } catch (e: Power.RelayRefusedException) {
                        "A ponte recusou: ${e.message}"
                    }
                    scope.launch { relayResult = result }
                }
            }) { Text("Testar ponte") }
            Text(relayResult, Modifier.padding(start = 12.dp))
        }

        Spacer(Modifier.height(4.dp))
        Text("Tomada do servidor (Tuya / Smart Life), opcional", style = MaterialTheme.typography.titleSmall)
        Text(
            "Se a ponte estiver desligada, o MKF liga a tomada dela, espera o servidor iniciar e então acorda o PC. " +
                "Os dados vêm de um projeto na plataforma Tuya ligado ao app Smart Life (veja o README).",
            style = MaterialTheme.typography.bodySmall,
        )
        OutlinedTextField(
            value = plug.endpoint, singleLine = true, modifier = Modifier.fillMaxWidth(),
            onValueChange = { plug = plug.copy(endpoint = it); Store.setPlug(context, plug) },
            label = { Text("Servidor da Tuya (ex.: https://openapi.tuyaus.com)") },
        )
        OutlinedTextField(
            value = plug.accessId, singleLine = true, modifier = Modifier.fillMaxWidth(),
            onValueChange = { plug = plug.copy(accessId = it); Store.setPlug(context, plug) },
            label = { Text("Access ID") },
        )
        OutlinedTextField(
            value = plug.secret, singleLine = true, modifier = Modifier.fillMaxWidth(),
            onValueChange = { plug = plug.copy(secret = it); Store.setPlug(context, plug) },
            label = { Text("Access Secret") },
        )
        OutlinedTextField(
            value = plug.deviceId, singleLine = true, modifier = Modifier.fillMaxWidth(),
            onValueChange = { plug = plug.copy(deviceId = it); Store.setPlug(context, plug) },
            label = { Text("Device ID da tomada") },
        )
        Row(verticalAlignment = Alignment.CenterVertically) {
            Button(enabled = plug.configured, onClick = {
                plugResult = "Testando…"
                scope.launch(Dispatchers.IO) {
                    val result = runCatching { Power.Tuya.status(plug) }
                    scope.launch {
                        plugResult = result.fold({ "Tomada OK ($it)" }, { it.message ?: "erro" })
                    }
                }
            }) { Text("Testar tomada") }
            Text(plugResult, Modifier.padding(start = 12.dp))
        }

        Spacer(Modifier.height(8.dp))
        Text("Este celular", style = MaterialTheme.typography.titleMedium)
        OutlinedTextField(
            value = name, singleLine = true, modifier = Modifier.fillMaxWidth(),
            onValueChange = {
                name = it
                Store.setDeviceName(context, it)
            },
            label = { Text("Nome mostrado no computador") },
        )
        Row(verticalAlignment = Alignment.CenterVertically) {
            Switch(checked = boot, onCheckedChange = {
                boot = it
                Store.setStartOnBoot(context, it)
            })
            Text("Iniciar quando o celular ligar", Modifier.padding(start = 12.dp))
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Switch(checked = receiveClipboard, onCheckedChange = {
                receiveClipboard = it
                Store.setReceiveClipboard(context, it)
            })
            Text("Colar aqui o que eu copiar no computador", Modifier.padding(start = 12.dp))
        }

        Spacer(Modifier.height(8.dp))
        Text("Copiar do celular sem tocar (avançado)", style = MaterialTheme.typography.titleSmall)
        @Suppress("UNUSED_EXPRESSION") tick
        val overlay = AutoCopy.canDrawOverlay(context)
        val logs = AutoCopy.hasLogPermission(context)
        Text(
            "O Android não deixa apps verem o que você copia. Com duas permissões, o MKF manda ao computador " +
                "todo texto que você copiar aqui, sem tocar em nada:",
            style = MaterialTheme.typography.bodySmall,
        )
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(if (overlay) "✓ Sobrepor a outros apps" else "1. Sobrepor a outros apps", Modifier.weight(1f))
            if (!overlay) TextButton(onClick = {
                context.startActivity(
                    Intent(android.provider.Settings.ACTION_MANAGE_OVERLAY_PERMISSION, Uri.parse("package:${context.packageName}")),
                )
            }) { Text("Permitir") }
        }
        Text(if (logs) "✓ Ler o log do sistema" else "2. Ler o log do sistema: com o celular ligado no computador por cabo " +
            "(Depuração USB ligada), rode no computador uma vez:\nadb shell pm grant ${context.packageName} android.permission.READ_LOGS")
        Row(verticalAlignment = Alignment.CenterVertically) {
            Switch(checked = autoCopy, enabled = overlay && logs, onCheckedChange = {
                autoCopy = it
                Store.setAutoCopy(context, it)
                MkfService.start(context, Intent(MkfService.ACTION_AUTOCOPY))
            })
            Text("Mandar ao computador o que eu copiar aqui", Modifier.padding(start = 12.dp))
        }
        if (autoCopy && overlay && logs) {
            Text(
                if (AutoCopy.working) "Funcionando." else
                    "Aguardando: se o Android perguntar se o MKF pode acessar os registros do dispositivo, toque em Permitir. " +
                        "Depois de reiniciar o celular, abra o MKF uma vez.",
                style = MaterialTheme.typography.bodySmall,
            )
        }

        Spacer(Modifier.height(8.dp))
        Text("Como usar", style = MaterialTheme.typography.titleMedium)
        Text(
            "• No computador: clique com o botão direito num arquivo → Enviar para → Celular (MKF). " +
                "No Mac: Serviços → Enviar para o celular (MKF). Ele chega na pasta Download do celular.\n" +
                "• No celular: Compartilhar → escolha o computador. O arquivo vai para a pasta Downloads dele; " +
                "um texto vai para a área de transferência.\n" +
                "• O que você copia no computador (texto ou imagem) já fica pronto para colar no celular. " +
                "Arquivos copiados aparecem numa notificação, para baixar se quiser.\n" +
                "• Para mandar ao computador o que você copiou no celular: puxe as configurações rápidas e toque em " +
                "\"Copiar no PC\" (adicione o botão na primeira vez, pelo lápis), ou use \"Enviar área de transferência\" " +
                "na notificação do MKF. Com um texto selecionado, toque em \"Copiar no computador\" no menu.\n" +
                "• O MKF só fica conectado com a tela ligada, para gastar pouca bateria.",
        )
        if (Status.messages.isNotEmpty()) {
            Spacer(Modifier.height(8.dp))
            Text("Atividade", style = MaterialTheme.typography.titleMedium)
            for (message in Status.messages) Text(message, style = MaterialTheme.typography.bodySmall)
        }
    }

    details?.let { computer ->
        var mac by remember(computer.id) { mutableStateOf(computer.mac) }
        AlertDialog(
            onDismissRequest = { details = null },
            title = { Text(computer.name) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedTextField(
                        value = mac, singleLine = true, onValueChange = { mac = it },
                        label = { Text("Endereço MAC (para ligar)") },
                    )
                    Text("Endereços: ${computer.hosts.joinToString()}", style = MaterialTheme.typography.bodySmall)
                    Text(
                        "O MAC vem do próprio computador (placa de rede com cabo). Mude só se usar outra placa.",
                        style = MaterialTheme.typography.bodySmall,
                    )
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    Store.update(context, computer.id) {
                        it.copy(mac = mac.trim().uppercase(), macCustom = mac.trim().uppercase() != computer.mac)
                    }
                    computers = Store.computers(context)
                    details = null
                }) { Text("Salvar") }
            },
            dismissButton = { TextButton(onClick = { details = null }) { Text("Cancelar") } },
        )
    }

    powerAsk?.let { (computer, action) ->
        val hibernate = action == "hibernate"
        AlertDialog(
            onDismissRequest = { powerAsk = null },
            title = { Text(if (hibernate) "Hibernar ${computer.name}?" else "Colocar ${computer.name} para dormir?") },
            text = {
                Text(
                    (if (hibernate) "O que estiver aberto é salvo no disco e o computador desliga. " else "") +
                        "Para ligar de novo, use o botão Ligar aqui no MKF.",
                )
            },
            confirmButton = {
                TextButton(onClick = {
                    MkfService.start(
                        context,
                        Intent(MkfService.ACTION_POWER).putExtra(MkfService.EXTRA_COMPUTER, computer.id)
                            .putExtra(MkfService.EXTRA_POWER, action),
                    )
                    powerAsk = null
                }) { Text(if (hibernate) "Hibernar" else "Dormir") }
            },
            dismissButton = { TextButton(onClick = { powerAsk = null }) { Text("Cancelar") } },
        )
    }

    if (showWake && Status.wakeText.isNotEmpty()) {
        val plugApp = if (Status.wakeNeedsPlug) Store.plugApp(context) else null
        AlertDialog(
            onDismissRequest = { showWake = false },
            title = { Text("Ligar") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(Status.wakeText)
                    if (Status.wakeNeedsPlug) {
                        Text(
                            "A ponte (o servidor da sua casa) não responde. Confira se o Tailscale está ligado no celular. " +
                                "Se o servidor estiver desligado, ligue a tomada dele" +
                                (plugApp?.let { " no ${it.second}" } ?: "") +
                                ": o MKF espera o servidor iniciar e acorda o computador sozinho, mesmo com o app fechado.",
                            style = MaterialTheme.typography.bodySmall,
                        )
                    }
                }
            },
            confirmButton = {
                if (plugApp != null) {
                    TextButton(onClick = { context.startActivity(plugApp.first) }) { Text("Abrir ${plugApp.second}") }
                } else {
                    TextButton(onClick = { showWake = false }) { Text("OK") }
                }
            },
            dismissButton = if (plugApp != null) {
                { TextButton(onClick = { showWake = false }) { Text("Fechar") } }
            } else null,
        )
    }

    dialog?.let { text ->
        AlertDialog(
            onDismissRequest = { dialog = null },
            confirmButton = { TextButton(onClick = { dialog = null }) { Text("OK") } },
            title = { Text("MKF") },
            text = { Text(text) },
        )
    }
}

/** Target of Android's share sheet: the computers are direct share targets. */
class ShareActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val computers = Store.computers(this)
        if (computers.isEmpty()) {
            Toast.makeText(this, "Pareie um computador no app MKF primeiro", Toast.LENGTH_LONG).show()
            startActivity(Intent(this, MainActivity::class.java))
            finish()
            return
        }
        val chosen = Store.computerIdFromShortcut(intent.getStringExtra(Intent.EXTRA_SHORTCUT_ID))
        val target = computers.firstOrNull { it.id == chosen } ?: computers.singleOrNull()
        if (target != null) {
            send(target)
            return
        }
        setContent {
            MkfTheme {
                AlertDialog(
                    onDismissRequest = { finish() },
                    title = { Text("Enviar para") },
                    text = {
                        Column {
                            for (computer in computers) {
                                Row(
                                    Modifier.fillMaxWidth().clickable { send(computer) }.padding(vertical = 12.dp),
                                    verticalAlignment = Alignment.CenterVertically,
                                ) {
                                    ComputerIcon(computer.os)
                                    Text(computer.name, Modifier.padding(start = 12.dp))
                                }
                            }
                        }
                    },
                    confirmButton = {},
                    dismissButton = { TextButton(onClick = { finish() }) { Text("Cancelar") } },
                )
            }
        }
    }

    private fun send(computer: Computer) {
        val service = Intent(MkfService.ACTION_SEND).putExtra(MkfService.EXTRA_COMPUTER, computer.id)
        val uris = mutableListOf<Uri>()
        when (intent.action) {
            Intent.ACTION_SEND -> IntentCompat.getParcelableExtra(intent, Intent.EXTRA_STREAM, Uri::class.java)?.let { uris += it }
            Intent.ACTION_SEND_MULTIPLE ->
                IntentCompat.getParcelableArrayListExtra(intent, Intent.EXTRA_STREAM, Uri::class.java)?.let { uris += it }
        }
        if (uris.isEmpty()) intent.clipData?.let { clip -> for (i in 0 until clip.itemCount) clip.getItemAt(i).uri?.let { uris += it } }

        if (uris.isNotEmpty()) {
            val clip = ClipData.newRawUri("mkf", uris[0])
            for (uri in uris.drop(1)) clip.addItem(ClipData.Item(uri))
            service.clipData = clip
            service.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        } else {
            val text = intent.getCharSequenceExtra(Intent.EXTRA_TEXT)?.toString()
            if (text.isNullOrEmpty()) {
                finish()
                return
            }
            service.putExtra(MkfService.EXTRA_TEXT, text)
        }
        MkfService.start(this, service)
        Toast.makeText(this, "Enviando para ${computer.name}", Toast.LENGTH_SHORT).show()
        finish()
    }
}

/** Sends what was copied on the phone: Android only lets an app in front read the clipboard. */
class ClipboardSendActivity : ComponentActivity() {
    private var handled = false

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus || handled) return
        handled = true
        val clip = getSystemService(ClipboardManager::class.java).primaryClip
        if (clip == null || clip.itemCount == 0) {
            Toast.makeText(this, "A área de transferência está vazia", Toast.LENGTH_SHORT).show()
            finish()
            return
        }
        val item = clip.getItemAt(0)
        val uri = item.uri
        if (uri != null) {
            // an image or a file: choose the computer, it goes to its Downloads
            val share = Intent(this, ShareActivity::class.java).setAction(Intent.ACTION_SEND)
            share.putExtra(Intent.EXTRA_STREAM, uri)
            share.clipData = ClipData.newRawUri("mkf", uri)
            share.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            share.type = contentResolver.getType(uri) ?: "*/*"
            startActivity(share)
        } else {
            sendTextToComputers(this, item.coerceToText(this).toString())
        }
        finish()
    }
}

/** Puts a text on the clipboard of every connected computer. */
fun sendTextToComputers(context: Context, text: String) {
    if (text.isEmpty()) {
        Toast.makeText(context, "A área de transferência está vazia", Toast.LENGTH_SHORT).show()
        return
    }
    if (Store.computers(context).isEmpty()) {
        Toast.makeText(context, "Pareie um computador no app MKF primeiro", Toast.LENGTH_LONG).show()
        return
    }
    MkfService.start(
        context,
        Intent(MkfService.ACTION_SEND).putExtra(MkfService.EXTRA_COMPUTER, MkfService.ALL_COMPUTERS)
            .putExtra(MkfService.EXTRA_TEXT, text),
    )
    Toast.makeText(context, "Copiado no computador", Toast.LENGTH_SHORT).show()
}

/** "Copiar no computador" in the menu that appears over selected text. */
class ProcessTextActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        sendTextToComputers(this, intent.getCharSequenceExtra(Intent.EXTRA_PROCESS_TEXT)?.toString() ?: "")
        finish()
    }
}

/** Quick settings tile: sends what was copied on the phone (one tap). */
class ClipboardTileService : TileService() {
    override fun onStartListening() {
        super.onStartListening()
        qsTile?.apply {
            state = if (Status.connected.values.any { it }) Tile.STATE_ACTIVE else Tile.STATE_INACTIVE
            updateTile()
        }
    }

    override fun onClick() {
        super.onClick()
        // only the app in front may read the clipboard: a see-through activity reads it
        val intent = Intent(this, ClipboardSendActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        if (Build.VERSION.SDK_INT >= 34) {
            startActivityAndCollapse(PendingIntent.getActivity(this, 0, intent, PendingIntent.FLAG_IMMUTABLE))
        } else {
            @Suppress("DEPRECATION")
            startActivityAndCollapse(intent)
        }
    }
}

class BootReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (Store.startOnBoot(context) && Store.computers(context).isNotEmpty()) {
            runCatching { MkfService.start(context) }
        }
    }
}
