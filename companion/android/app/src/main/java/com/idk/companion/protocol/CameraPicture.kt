package com.idk.companion.protocol

import java.nio.ByteBuffer
import kotlin.math.abs
import kotlin.math.min

/**
 * What the phone's camera sees, for the watch (R1C 0x11…0x13): a small square in 4 × 4 blocks of two colours, 6 bytes
 * each, and only the blocks that changed since the last one. The watch's glass is round and shows the middle.
 */
class CameraPicture {
    private var shown: IntArray? = null
    private var number = 0

    /** The watch may not have all of it: the next picture goes whole. */
    fun forget() { shown = null }

    /** The messages that turn what the watch shows into [px] (SIDE × SIDE, 0xRRGGBB); none when nothing moved. */
    fun messages(px: IntArray): List<ByteArray> {
        val was = shown
        val now = was?.copyOf() ?: IntArray(px.size)
        val send = BooleanArray(BLOCKS * BLOCKS) { was == null || moved(px, was, it) }
        if (send.none { it }) return emptyList()
        number = (number + 1) and 0xFF
        val out = ArrayList<ByteArray>()
        out.add(byteArrayOf(R, ONE, C, 0x11, number.toByte(), BLOCKS.toByte(), BLOCKS.toByte()))
        var at = 0
        while (at < send.size) {
            if (!send[at]) { at++; continue }
            var end = at + 1 // up to the last one that changed: two or three that didn't cost less than a new message
            for (i in at + 1 until min(at + PER_MESSAGE, send.size)) if (send[i] && i - end < 3) end = i + 1
            val m = ByteArray(7 + 6 * (end - at))
            m[0] = R; m[1] = ONE; m[2] = C; m[3] = 0x12; m[4] = number.toByte()
            m[5] = at.toByte(); m[6] = (at shr 8).toByte()
            for (i in at until end) {
                encode(px, i, m, 7 + 6 * (i - at))
                each(i) { p, _ -> now[p] = px[p] }
            }
            out.add(m)
            at = end
        }
        out.add(byteArrayOf(R, ONE, C, 0x13, number.toByte()))
        shown = now
        return out
    }

    companion object {
        const val SIDE = 96
        const val BLOCKS = SIDE / 4
        private const val PER_MESSAGE = 20 // 7 + 6 × 20 of 128 bytes
        private const val NOISE = 6 // a sensor's grain, in 255ths
        private const val R: Byte = 0x52
        private const val ONE: Byte = 0x31
        private const val C: Byte = 0x43

        private inline fun each(block: Int, f: (px: Int, bit: Int) -> Unit) {
            val x = block % BLOCKS * 4
            val y = block / BLOCKS * 4
            for (i in 0 until 16) f((y + (i shr 2)) * SIDE + x + (i and 3), i)
        }

        private fun luma(c: Int): Int = (((c shr 16) and 255) * 77 + ((c shr 8) and 255) * 150 + (c and 255) * 29) shr 8

        private fun moved(px: IntArray, was: IntArray, block: Int): Boolean {
            var sum = 0
            each(block) { p, _ -> sum += abs(luma(px[p]) - luma(was[p])) }
            return sum > NOISE * 16
        }

        /** Its darker and its lighter pixels, each as their middle colour (RGB565), and a bit for each pixel. */
        internal fun encode(px: IntArray, block: Int, out: ByteArray, at: Int) {
            var mid = 0
            each(block) { p, _ -> mid += luma(px[p]) }
            mid /= 16
            val sum = Array(2) { IntArray(4) }
            var bits = 0
            each(block) { p, i ->
                val c = px[p]
                val hi = if (luma(c) > mid) 1 else 0
                bits = bits or (hi shl i)
                sum[hi][0] += (c shr 16) and 255; sum[hi][1] += (c shr 8) and 255; sum[hi][2] += c and 255; sum[hi][3]++
            }
            for (k in 0..1) {
                val s = sum[if (sum[k][3] == 0) 1 - k else k]
                val v = ((s[0] / s[3]) shr 3 shl 11) or ((s[1] / s[3]) shr 2 shl 5) or ((s[2] / s[3]) shr 3)
                out[at + 2 * k] = v.toByte(); out[at + 2 * k + 1] = (v shr 8).toByte()
            }
            out[at + 4] = bits.toByte(); out[at + 5] = (bits shr 8).toByte()
        }

        /**
         * The middle of a camera's picture (RGBA, [stride] bytes a row), upright and small. [turn]: how far clockwise it has
         * to be turned; [mirror]: the front camera, shown as a mirror shows it.
         */
        fun square(rgba: ByteBuffer, w: Int, h: Int, stride: Int, turn: Int, mirror: Boolean): IntArray {
            val s = min(w, h)
            val x0 = (w - s) / 2
            val y0 = (h - s) / 2
            val last = SIDE - 1
            return IntArray(SIDE * SIDE) { at ->
                val v = at / SIDE
                val u = if (mirror) last - at % SIDE else at % SIDE
                val i = when (turn) { 90 -> v; 180 -> last - u; 270 -> last - v; else -> u }
                val j = when (turn) { 90 -> last - u; 180 -> last - v; 270 -> u; else -> v }
                var r = 0; var g = 0; var b = 0
                for (dy in 0..2) for (dx in 0..2) { // nine points of its cell: less grain
                    val x = x0 + (i * 6 + 2 * dx + 1) * s / (SIDE * 6)
                    val y = y0 + (j * 6 + 2 * dy + 1) * s / (SIDE * 6)
                    val p = y * stride + x * 4
                    r += rgba.get(p).toInt() and 255; g += rgba.get(p + 1).toInt() and 255; b += rgba.get(p + 2).toInt() and 255
                }
                ((r / 9) shl 16) or ((g / 9) shl 8) or (b / 9)
            }
        }
    }
}
