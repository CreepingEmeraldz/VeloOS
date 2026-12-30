package com.idk.companion.protocol

import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Exact inverse of ima_enc_one() / encode_adpcm_8k() in components/figos/sys/notify.c.
 * Low nibble first, high nibble second, 8 kHz mono 16-bit PCM output.
 */
object ImaAdpcmDecoder {
    private val IMA_STEP = intArrayOf(
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
        130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
        1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
        8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
    )
    private val IMA_IDX = intArrayOf(-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)

    fun decodeToPcm16(adpcm: ByteArray): ShortArray {
        val out = ShortArray(adpcm.size * 2)
        var pred = 0
        var idx = 0
        var o = 0
        for (b in adpcm) {
            val v = b.toInt() and 0xFF
            for (nibble in intArrayOf(v and 0x0F, (v ushr 4) and 0x0F)) {
                val step = IMA_STEP[idx]
                var delta = step shr 3
                if ((nibble and 4) != 0) delta += step
                if ((nibble and 2) != 0) delta += step shr 1
                if ((nibble and 1) != 0) delta += step shr 2
                pred = if ((nibble and 8) != 0) pred - delta else pred + delta
                if (pred > 32767) pred = 32767
                if (pred < -32768) pred = -32768
                idx += IMA_IDX[nibble]
                if (idx < 0) idx = 0
                if (idx > 88) idx = 88
                out[o++] = pred.toShort()
            }
        }
        return out
    }

    /**
     * The voice as loud as a phone's own recording: the watch's microphones give a quiet one, which Gemini mishears and
     * nobody can listen to. By its loudest fifth of a second, to −20 dBFS and at most twelve times; peaks are rounded off,
     * never folded over. A recording of silence stays what it is.
     */
    fun louder(pcm: ShortArray, rate: Int): ShortArray {
        val part = maxOf(rate / 5, 1)
        var mean = 0L
        for (s in pcm) mean += s
        val dc = if (pcm.isEmpty()) 0f else mean.toFloat() / pcm.size
        var loudest = 0.0
        for (at in pcm.indices step part) {
            val end = minOf(at + part, pcm.size)
            if (end - at < part / 2) break
            var sum = 0.0
            for (i in at until end) { val v = (pcm[i] - dc).toDouble(); sum += v * v }
            loudest = maxOf(loudest, Math.sqrt(sum / (end - at)))
        }
        if (loudest < 12) return pcm
        val gain = (3277.0 / loudest).coerceIn(1.0, 12.0).toFloat()
        return ShortArray(pcm.size) { i ->
            val v = (pcm[i] - dc) * gain / 32768f
            val a = Math.abs(v)
            val soft = if (a <= 0.7f) a else 0.7f + 0.3f * Math.tanh(((a - 0.7f) / 0.3f).toDouble()).toFloat()
            ((if (v < 0) -soft else soft) * 32767f).toInt().toShort()
        }
    }

    fun writeWav(pcm: ShortArray, sampleRate: Int, outFile: File) {
        val dataBytes = pcm.size * 2
        val header = ByteBuffer.allocate(44).order(ByteOrder.LITTLE_ENDIAN)
        header.put("RIFF".toByteArray(Charsets.US_ASCII))
        header.putInt(36 + dataBytes)
        header.put("WAVE".toByteArray(Charsets.US_ASCII))
        header.put("fmt ".toByteArray(Charsets.US_ASCII))
        header.putInt(16) // PCM chunk size
        header.putShort(1) // PCM format
        header.putShort(1) // mono
        header.putInt(sampleRate)
        header.putInt(sampleRate * 2) // byte rate
        header.putShort(2) // block align
        header.putShort(16) // bits per sample
        header.put("data".toByteArray(Charsets.US_ASCII))
        header.putInt(dataBytes)

        val pcmBuf = ByteBuffer.allocate(dataBytes).order(ByteOrder.LITTLE_ENDIAN)
        for (s in pcm) pcmBuf.putShort(s)

        outFile.parentFile?.mkdirs()
        FileOutputStream(outFile).use { fos ->
            fos.write(header.array())
            fos.write(pcmBuf.array())
        }
    }
}
