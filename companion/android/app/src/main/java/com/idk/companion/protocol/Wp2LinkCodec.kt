package com.idk.companion.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID
import java.util.zip.CRC32
import javax.crypto.Cipher
import javax.crypto.spec.IvParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * Byte-for-byte Kotlin port of cmf-watch-sdk/src/wp2apps/link.py & channel.py.
 * Frame header (>BHHHHH = 11 B): [0xF5, bodyLen, c1, 1, 1, c2] + AES-128-CBC(payload + crc32_le).
 */
object Wp2LinkCodec {
    val CMD_W: UUID = UUID.fromString("0000fff2-0000-1000-8000-00805f9b34fb")
    val CMD_N: UUID = UUID.fromString("0000fff1-0000-1000-8000-00805f9b34fb")
    val SHELL_W: UUID = UUID.fromString("77d4ff01-2fe2-2334-0d35-9ccd078f529c")
    val SHELL_N: UUID = UUID.fromString("77d4ff02-2fe2-2334-0d35-9ccd078f529c")
    val DATA_N: UUID = UUID.fromString("02f00000-0000-0000-0000-00000000ffe2")
    val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

    const val HEAD: Byte = 0xF5.toByte()
    const val HEADER_SIZE = 11
    const val SYSTEM = 0xFFFF
    const val MSG = 0x90A5
    const val MSG_REPLY = 0xB0A5
    const val PING = 0x90A7
    const val PING_REPLY = 0xB0A7
    const val STUB_EVENT = 0xB0A6
    const val SLOT_ANY: Byte = 0xFF.toByte()
    const val MSG_MAX = 128
    private const val BODY_MAX = 4096

    // the statuses of a MSG_REPLY and a PING_REPLY (cmf-watch-sdk install.py Status)
    const val ST_OK = 0
    const val ST_BUSY = 5
    const val ST_NO_APP = 7
    const val ST_FULL = 8
    const val ST_PAUSED = 9

    private val IV: ByteArray = hexToBytes("5051525354555657606162636465665A")

    data class Frame(val c1: Int, val c2: Int, val body: ByteArray) {
        override fun equals(other: Any?): Boolean =
            other is Frame && c1 == other.c1 && c2 == other.c2 && body.contentEquals(other.body)

        override fun hashCode(): Int = (c1 * 31 + c2) * 31 + body.contentHashCode()
    }

    data class WatchEvent(val seq: Int, val slot: Int, val data: ByteArray) {
        override fun equals(other: Any?): Boolean =
            other is WatchEvent && seq == other.seq && slot == other.slot && data.contentEquals(other.data)

        override fun hashCode(): Int = (seq * 31 + slot) * 31 + data.contentHashCode()
    }

    fun crc32Le(data: ByteArray, offset: Int = 0, len: Int = data.size - offset): Int {
        val crc = CRC32()
        crc.update(data, offset, len)
        return crc.value.toInt()
    }

    fun encrypt(key: ByteArray, payload: ByteArray): ByteArray {
        require(key.size == 16) { "Key must be 16 bytes" }
        val plain = ByteArray(payload.size + 4)
        payload.copyInto(plain, 0)
        val crc = crc32Le(payload)
        ByteBuffer.wrap(plain, payload.size, 4).order(ByteOrder.LITTLE_ENDIAN).putInt(crc)
        val cipher = Cipher.getInstance("AES/CBC/PKCS5Padding")
        cipher.init(Cipher.ENCRYPT_MODE, SecretKeySpec(key, "AES"), IvParameterSpec(IV))
        return cipher.doFinal(plain)
    }

    fun decrypt(key: ByteArray, ciphertext: ByteArray): ByteArray {
        require(key.size == 16) { "Key must be 16 bytes" }
        require(ciphertext.isNotEmpty() && ciphertext.size % 16 == 0) { "Ciphertext not block-aligned" }
        val cipher = Cipher.getInstance("AES/CBC/PKCS5Padding")
        cipher.init(Cipher.DECRYPT_MODE, SecretKeySpec(key, "AES"), IvParameterSpec(IV))
        val body = cipher.doFinal(ciphertext)
        require(body.size >= 4) { "Decrypted payload too short" }
        val expected = ByteBuffer.wrap(body, body.size - 4, 4).order(ByteOrder.LITTLE_ENDIAN).int
        val actual = crc32Le(body, 0, body.size - 4)
        require(actual == expected) { "Payload CRC32 mismatch" }
        return body.copyOfRange(0, body.size - 4)
    }

    fun buildFrame(c1: Int, c2: Int, payload: ByteArray, key: ByteArray?): ByteArray {
        val body = if (key != null) {
            encrypt(key, payload)
        } else {
            val out = ByteArray(payload.size + 4)
            payload.copyInto(out, 0)
            ByteBuffer.wrap(out, payload.size, 4).order(ByteOrder.LITTLE_ENDIAN).putInt(crc32Le(payload))
            out
        }
        val buf = ByteBuffer.allocate(HEADER_SIZE + body.size).order(ByteOrder.BIG_ENDIAN)
        buf.put(HEAD)
        buf.putShort(body.size.toShort())
        buf.putShort(c1.toShort())
        buf.putShort(1)
        buf.putShort(1)
        buf.putShort(c2.toShort())
        buf.put(body)
        return buf.array()
    }

    fun buildMsgFrame(r1Payload: ByteArray, key: ByteArray, slot: Byte = SLOT_ANY): ByteArray {
        require(r1Payload.size in 1..MSG_MAX) { "R1 payload must be 1..$MSG_MAX bytes, got ${r1Payload.size}" }
        val wrapped = ByteArray(1 + r1Payload.size)
        wrapped[0] = slot
        r1Payload.copyInto(wrapped, 1)
        return buildFrame(SYSTEM, MSG, wrapped, key)
    }

    fun buildPingFrame(key: ByteArray): ByteArray =
        buildFrame(SYSTEM, PING, byteArrayOf(0), key)

    fun parseEvent(key: ByteArray, body: ByteArray): WatchEvent {
        val plain = decrypt(key, body)
        require(plain.size >= 3) { "EVENT too short: ${plain.size}" }
        return WatchEvent(
            seq = plain[0].toInt() and 0xFF,
            slot = plain[1].toInt() and 0xFF,
            data = plain.copyOfRange(2, plain.size)
        )
    }

    /** Frames out of the notifications' bytes. A frame longer than any the watch sends is noise: the search goes on after it. */
    class FrameParser {
        private var buf = ByteArray(0)

        @Synchronized
        fun reset() {
            buf = ByteArray(0)
        }

        @Synchronized
        fun feed(chunk: ByteArray): List<Frame> {
            buf = if (buf.isEmpty()) chunk.copyOf() else buf + chunk
            val out = mutableListOf<Frame>()
            while (true) {
                val start = buf.indexOf(HEAD)
                if (start < 0) {
                    buf = ByteArray(0)
                    break
                }
                if (start > 0) buf = buf.copyOfRange(start, buf.size)
                if (buf.size < HEADER_SIZE) break
                val bb = ByteBuffer.wrap(buf, 0, HEADER_SIZE).order(ByteOrder.BIG_ENDIAN)
                bb.get() // 0xF5
                val length = bb.short.toInt() and 0xFFFF
                val c1 = bb.short.toInt() and 0xFFFF
                bb.short // ver
                bb.short // seq/sub
                val c2 = bb.short.toInt() and 0xFFFF
                val size = if (c1 == SYSTEM && c2 == 0x0048 && length >= 4) length - 4 else length
                if (size > BODY_MAX) {
                    buf = buf.copyOfRange(1, buf.size)
                    continue
                }
                if (buf.size < HEADER_SIZE + size) break
                out.add(Frame(c1, c2, buf.copyOfRange(HEADER_SIZE, HEADER_SIZE + size)))
                buf = buf.copyOfRange(HEADER_SIZE + size, buf.size)
            }
            return out
        }
    }

    fun hexToBytes(hex: String): ByteArray {
        val clean = hex.trim()
        require(clean.length % 2 == 0) { "Odd hex length" }
        return ByteArray(clean.length / 2) { i ->
            clean.substring(i * 2, i * 2 + 2).toInt(16).toByte()
        }
    }

    fun bytesToHex(bytes: ByteArray): String = buildString(bytes.size * 2) {
        for (b in bytes) append("%02x".format(b.toInt() and 0xFF))
    }
}
