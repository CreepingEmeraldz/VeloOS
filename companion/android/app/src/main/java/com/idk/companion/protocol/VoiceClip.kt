package com.idk.companion.protocol

import java.io.ByteArrayOutputStream

/** One recording from the watch, put together from its R1V parts. Says when it is whole, or that a part is missing. */
class VoiceClip {
    enum class State { MORE, WHOLE, PART_MISSING }

    var noteKey = 0L
        private set
    var rate = 8000
        private set
    private var next = 0
    private var lost = true
    private val buf = ByteArrayOutputStream()

    fun add(part: R1Protocol.R1VChunk): State {
        if (part.isStart) {
            buf.reset()
            noteKey = part.noteKey
            rate = part.rate.takeIf { it in 4000..48000 } ?: 8000
            next = 0
            lost = false
        }
        if (part.noteKey != noteKey || part.seq != next) lost = true
        next = part.seq + 1
        if (!lost && buf.size() < MAX_BYTES) buf.write(part.adpcm)
        return if (!part.isEnd) State.MORE else if (lost) State.PART_MISSING else State.WHOLE
    }

    /** The recording's IMA ADPCM; the clip is empty after it. */
    fun take(): ByteArray = buf.toByteArray().also {
        buf.reset()
        lost = true
    }

    private companion object {
        const val MAX_BYTES = 256 * 1024 // a minute: the watch records 20 s
    }
}
