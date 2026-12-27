package com.idk.companion.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.TimeZone

/**
 * Pure-Kotlin codecs matching boards/wp2/board.c and components/figos/sys/notify.c byte-for-byte.
 */
object R1Protocol {
    const val MSG_MAX = Wp2LinkCodec.MSG_MAX

    data class R1RReply(val flags: Int, val noteKey: Long, val text: String)
    data class R1VChunk(val flags: Int, val noteKey: Long, val seq: Int, val rate: Int, val adpcm: ByteArray) {
        val isStart: Boolean get() = (flags and 1) != 0
        val isEnd: Boolean get() = (flags and 2) != 0
    }
    data class R1MCmd(val cmd: Int, val arg: Int)
    sealed class R1DRequest {
        data class Dial(val number: String) : R1DRequest()
        data object SyncFavorites : R1DRequest()
    }

    /** Exact FNV-1a 32-bit hash matching fnv_str() in components/figos/sys/notify.c. */
    fun fnv1aContent(title: String, text: String): UInt {
        var h = 2166136261u
        for (b in title.toByteArray(Charsets.UTF_8)) {
            h = (h xor (b.toInt() and 0xFF).toUInt()) * 16777619u
        }
        for (b in text.toByteArray(Charsets.UTF_8)) {
            h = (h xor (b.toInt() and 0xFF).toUInt()) * 16777619u
        }
        return h
    }

    /** Exact note_key matching readKey in components/figos/sys/notify.c:738-741. */
    fun computeNoteKey(title: String, text: String, wallSec: Long): UInt =
        fnv1aContent(title, text) xor (wallSec and 0xFFFFFFFFL).toUInt()

    // ----- Watch -> Phone parsers -----

    fun parseR1R(data: ByteArray): R1RReply? {
        if (data.size < 8 || !hasPrefix(data, "R1R")) return null
        val flags = data[3].toInt() and 0xFF
        val key = ByteBuffer.wrap(data, 4, 4).order(ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFFFFFFL
        val text = data.copyOfRange(8, data.size).toString(Charsets.UTF_8)
        return R1RReply(flags, key, text)
    }

    fun parseR1V(data: ByteArray): R1VChunk? {
        if (data.size < 10 || !hasPrefix(data, "R1V")) return null
        val flags = data[3].toInt() and 0xFF
        val bb = ByteBuffer.wrap(data, 4, 6).order(ByteOrder.LITTLE_ENDIAN)
        val key = bb.int.toLong() and 0xFFFFFFFFL
        val seq = bb.short.toInt() and 0xFFFF
        val start = (flags and 1) != 0
        val hdr = if (start) 12 else 10
        if (data.size < hdr) return null
        val rate = if (start) ByteBuffer.wrap(data, 10, 2).order(ByteOrder.LITTLE_ENDIAN).short.toInt() and 0xFFFF else 8000
        return R1VChunk(flags, key, seq, rate, data.copyOfRange(hdr, data.size))
    }

    fun parseR1G(data: ByteArray): Int? {
        if (data.size < 4 || !hasPrefix(data, "R1G")) return null
        return data[3].toInt() and 0xFF
    }

    fun parseR1M(data: ByteArray): R1MCmd? {
        if (data.size < 5 || !hasPrefix(data, "R1M")) return null
        return R1MCmd(data[3].toInt() and 0xFF, data[4].toInt() and 0xFF)
    }

    fun parseR1D(data: ByteArray): R1DRequest? {
        if (data.size < 4 || !hasPrefix(data, "R1D")) return null
        return when (data[3].toInt() and 0xFF) {
            0x01 -> R1DRequest.Dial(data.copyOfRange(4, data.size).toString(Charsets.UTF_8).trim())
            0x02 -> R1DRequest.SyncFavorites
            else -> null
        }
    }

    // ----- Phone -> Watch builders -----

    /** R1T: u32 unix UTC seconds + i32 seconds east of UTC (boards/wp2/board.c phone_time). */
    fun buildR1T(unixSec: Long = System.currentTimeMillis() / 1000L, tzOffsetSec: Int = TimeZone.getDefault().getOffset(System.currentTimeMillis()) / 1000): ByteArray {
        val bb = ByteBuffer.allocate(11).order(ByteOrder.LITTLE_ENDIAN)
        bb.put('R'.code.toByte()).put('1'.code.toByte()).put('T'.code.toByte())
        bb.putInt((unixSec and 0xFFFFFFFFL).toInt())
        bb.putInt(tzOffsetSec)
        return bb.array()
    }

    /** R1R ACK: status 1=sent, 0=failed, 2=no RemoteInput. */
    fun buildR1RAck(noteKey: Long, status: Int): ByteArray =
        ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
            .put('R'.code.toByte()).put('1'.code.toByte()).put('R'.code.toByte())
            .put(status.toByte())
            .putInt((noteKey and 0xFFFFFFFFL).toInt())
            .array()

    /** R1V ACK: status 1=saved/handled, 0=failed. */
    fun buildR1VAck(noteKey: Long, status: Int): ByteArray =
        ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
            .put('R'.code.toByte()).put('1'.code.toByte()).put('V'.code.toByte())
            .put(status.toByte())
            .putInt((noteKey and 0xFFFFFFFFL).toInt())
            .array()

    /** R1G ACK: status 1=launched, 0=failed. */
    fun buildR1GAck(status: Int): ByteArray =
        byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'G'.code.toByte(), status.toByte())

    /** R1M Now Playing: "R1M" <0x10> <playing> <title|artist> (max 128 B). */
    fun buildR1MNow(playing: Boolean, title: String, artist: String): ByteArray {
        val payload = truncateUtf8("${title.replace('|', ' ')}|${artist.replace('|', ' ')}", MSG_MAX - 5)
        val out = ByteArray(5 + payload.size)
        out[0] = 'R'.code.toByte(); out[1] = '1'.code.toByte(); out[2] = 'M'.code.toByte()
        out[3] = 0x10
        out[4] = if (playing) 1 else 0
        payload.copyInto(out, 5)
        return out
    }

    /** R1M Queue Item: "R1M" <0x11> <idx> <total> <title|artist> (total=0 clears queue). */
    fun buildR1MQueueItem(idx: Int, total: Int, title: String, artist: String): ByteArray {
        val payload = if (total == 0) ByteArray(0) else truncateUtf8("${title.replace('|', ' ')}|${artist.replace('|', ' ')}", MSG_MAX - 6)
        val out = ByteArray(6 + payload.size)
        out[0] = 'R'.code.toByte(); out[1] = '1'.code.toByte(); out[2] = 'M'.code.toByte()
        out[3] = 0x11
        out[4] = idx.toByte()
        out[5] = total.toByte()
        payload.copyInto(out, 6)
        return out
    }

    /** R1D Favorite Contact: "R1D" <0x10> <idx> <total> <name|number> (total=0 clears list). */
    fun buildR1DContact(idx: Int, total: Int, name: String, number: String): ByteArray {
        val payload = if (total == 0) ByteArray(0) else truncateUtf8("${name.replace('|', ' ')}|${number.replace('|', ' ')}", MSG_MAX - 6)
        val out = ByteArray(6 + payload.size)
        out[0] = 'R'.code.toByte(); out[1] = '1'.code.toByte(); out[2] = 'D'.code.toByte()
        out[3] = 0x10
        out[4] = idx.toByte()
        out[5] = total.toByte()
        payload.copyInto(out, 6)
        return out
    }

    fun truncateUtf8(text: String, maxBytes: Int): ByteArray {
        if (maxBytes <= 0) return ByteArray(0)
        val out = ArrayList<Byte>(maxBytes)
        var i = 0
        while (i < text.length) {
            val cp = text.codePointAt(i)
            val ch = String(Character.toChars(cp))
            val b = ch.toByteArray(Charsets.UTF_8)
            if (out.size + b.size > maxBytes) break
            for (byte in b) out.add(byte)
            i += Character.charCount(cp)
        }
        return out.toByteArray()
    }

    private fun hasPrefix(data: ByteArray, prefix: String): Boolean {
        for (i in prefix.indices) if (data[i] != prefix[i].code.toByte()) return false
        return true
    }
}

/** Converts common Unicode emojis to readable ASCII tags so watches without full emoji packs avoid tofu boxes. */
object EmojiCleaner {
    private val MAP = listOf(
        "❤️" to "[heart]", "❤" to "[heart]", "♥" to "[heart]",
        "😂" to ":D", "🤣" to ":D", "😊" to ":)", "😁" to ":D", "😍" to "<3",
        "😭" to ":'(", "😢" to ":(", "😎" to "B)", "😉" to ";)", "🙂" to ":)",
        "👍" to "[ok]", "👎" to "[no]", "🔥" to "[fire]", "🎉" to "[party]",
        "🙏" to "[thanks]", "💯" to "100%", "✨" to "*", "⭐" to "*",
        "✅" to "[ok]", "❌" to "[x]", "⚠️" to "[!]", "⚠" to "[!]",
        "📞" to "[call]", "📷" to "[photo]", "🎥" to "[video]", "🎤" to "[voice]",
        "🎵" to "[music]", "🎧" to "[music]", "📍" to "[pin]"
    )

    fun clean(input: String): String {
        var s = input
        for ((emoji, tag) in MAP) {
            if (s.contains(emoji)) s = s.replace(emoji, tag)
        }
        return s.trim()
    }
}
