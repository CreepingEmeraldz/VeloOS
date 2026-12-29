package com.idk.companion.protocol

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.Base64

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
    fun r1hTelemetryParsesAllThreeFrames() {
        val p10 = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
            .put("R1H".toByteArray()).put(0x10).put(82).put(1)
            .putInt(6420).putShort(312).array()
        val t10 = R1Protocol.parseR1H(p10) as R1Protocol.R1HTelemetry.BatteryActivity
        assertEquals(82, t10.batteryPct)
        assertTrue(t10.charging)
        assertEquals(6420L, t10.steps)
        assertEquals(312, t10.kcal)

        val p11 = ByteBuffer.allocate(15).order(ByteOrder.LITTLE_ENDIAN)
            .put("R1H".toByteArray()).put(0x11)
            .putShort(370).put(96).putShort(90).putShort(200).putShort(80).putShort(15).array()
        val t11 = R1Protocol.parseR1H(p11) as R1Protocol.R1HTelemetry.SleepSummary
        assertEquals(370, t11.asleepMin)
        assertEquals(96, t11.efficiencyPct)
        assertEquals(90, t11.deepMin)

        val p12 = ByteBuffer.allocate(15).order(ByteOrder.LITTLE_ENDIAN)
            .put("R1H".toByteArray()).put(0x12)
            .putShort(1900).putShort(3584).putShort(9832).putShort(16384)
            .put(2).put(7).put(72).array()
        val t12 = R1Protocol.parseR1H(p12) as R1Protocol.R1HTelemetry.SystemStats
        assertEquals(1900, t12.heapFreeKb)
        assertEquals(9832, t12.nandFreeKb)
        assertEquals(2, t12.legacyCount)
        assertEquals(7, t12.wasmCount)
        assertEquals(72, t12.hrBpm)
    }

    @Test
    fun r1wWallpaperEncodesAndChunksWithinLimit() {
        val pixels = IntArray(116 * 116) { 0xFF34A853.toInt() }
        val rgb565 = R1Protocol.encodeRgb565(pixels)
        assertEquals(116 * 116 * 2, rgb565.size)
        val begin = R1Protocol.buildR1WBegin(116, 116)
        assertEquals(8, begin.size)
        val chunks = R1Protocol.buildR1WChunks(rgb565)
        assertTrue(chunks.all { it.size <= R1Protocol.MSG_MAX })
        val reassembled = ByteArray(rgb565.size)
        for (pkt in chunks) {
            val off = ByteBuffer.wrap(pkt, 4, 4).order(ByteOrder.LITTLE_ENDIAN).int
            pkt.copyInto(reassembled, off, 8, pkt.size)
        }
        assertArrayEquals(rgb565, reassembled)
    }

    @Test
    fun figLinkBridgeWasmLinesAndAppParserWork() {
        val fake = ByteArray(300) { (it * 7 and 0xFF).toByte() }
        val begin = FigLinkBridge.buildAppBegin(fake.size, FigLinkBridge.crc32Value(fake), 42).toString(Charsets.US_ASCII)
        assertTrue(begin.startsWith("app begin 300 "))
        val lines = FigLinkBridge.buildAppDataLines(fake)
        assertTrue(lines.all { it.size <= R1Protocol.MSG_MAX })
        val out = ByteArray(fake.size)
        val dec = Base64.getDecoder()
        for (line in lines) {
            val parts = line.toString(Charsets.US_ASCII).split(" ")
            val off = parts[2].toInt()
            val bytes = dec.decode(parts[3])
            bytes.copyInto(out, off)
        }
        assertArrayEquals(fake, out)

        val app = FigLinkBridge.parseAppListLine("@APP ai \"AI Helper\" 48120 bytes v1024, running")
        assertNotNull(app)
        assertEquals("ai", app!!.id)
        assertEquals("AI Helper", app.name)
        assertEquals(48120, app.sizeBytes)
        assertEquals(1024L, app.version)
        assertTrue(app.running)
    }

    @Test
    fun r1aChunksRespectUtf8AndLimit() {
        val text = "مرحبا عمر! ".repeat(20)
        val pkts = R1Protocol.buildR1AChunks(7, text)
        assertTrue(pkts.size >= 2)
        assertTrue(pkts.all { it.size <= R1Protocol.MSG_MAX })
        assertTrue((pkts.last()[5].toInt() and 1) == 1)
    }

    @Test
    fun r1fSosParsesFiveBytesAndIgnoresFindPhone() {
        val findPhone = byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'F'.code.toByte(), 1)
        assertEquals(null, R1Protocol.parseR1FSos(findPhone))
        val fall = byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'F'.code.toByte(), 0x10, 0)
        val parsed = R1Protocol.parseR1FSos(fall)
        assertNotNull(parsed)
        assertTrue(parsed!!.isFall)
        val ack = R1Protocol.buildR1FSosAck(2)
        assertEquals(5, ack.size)
        assertEquals(0x10, ack[3].toInt())
        assertEquals(2, ack[4].toInt())
    }

    private fun r1(kind: Char, vararg b: Int) =
        byteArrayOf('R'.code.toByte(), '1'.code.toByte(), kind.code.toByte()) + ByteArray(b.size) { b[it].toByte() }

    @Test
    fun r1nTellsWhichMessageAReplyIsFor() {
        val n = R1Protocol.parseR1N(r1('N', 0x78, 0x56, 0x34, 0xF2) + "Omar".toByteArray() + byteArrayOf(0) + "أهلا".toByteArray())
        assertNotNull(n)
        assertEquals(0xF2345678L, n!!.noteKey)
        assertEquals("Omar", n.title)
        assertEquals("أهلا", n.text)
        assertEquals("", R1Protocol.parseR1N(r1('N', 1, 0, 0, 0) + "Omar".toByteArray())!!.text)
    }

    @Test
    fun longAnswersAreCutBetweenLettersAndPutTogetherAgain() {
        val text = "مرحبا، ده رد طويل من جيميناي. ".repeat(12)
        val parts = R1Protocol.buildR1GAnswer(text)
        assertTrue(parts.size > 2)
        assertTrue(parts.all { it.size <= R1Protocol.MSG_MAX })
        parts.forEachIndexed { i, p ->
            assertEquals(0x21, p[3].toInt())
            assertEquals(i, p[4].toInt())
            assertEquals(if (i == parts.lastIndex) 1 else 0, p[5].toInt())
            assertTrue(!String(p, 6, p.size - 6, Charsets.UTF_8).contains('\uFFFD'))
        }
        assertEquals(text, parts.joinToString("") { String(it, 6, it.size - 6, Charsets.UTF_8) })
        assertEquals(1, R1Protocol.buildR1GHeard("").size)
        assertEquals(1, R1Protocol.buildR1GHeard("").single()[4].toInt())
    }

    @Test
    fun mediaAndCallStatusesHaveTheWatchsLayout() {
        assertArrayEquals(r1('M', 0x13, 0x2C, 0x01, 0xE8, 0x03, 40), R1Protocol.buildR1MProgress(300, 1000, 40))
        assertArrayEquals(r1('M', 0x13, 0, 0, 0xFF, 0xFF, 100), R1Protocol.buildR1MProgress(-5, 90_000, 140))
        assertArrayEquals(r1('M', 0x12, 1), R1Protocol.buildR1MState(1))
        assertArrayEquals(r1('D', 0x11, 2), R1Protocol.buildR1DStatus(2))
        assertArrayEquals(r1('G', 0x2F, 3), R1Protocol.buildR1GError(3))
    }

    private fun part(seq: Int, flags: Int, key: Long = 7L) = R1Protocol.R1VChunk(flags, key, seq, 8000, byteArrayOf(seq.toByte()))

    @Test
    fun aRecordingIsWholeOnlyWithAllItsParts() {
        val c = VoiceClip()
        assertEquals(VoiceClip.State.MORE, c.add(part(0, 1)))
        assertEquals(VoiceClip.State.MORE, c.add(part(1, 0)))
        assertEquals(VoiceClip.State.WHOLE, c.add(part(2, 2)))
        assertArrayEquals(byteArrayOf(0, 1, 2), c.take())

        c.add(part(0, 1))
        assertEquals(VoiceClip.State.PART_MISSING, c.add(part(2, 2))) // 1 never came
        c.add(part(0, 1)) // the watch sends all of it again
        c.add(part(1, 0))
        assertEquals(VoiceClip.State.WHOLE, c.add(part(2, 2)))
        assertArrayEquals(byteArrayOf(0, 1, 2), c.take())

        assertEquals(VoiceClip.State.PART_MISSING, c.add(part(3, 2))) // its start never came
    }

    @Test
    fun aReplyGoesToItsOwnChatOnly() {
        assertEquals(2, NoteMatch.score("Omar", "On my way 🚗", "Omar", "On my way 🚗"))
        assertEquals(2, NoteMatch.score("WhatsApp", "Omar: On my way", "Omar", "On my way"))
        assertEquals(1, NoteMatch.score("Omar", "On my way", "Omar", "Where are you?"))
        assertEquals(0, NoteMatch.score("Omar", "On my way", "Mona", "On my way"))
        assertEquals(2, NoteMatch.score("مجموعة العائ", "الغدا الساعة تلاتة", "مجموعة العائلة", "الغدا الساعة تلاتة النهارده"))
        assertEquals(0, NoteMatch.score("", "", "Omar", "Hi"))
    }

    @Test
    fun frameParserFindsTheNextFrameAfterNoise() {
        val key = Wp2LinkCodec.hexToBytes("00112233445566778899aabbccddeeff")
        val frame = Wp2LinkCodec.buildMsgFrame(r1('G', 0), key)
        val noise = byteArrayOf(0xF5.toByte(), 0x7F, 0x7F, 1, 2, 3, 4, 5, 6, 7, 8, 9) // a length no frame has
        val parser = Wp2LinkCodec.FrameParser()
        val frames = parser.feed(noise + frame)
        assertEquals(1, frames.size)
        assertEquals(Wp2LinkCodec.MSG, frames[0].c2)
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
