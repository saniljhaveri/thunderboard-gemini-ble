package com.thunderboard.gemini

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Build
import android.os.ParcelUuid
import android.util.Base64
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID
import java.util.concurrent.TimeUnit

/**
 * Standalone native Android BLE-to-Gemini Live Voice bridge for Silicon Labs BRD4166A.
 * Drop into any Android app with OkHttp + BLUETOOTH_SCAN / BLUETOOTH_CONNECT permissions.
 */
@SuppressLint("MissingPermission")
class ThunderboardGeminiBridge(
    private val context: Context,
    private val geminiCredential: String,
    private val model: String = "gemini-live-1",
    private val useEphemeralToken: Boolean = false,
    private val onStatus: (String) -> Unit = {}
) {
    private val bluetoothManager =
        context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
    private var gatt: BluetoothGatt? = null
    private var ledChar: BluetoothGattCharacteristic? = null
    private val cccdQueue = ArrayDeque<BluetoothGattCharacteristic>()

    private val httpClient = OkHttpClient.Builder()
        .readTimeout(0, TimeUnit.MILLISECONDS)
        .pingInterval(20, TimeUnit.SECONDS)
        .build()

    @Volatile private var ws: WebSocket? = null
    @Volatile private var setupComplete = false
    @Volatile private var muted = false
    @Volatile private var listening = false
    @Volatile private var lastLedPayload: ByteArray? = null
    private var audioTrack: AudioTrack? = null

    private val scanCallback = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            bluetoothManager?.adapter?.bluetoothLeScanner?.stopScan(this)
            onStatus("Connecting to ${result.device.name ?: "Thunderboard-Gemini"}...")
            gatt = result.device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
        }
    }

    fun start() {
        val scanner = bluetoothManager?.adapter?.bluetoothLeScanner ?: run {
            onStatus("Bluetooth unavailable")
            return
        }
        onStatus("Scanning for BRD4166A...")
        val filter = ScanFilter.Builder()
            .setServiceUuid(ParcelUuid(ThunderboardProtocol.SERVICE_UUID))
            .build()
        val settings = ScanSettings.Builder()
            .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
            .build()
        scanner.startScan(listOf(filter), settings, scanCallback)
    }

    fun stop() {
        bluetoothManager?.adapter?.bluetoothLeScanner?.stopScan(scanCallback)
        ws?.close(1000, "bridge stop")
        ws = null
        setupComplete = false
        audioTrack?.run { stop(); release() }
        audioTrack = null
        gatt?.close()
        gatt = null
        ledChar = null
        lastLedPayload = null
        onStatus("Disconnected")
    }

    private fun connectGeminiLive() {
        if (ws != null) return
        ensureAudioTrack()
        val base = "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService"
        val url = if (useEphemeralToken) {
            "$base.BidiGenerateContentConstrained?access_token=$geminiCredential"
        } else {
            "$base.BidiGenerateContent?key=$geminiCredential"
        }
        ws = httpClient.newWebSocket(Request.Builder().url(url).build(), object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) {
                val setup = JSONObject().put(
                    "setup",
                    JSONObject()
                        .put("model", "models/$model")
                        .put("generationConfig", JSONObject().put("responseModalities", JSONArray().put("AUDIO")))
                )
                webSocket.send(setup.toString())
            }

            override fun onMessage(webSocket: WebSocket, text: String) {
                val root = runCatching { JSONObject(text) }.getOrNull() ?: return
                if (root.has("setupComplete")) {
                    setupComplete = true
                    onStatus("Connected to BRD4166A + Gemini Live")
                    writeLed(ThunderboardProtocol.LedMode.IDLE)
                    return
                }
                val sc = root.optJSONObject("serverContent") ?: return
                if (sc.optBoolean("interrupted", false)) {
                    interruptPlayback()
                    return
                }
                val parts = sc.optJSONObject("modelTurn")?.optJSONArray("parts")
                if (parts != null) {
                    for (i in 0 until parts.length()) {
                        val inline = parts.optJSONObject(i)?.optJSONObject("inlineData") ?: continue
                        if (inline.optString("mimeType").startsWith("audio/pcm")) {
                            writeLed(ThunderboardProtocol.LedMode.SPEAKING)
                            val pcm = Base64.decode(inline.optString("data"), Base64.DEFAULT)
                            ensureAudioTrack().write(pcm, 0, pcm.size)
                        }
                    }
                }
                if (sc.optBoolean("turnComplete", false)) {
                    writeLed(if (muted) ThunderboardProtocol.LedMode.MUTED else ThunderboardProtocol.LedMode.IDLE)
                }
            }

            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
                setupComplete = false
                ws = null
                writeLed(ThunderboardProtocol.LedMode.ERROR)
                onStatus("Gemini error: ${t.message}")
            }
        })
    }

    private fun sendPcm16k(pcm: ByteArray) {
        if (!setupComplete || pcm.isEmpty()) return
        val msg = JSONObject().put(
            "realtimeInput",
            JSONObject().put(
                "audio",
                JSONObject()
                    .put("mimeType", "audio/pcm;rate=16000")
                    .put("data", Base64.encodeToString(pcm, Base64.NO_WRAP))
            )
        )
        ws?.send(msg.toString())
    }

    private fun sendAudioStreamEnd() {
        if (!setupComplete) return
        ws?.send(JSONObject().put("realtimeInput", JSONObject().put("audioStreamEnd", true)).toString())
    }

    private fun interruptPlayback() {
        audioTrack?.run { pause(); flush(); play() }
    }

    private fun writeLed(
        mode: ThunderboardProtocol.LedMode,
        mic: ThunderboardProtocol.MicControl = ThunderboardProtocol.MicControl.NO_CHANGE
    ) {
        val g = gatt ?: return
        val ch = ledChar ?: return
        val payload = ThunderboardProtocol.encodeLedCommand(mode, mic)
        if (mic == ThunderboardProtocol.MicControl.NO_CHANGE && payload.contentEquals(lastLedPayload)) {
            return
        }
        lastLedPayload = payload
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            g.writeCharacteristic(ch, payload, BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
        } else {
            @Suppress("DEPRECATION")
            ch.value = payload
            @Suppress("DEPRECATION")
            g.writeCharacteristic(ch)
        }
    }

    private val gattCallback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                g.requestMtu(247)
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    g.setPreferredPhy(
                        BluetoothDevice.PHY_LE_2M_MASK,
                        BluetoothDevice.PHY_LE_2M_MASK,
                        BluetoothDevice.PHY_OPTION_NO_PREFERRED
                    )
                }
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                lastLedPayload = null
                onStatus("BRD4166A disconnected")
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            g.discoverServices()
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val svc = g.getService(ThunderboardProtocol.SERVICE_UUID) ?: return
            ledChar = svc.getCharacteristic(ThunderboardProtocol.LED_CHAR_UUID)
            lastLedPayload = null
            cccdQueue.clear()
            svc.getCharacteristic(ThunderboardProtocol.AUDIO_CHAR_UUID)?.let(cccdQueue::addLast)
            svc.getCharacteristic(ThunderboardProtocol.IMU_CHAR_UUID)?.let(cccdQueue::addLast)
            enableNextNotify(g)
            connectGeminiLive()
        }

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
            enableNextNotify(g)
        }

        override fun onCharacteristicChanged(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic,
            value: ByteArray
        ) = handleNotify(characteristic.uuid, value)

        @Deprecated("API < 33")
        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            @Suppress("DEPRECATION")
            characteristic.value?.let { handleNotify(characteristic.uuid, it) }
        }
    }

    private fun enableNextNotify(g: BluetoothGatt) {
        val ch = cccdQueue.removeFirstOrNull() ?: return
        g.setCharacteristicNotification(ch, true)
        val cccd = ch.getDescriptor(ThunderboardProtocol.CCCD_UUID) ?: return
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
        } else {
            @Suppress("DEPRECATION")
            cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            @Suppress("DEPRECATION")
            g.writeDescriptor(cccd)
        }
    }

    private fun handleNotify(uuid: UUID, bytes: ByteArray) {
        when (uuid) {
            ThunderboardProtocol.AUDIO_CHAR_UUID -> {
                if (muted) return
                val decoded = ThunderboardProtocol.decodeAudioPacket(bytes) ?: return
                sendPcm16k(decoded.pcm16Le)
                if (decoded.endOfUtterance) sendAudioStreamEnd()
            }
            ThunderboardProtocol.IMU_CHAR_UUID -> {
                val evt = ThunderboardProtocol.parseImuPacket(bytes) ?: return
                lastLedPayload = null
                onStatus("IMU: ${evt.gesture} (${evt.posture})")
                when (evt.gesture) {
                    "raise_to_talk" -> if (!muted) {
                        listening = true
                        writeLed(ThunderboardProtocol.LedMode.LISTENING, ThunderboardProtocol.MicControl.STREAM_ON)
                    }
                    "lower_idle" -> {
                        listening = false
                        sendAudioStreamEnd()
                        writeLed(ThunderboardProtocol.LedMode.THINKING, ThunderboardProtocol.MicControl.STREAM_OFF)
                    }
                    "flip_face_down" -> {
                        muted = true
                        listening = false
                        interruptPlayback()
                        sendAudioStreamEnd()
                        writeLed(ThunderboardProtocol.LedMode.MUTED, ThunderboardProtocol.MicControl.MUTE)
                    }
                    "flip_face_up" -> {
                        muted = false
                        writeLed(ThunderboardProtocol.LedMode.IDLE, ThunderboardProtocol.MicControl.STREAM_OFF)
                    }
                    "shake" -> {
                        listening = false
                        interruptPlayback()
                        sendAudioStreamEnd()
                        writeLed(ThunderboardProtocol.LedMode.IDLE, ThunderboardProtocol.MicControl.STREAM_OFF)
                    }
                    "double_tap", "button0_press" -> {
                        listening = !listening
                        muted = false
                        if (!listening) sendAudioStreamEnd()
                        writeLed(
                            if (listening) ThunderboardProtocol.LedMode.LISTENING else ThunderboardProtocol.LedMode.IDLE,
                            if (listening) ThunderboardProtocol.MicControl.STREAM_ON else ThunderboardProtocol.MicControl.STREAM_OFF
                        )
                    }
                }
            }
        }
    }

    private fun ensureAudioTrack(): AudioTrack {
        audioTrack?.let { return it }
        val minBuf = AudioTrack.getMinBufferSize(
            24_000,
            AudioFormat.CHANNEL_OUT_MONO,
            AudioFormat.ENCODING_PCM_16BIT
        ).coerceAtLeast(4096)
        return AudioTrack.Builder()
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_ASSISTANT)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                    .build()
            )
            .setAudioFormat(
                AudioFormat.Builder()
                    .setSampleRate(24_000)
                    .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                    .build()
            )
            .setBufferSizeInBytes(minBuf * 2)
            .setTransferMode(AudioTrack.MODE_STREAM)
            .build()
            .also {
                it.play()
                audioTrack = it
            }
    }
}
