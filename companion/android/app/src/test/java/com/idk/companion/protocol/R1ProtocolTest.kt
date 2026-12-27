package com.idk.companion.protocol

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

class R1ProtocolTest {

    @Test
    fun linkFrameMatchesPythonReferenceByteForByte() {
        val key = Wp2LinkCodec.hexToBytes("00112233445566778899aabbccddeeff")
        val msg = byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'G'.code.toByte(), 0)
        val built = Wp2LinkCodec.buildMsgFrame(msg, key)
        // Exact output of cmf-watch-sdk/src/wp2apps/link.py frame(0xFFFF, 0x90A5, b"\xffR1G\x00", key)
        assertEquals(
            "f50010ffff0001000190a57cf64d7b5411f694ba847a9fa5acfff6",
            Wp2LinkCodec.bytesToHex(built)
        )

        val parser = Wp2LinkCodec.FrameParser()
        val frames = parser.feed(built.copyOfRange(0, 7)) + parser.feed(built.copyOfRange(7, built.size))
        assertEquals(1, frames.size)
        assertEquals(Wp2LinkCodec.SYSTEM, frames[0].c1)
        assertEquals(Wp2LinkCodec.MSG, frames[0].c2)
        val plain = Wp2LinkCodec.decrypt(key, frames[0].body)
        assertArrayEquals(byteArrayOf(0xFF.toByte()) + msg, plain)
    }

    @Test
    fun fnv1aNoteKeyMatchesNotifyC() {
        val wall = 1792251420L
        assertEquals(0x5db4b8c7u, R1Protocol.fnv1aContent("WhatsApp", "On my way"))
        assertEquals(0x37672edbu, R1Protocol.computeNoteKey("WhatsApp", "On my way", wall))
        assertEquals(0xb69ba97au, R1Protocol.fnv1aContent("WhatsApp", "مرحبا عمر"))
        assertEquals(0xdc483f66u, R1Protocol.computeNoteKey("WhatsApp", "مرحبا عمر", wall))
    }

    @Test
    fun r1PayloadsRoundTrip() {
        val r1r = byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'R'.code.toByte(), 0,
            0x78, 0x56, 0x34, 0x12) + "مرحبا".toByteArray(Charsets.UTF_8)
        val parsedR = R1Protocol.parseR1R(r1r)
        assertNotNull(parsedR)
        assertEquals(0x12345678L, parsedR!!.noteKey)
        assertEquals("مرحبا", parsedR.text)

        val ack = R1Protocol.buildR1RAck(0x12345678L, 1)
        assertEquals(8, ack.size)
        assertEquals(1, ack[3].toInt())

        val now = R1Protocol.buildR1MNow(true, "تملي معاك", "عمرو دياب")
        assertTrue(now.size <= R1Protocol.MSG_MAX)
        assertEquals(0x10, now[3].toInt())

        val q = R1Protocol.buildR1MQueueItem(0, 4, "Blinding Lights", "The Weeknd")
        assertTrue(q.size <= R1Protocol.MSG_MAX)
        assertEquals(0x11, q[3].toInt())

        val fav = R1Protocol.buildR1DContact(0, 2, "أحمد", "+201001234567")
        assertTrue(fav.size <= R1Protocol.MSG_MAX)
        assertEquals(0x10, fav[3].toInt())

        val dial = R1Protocol.parseR1D(byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'D'.code.toByte(), 1) + "+201001234567".toByteArray())
        assertEquals(R1Protocol.R1DRequest.Dial("+201001234567"), dial)
        assertEquals(R1Protocol.R1DRequest.SyncFavorites, R1Protocol.parseR1D(byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'D'.code.toByte(), 2)))
    }

    @Test
    fun emojiCleanerMapsCommonEmojis() {
        assertEquals("Hi [heart] :D [ok]", EmojiCleaner.clean("Hi ❤️ 😂 👍"))
    }

    @Test
    fun adpcmDecoderProducesExpectedSampleCountAndRange() {
        val adpcm = byteArrayOf(0x00, 0x12, 0x34, 0x89.toByte())
        val pcm = ImaAdpcmDecoder.decodeToPcm16(adpcm)
        assertEquals(adpcm.size * 2, pcm.size)
        assertTrue(pcm.all { it in Short.MIN_VALUE..Short.MAX_VALUE })
    }
}
