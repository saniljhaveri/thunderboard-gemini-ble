package com.thunderboard.gemini

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID

/**
 * Pure-Kotlin IMA-ADPCM decoder, IMU packet parser, and RGB LED command encoder
 * for the Silicon Labs BRD4166A (Thunderboard Sense 2) Gemini extension.
 * Zero external or harness dependencies.
 */
object ThunderboardProtocol {
    val SERVICE_UUID: UUID = UUID.fromString("7e570001-b4d4-4166-a000-000000000001")
    val AUDIO_CHAR_UUID: UUID = UUID.fromString("7e570002-b4d4-4166-a000-000000000001")
    val IMU_CHAR_UUID: UUID = UUID.fromString("7e570003-b4d4-4166-a000-000000000001")
    val LED_CHAR_UUID: UUID = UUID.fromString("7e570004-b4d4-4166-a000-000000000001")
    val CCCD_UUID: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

    private const val FLAG_END_OF_UTTERANCE = 1 shl 0
    private const val FLAG_VOICE_ACTIVE = 1 shl 1

    private val IMA_INDEX_TABLE = intArrayOf(
        -1, -1, -1, -1, 2, 4, 6, 8,
        -1, -1, -1, -1, 2, 4, 6, 8
    )

    private val IMA_STEP_TABLE = intArrayOf(
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
        34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
        157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
        724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
        3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
        15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
    )

    data class DecodedAudio(
        val seq: Int,
        val endOfUtterance: Boolean,
        val voiceActive: Boolean,
        val pcm16Le: ByteArray
    )

    data class ImuEvent(
        val gesture: String,
        val posture: String,
        val axMg: Short,
        val ayMg: Short,
        val azMg: Short,
        val batteryMv: Int
    )

    enum class LedMode(val code: Byte, val r: Int, val g: Int, val b: Int, val brightness: Int) {
        IDLE(0, 16, 24, 32, 24),
        LISTENING(1, 0, 220, 255, 180),
        THINKING(2, 255, 170, 0, 160),
        SPEAKING(3, 40, 120, 255, 200),
        MUTED(4, 255, 24, 24, 140),
        ALERT(5, 220, 40, 255, 200),
        ERROR(6, 255, 0, 0, 255)
    }

    enum class MicControl(val code: Byte) {
        NO_CHANGE(0),
        STREAM_ON(1),
        MUTE(2),
        STREAM_OFF(3)
    }

    fun decodeAudioPacket(packet: ByteArray): DecodedAudio? {
        if (packet.size < 6) return null
        val buf = ByteBuffer.wrap(packet).order(ByteOrder.LITTLE_ENDIAN)
        val seq = buf.short.toInt() and 0xFFFF
        var predictor = buf.short.toInt()
        var index = (packet[4].toInt() and 0xFF).coerceIn(0, 88)
        val flags = packet[5].toInt() and 0xFF

        val payloadLen = packet.size - 6
        val pcmOut = ByteArray(payloadLen * 4)
        var outPos = 0

        for (i in 6 until packet.size) {
            val b = packet[i].toInt() and 0xFF
            for (shift in intArrayOf(0, 4)) {
                val nibble = (b ushr shift) and 0x0F
                val step = IMA_STEP_TABLE[index]
                var diff = step shr 3
                if ((nibble and 1) != 0) diff += step shr 2
                if ((nibble and 2) != 0) diff += step shr 1
                if ((nibble and 4) != 0) diff += step
                predictor = if ((nibble and 8) != 0) predictor - diff else predictor + diff
                predictor = predictor.coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt())
                index = (index + IMA_INDEX_TABLE[nibble]).coerceIn(0, 88)
                pcmOut[outPos++] = (predictor and 0xFF).toByte()
                pcmOut[outPos++] = ((predictor ushr 8) and 0xFF).toByte()
            }
        }

        return DecodedAudio(
            seq = seq,
            endOfUtterance = (flags and FLAG_END_OF_UTTERANCE) != 0,
            voiceActive = (flags and FLAG_VOICE_ACTIVE) != 0,
            pcm16Le = pcmOut
        )
    }

    fun parseImuPacket(packet: ByteArray): ImuEvent? {
        if (packet.size < 10) return null
        val buf = ByteBuffer.wrap(packet).order(ByteOrder.LITTLE_ENDIAN)
        val gestureCode = buf.get().toInt() and 0xFF
        val postureCode = buf.get().toInt() and 0xFF
        val ax = buf.short
        val ay = buf.short
        val az = buf.short
        val batteryMv = buf.short.toInt() and 0xFFFF

        val gesture = when (gestureCode) {
            1 -> "raise_to_talk"
            2 -> "lower_idle"
            3 -> "flip_face_down"
            4 -> "flip_face_up"
            5 -> "double_tap"
            6 -> "shake"
            7 -> "button0_press"
            8 -> "button1_press"
            9 -> "orientation_sample"
            else -> "unknown"
        }
        val posture = when (postureCode) {
            1 -> "on_desk"
            2 -> "in_hand"
            3 -> "face_down"
            4 -> "moving"
            else -> "unknown"
        }
        return ImuEvent(gesture, posture, ax, ay, az, batteryMv)
    }

    fun encodeLedCommand(mode: LedMode, micControl: MicControl = MicControl.NO_CHANGE): ByteArray {
        return byteArrayOf(
            mode.code,
            mode.r.toByte(),
            mode.g.toByte(),
            mode.b.toByte(),
            mode.brightness.toByte(),
            micControl.code
        )
    }
}
