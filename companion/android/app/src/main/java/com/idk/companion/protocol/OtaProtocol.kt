package com.idk.companion.protocol

import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.util.UUID
import java.util.zip.CRC32

/**
 * The watch's own updater over Bluetooth, the one its maker's app uses, which figOS leaves in place: a session of its own
 * (the pairing secret, a random number from each side), then the watch asks for the parts of the image that differ from
 * what it runs, checks the whole and installs it. The session follows cmf-watch-sdk's link.py (MIT, Egor Kolesnikov).
 */
object OtaProtocol {
    val OTA_W: UUID = UUID.fromString("02f00000-0000-0000-0000-00000000ff01")
    val OTA_N: UUID = UUID.fromString("02f00000-0000-0000-0000-00000000ff02")

    const val PAIR = 0x8047
    const val PAIR_REPLY = 0x0048
    const val BIND = 0x8049
    const val BIND_REPLY = 0x0049
    const val NONCE = 0x804B
    const val NONCE_REPLY = 0x004C
    const val CONFIRM = 0x804D
    const val CONFIRM_REPLY = 0x0004
    const val BEGIN = 0x9052 // on CMD_W
    const val BEGIN_REPLY = 0xA052
    const val VERSION = 0x9040 // on OTA_W: on CMD_W it restarts the watch
    const val VERSION_REPLY = 0xA040
    const val WANT = 0xA042
    const val PART = 0x9042
    const val WHOLE = 0xA041
    const val END = 0x9041

    val ONE = byteArrayOf(0xA5.toByte())
    val PHONE = ONE + "CMF Watch Pro 2".toByteArray(Charsets.US_ASCII)
    val NEW_VERSION = byteArrayOf(1, 0, 0, 90) // the updater takes any above its own 1.0.0.73

    /** A part's bytes in one frame; with its 11 + 4 bytes of frame it needs an MTU of 242. */
    const val PIECE = 224
    const val MTU_MIN = PIECE + Wp2LinkCodec.HEADER_SIZE + 4 + 3

    private fun sha256(vararg parts: ByteArray): ByteArray =
        MessageDigest.getInstance("SHA-256").also { d -> parts.forEach(d::update) }.digest()

    fun pairRequest(mine: ByteArray, secret: ByteArray): ByteArray = mine + sha256(mine, secret)

    /** The key both sides make of the pairing; null when the watch didn't prove it has the secret. */
    fun authKey(mine: ByteArray, reply: ByteArray, secret: ByteArray): ByteArray? {
        if (reply.size < 48) return null
        val its = reply.copyOfRange(0, 16)
        if (!sha256(its, secret).contentEquals(reply.copyOfRange(16, 48))) return null
        return sha256(mine, its, secret).copyOf(16)
    }

    fun sessionKey(nonce: ByteArray, auth: ByteArray): ByteArray = sha256(nonce.copyOf(16), auth).copyOf(16)

    /** A range of the image the watch asks for; length 0: it has all it wants. */
    data class Want(val offset: Long, val length: Int)

    fun parseWant(plain: ByteArray): Want? {
        if (plain.size < 8) return null
        val b = ByteBuffer.wrap(plain).order(ByteOrder.BIG_ENDIAN)
        val offset = b.int.toLong() and 0xFFFFFFFFL
        val length = b.int
        return if (length < 0) null else Want(offset, length)
    }

    fun pieces(length: Int): Int = (length + PIECE - 1) / PIECE

    /** One frame of a range, in the clear: [index] from 1 to [count]. */
    fun part(count: Int, index: Int, data: ByteArray): ByteArray {
        val b = ByteBuffer.allocate(Wp2LinkCodec.HEADER_SIZE + data.size + 4).order(ByteOrder.BIG_ENDIAN)
        b.put(Wp2LinkCodec.HEAD).putShort((data.size + 4).toShort()).putShort(Wp2LinkCodec.SYSTEM.toShort())
        b.putShort(count.toShort()).putShort(index.toShort()).putShort(PART.toShort())
        b.put(data).order(ByteOrder.LITTLE_ENDIAN).putInt(Wp2LinkCodec.crc32Le(data))
        return b.array()
    }

    /**
     * An image the watch's updater can take: "AOTA", the CRC32 of its header (from 8 to 0x400) at 4, and of its data at
     * 0x18 (from the u16 at 0x12 to the u32 at 0x14), and the watch it is for. A file cut short, damaged or for another
     * watch isn't sent.
     */
    fun isImage(f: RandomAccessFile): Boolean {
        val head = ByteArray(HEAD_BYTES)
        if (f.length() < head.size) return false
        f.seek(0)
        f.readFully(head)
        val h = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN)
        val from = h.getShort(0x12).toInt() and 0xFFFF
        val to = h.getInt(0x14).toLong() and 0xFFFFFFFFL
        if (String(head, 0, 4, Charsets.US_ASCII) != "AOTA" || from < head.size || to < from || to > f.length()) return false
        if (!String(head, Charsets.ISO_8859_1).contains(BOARD)) return false
        if (Wp2LinkCodec.crc32Le(head, 8, head.size - 8) != h.getInt(4)) return false
        val crc = CRC32()
        val buf = ByteArray(64 * 1024)
        f.seek(from.toLong())
        var left = to - from
        while (left > 0) {
            val n = f.read(buf, 0, minOf(left, buf.size.toLong()).toInt())
            if (n < 0) return false
            crc.update(buf, 0, n)
            left -= n
        }
        return crc.value.toInt() == h.getInt(0x18)
    }

    private const val HEAD_BYTES = 0x400
    private const val BOARD = "jx402_01_3089c"   // the CMF Watch Pro 2
}
