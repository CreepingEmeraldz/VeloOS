package com.idk.companion.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.TimeZone

/**
 * Pure-Kotlin codecs matching boards/wp2/board.c and components/figos/sys/notify.c byte-for-byte.
 */
object R1Protocol {
    const val MSG_MAX = Wp2LinkCodec.MSG_MAX
    const val WALL_MAX = 116
    const val R1W_CHUNK_MAX = 119 // 128 - ("R1W" + 0x02 + u32le offset = 8) -> keep <= 119 for safe margin

    data class R1RReply(val flags: Int, val noteKey: Long, val text: String)
    data class R1VChunk(val flags: Int, val noteKey: Long, val seq: Int, val rate: Int, val adpcm: ByteArray) {
        val isStart: Boolean get() = (flags and 1) != 0
        val isEnd: Boolean get() = (flags and 2) != 0
    }
    data class R1MCmd(val cmd: Int, val arg: Int)
    data class R1QRequest(val reqId: Int, val cmd: Int, val prompt: String)
    data class R1FSos(val kind: Int, val reason: Int) {
        val isFall: Boolean get() = kind == 0x10
    }

    sealed class R1DRequest {
        data class Dial(val number: String) : R1DRequest()
        data object SyncFavorites : R1DRequest()
    }

    sealed class R1HTelemetry {
        data class BatteryActivity(
            val batteryPct: Int,
            val charging: Boolean,
            val steps: Long,
            val kcal: Int
        ) : R1HTelemetry()

        data class SleepSummary(
            val asleepMin: Int,
            val efficiencyPct: Int,
            val deepMin: Int,
            val lightMin: Int,
            val remMin: Int,
            val awakeMin: Int
        ) : R1HTelemetry()

        data class SystemStats(
            val heapFreeKb: Int,
            val heapTotalKb: Int,
            val nandFreeKb: Int,
            val nandTotalKb: Int,
            val legacyCount: Int,
            val wasmCount: Int,
            val hrBpm: Int
        ) : R1HTelemetry()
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

    /** Exact note_key matching readKey in components/figos/sys/notify.c. */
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

    /** 5-byte R1F Emergency SOS: "R1F" <0x10=fall | 0x11=manual> <reason> (ignores 4-byte Find Phone). */
    fun parseR1FSos(data: ByteArray): R1FSos? {
        if (data.size != 5 || !hasPrefix(data, "R1F")) return null
        val kind = data[3].toInt() and 0xFF
        if (kind != 0x10 && kind != 0x11) return null
        return R1FSos(kind, data[4].toInt() and 0xFF)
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

    /** R1I<app_id>: OS-injected sender app id preceding R1Q. */
    fun parseR1I(data: ByteArray): String? {
        if (data.size < 4 || !hasPrefix(data, "R1I")) return null
        return data.copyOfRange(3, data.size).toString(Charsets.UTF_8).trimEnd('\u0000').trim()
    }

    /** R1Q: "R1Q" <req_id:u8> <cmd:u8> <prompt_utf8>. */
    fun parseR1Q(data: ByteArray): R1QRequest? {
        if (data.size < 5 || !hasPrefix(data, "R1Q")) return null
        val reqId = data[3].toInt() and 0xFF
        val cmd = data[4].toInt() and 0xFF
        val prompt = if (data.size > 5) data.copyOfRange(5, data.size).toString(Charsets.UTF_8) else ""
        return R1QRequest(reqId, cmd, prompt)
    }

    /** R1H telemetry burst matching boards/wp2/board.c r1_send_telemetry() byte-for-byte. */
    fun parseR1H(data: ByteArray): R1HTelemetry? {
        if (data.size < 4 || !hasPrefix(data, "R1H")) return null
        val bb = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN)
        return when (data[3].toInt() and 0xFF) {
            0x10 -> {
                if (data.size < 12) return null
                val bat = data[4].toInt() and 0xFF
                val charging = (data[5].toInt() and 0xFF) != 0
                val steps = bb.getInt(6).toLong() and 0xFFFFFFFFL
                val kcal = bb.getShort(10).toInt() and 0xFFFF
                R1HTelemetry.BatteryActivity(bat, charging, steps, kcal)
            }
            0x11 -> {
                if (data.size < 15) return null
                R1HTelemetry.SleepSummary(
                    asleepMin = bb.getShort(4).toInt() and 0xFFFF,
                    efficiencyPct = data[6].toInt() and 0xFF,
                    deepMin = bb.getShort(7).toInt() and 0xFFFF,
                    lightMin = bb.getShort(9).toInt() and 0xFFFF,
                    remMin = bb.getShort(11).toInt() and 0xFFFF,
                    awakeMin = bb.getShort(13).toInt() and 0xFFFF
                )
            }
            0x12 -> {
                if (data.size < 15) return null
                R1HTelemetry.SystemStats(
                    heapFreeKb = bb.getShort(4).toInt() and 0xFFFF,
                    heapTotalKb = bb.getShort(6).toInt() and 0xFFFF,
                    nandFreeKb = bb.getShort(8).toInt() and 0xFFFF,
                    nandTotalKb = bb.getShort(10).toInt() and 0xFFFF,
                    legacyCount = data[12].toInt() and 0xFF,
                    wasmCount = data[13].toInt() and 0xFF,
                    hrBpm = data[14].toInt() and 0xFF
                )
            }
            else -> null
        }
    }

    /** R1W ACK: "R1W" <status:u8> (1 = committed, 0 = cleared). */
    fun parseR1WAck(data: ByteArray): Int? {
        if (data.size < 4 || !hasPrefix(data, "R1W")) return null
        return data[3].toInt() and 0xFF
    }

    // ----- Phone -> Watch builders -----

    /** R1T: u32 unix UTC seconds + i32 seconds east of UTC (boards/wp2/board.c phone_time). */
    fun buildR1T(
        unixSec: Long = System.currentTimeMillis() / 1000L,
        tzOffsetSec: Int = TimeZone.getDefault().getOffset(System.currentTimeMillis()) / 1000
    ): ByteArray {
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

    /** R1F Emergency SOS ACK: 5 bytes "R1F" <0x10> <status: 1=dialed, 2=dry-run, 0=disabled>. */
    fun buildR1FSosAck(status: Int): ByteArray =
        byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'F'.code.toByte(), 0x10, status.toByte())

    /** R1C: notify WASM app that its phone settings/permission changed. */
    fun buildR1C(appId: String): ByteArray =
        ("R1C" + appId).toByteArray(Charsets.UTF_8).let {
            if (it.size > MSG_MAX) it.copyOf(MSG_MAX) else it
        }

    /** R1H request: "R1H" <0x01>. */
    fun buildR1HRequest(): ByteArray =
        byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'H'.code.toByte(), 0x01)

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

    /** R1A chunked UTF-8 reply for WASM apps (<= 122 B text per packet). */
    fun buildR1AChunks(reqId: Int, text: String, isError: Boolean = false): List<ByteArray> {
        val maxPayload = MSG_MAX - 6 // 122 bytes
        val safeText = text.ifEmpty { " " }
        val parts = ArrayList<ByteArray>()
        var idx = 0
        while (idx < safeText.length) {
            val out = ArrayList<Byte>(maxPayload)
            while (idx < safeText.length) {
                val cp = safeText.codePointAt(idx)
                val b = String(Character.toChars(cp)).toByteArray(Charsets.UTF_8)
                if (out.size + b.size > maxPayload) break
                for (byte in b) out.add(byte)
                idx += Character.charCount(cp)
            }
            if (out.isEmpty()) break
            parts.add(out.toByteArray())
        }
        if (parts.isEmpty()) parts.add(byteArrayOf(' '.code.toByte()))
        return parts.mapIndexed { chunkIdx, chunk ->
            val last = chunkIdx == parts.lastIndex
            val flags = (if (last) 1 else 0) or (if (isError) 2 else 0)
            val pkt = ByteArray(6 + chunk.size)
            pkt[0] = 'R'.code.toByte(); pkt[1] = '1'.code.toByte(); pkt[2] = 'A'.code.toByte()
            pkt[3] = (reqId and 0xFF).toByte()
            pkt[4] = (chunkIdx and 0xFF).toByte()
            pkt[5] = flags.toByte()
            chunk.copyInto(pkt, 6)
            pkt
        }
    }

    /** Encodes ARGB8888 pixels to little-endian RGB565 matching boards/wp2/board.c wallpaper buffer. */
    fun encodeRgb565(argb: IntArray): ByteArray {
        val out = ByteArray(argb.size * 2)
        for (i in argb.indices) {
            val p = argb[i]
            val r = (p ushr 16) and 0xFF
            val g = (p ushr 8) and 0xFF
            val b = p and 0xFF
            val v = ((r ushr 3) shl 11) or ((g ushr 2) shl 5) or (b ushr 3)
            out[i * 2] = (v and 0xFF).toByte()
            out[i * 2 + 1] = ((v ushr 8) and 0xFF).toByte()
        }
        return out
    }

    /** R1W Begin: "R1W" <0x01> <w:u16le> <h:u16le>. */
    fun buildR1WBegin(w: Int, h: Int): ByteArray =
        ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
            .put('R'.code.toByte()).put('1'.code.toByte()).put('W'.code.toByte())
            .put(0x01)
            .putShort(w.toShort())
            .putShort(h.toShort())
            .array()

    /** R1W Chunks: "R1W" <0x02> <byte_offset:u32le> <rgb565_bytes[<=119]>. */
    fun buildR1WChunks(rgb565: ByteArray): List<ByteArray> {
        val chunks = ArrayList<ByteArray>((rgb565.size + R1W_CHUNK_MAX - 1) / R1W_CHUNK_MAX)
        var off = 0
        while (off < rgb565.size) {
            val len = minOf(R1W_CHUNK_MAX, rgb565.size - off)
            val pkt = ByteArray(8 + len)
            pkt[0] = 'R'.code.toByte(); pkt[1] = '1'.code.toByte(); pkt[2] = 'W'.code.toByte()
            pkt[3] = 0x02
            ByteBuffer.wrap(pkt, 4, 4).order(ByteOrder.LITTLE_ENDIAN).putInt(off)
            rgb565.copyInto(pkt, 8, off, off + len)
            chunks.add(pkt)
            off += len
        }
        return chunks
    }

    /** R1W Commit: "R1W" <0x03>. */
    fun buildR1WCommit(): ByteArray =
        byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'W'.code.toByte(), 0x03)

    /** R1W Clear: "R1W" <0x04>. */
    fun buildR1WClear(): ByteArray =
        byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'W'.code.toByte(), 0x04)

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
