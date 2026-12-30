package com.idk.companion.protocol

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.util.zip.CRC32

/** What the watch asks the phone for: the weather, pictures, the calendar, songs, the faces, the store, a new firmware (core/companion.c). */
class PhoneServicesTest {
    private fun u(b: ByteArray, at: Int) = b[at].toInt() and 0xFF
    private fun u32(b: ByteArray, at: Int) = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN).getInt(at).toLong() and 0xFFFFFFFFL
    private fun kind(b: ByteArray) = String(b, 0, 3, Charsets.US_ASCII)

    // ----- the weather -----

    private fun forecast(): String {
        val from = 1_767_128_400L // 2025-12-30 21:00 UTC: 23:00 in Cairo
        val hours = (0 until 24).joinToString(",") { "${from + it * 3600}" }
        val temps = (0 until 24).joinToString(",") { "${it - 3.4}" }
        val codes = (0 until 24).joinToString(",") { "${if (it < 12) 0 else 61}" }
        return """{"utc_offset_seconds":7200,
            "current":{"time":$from,"temperature_2m":-1.6,"apparent_temperature":-4.2,"relative_humidity_2m":71,"is_day":0,"weather_code":3,"wind_speed_10m":12.6},
            "hourly":{"time":[$hours],"temperature_2m":[$temps],"weather_code":[$codes]},
            "daily":{"time":[1,2,3,4,5,6,7],"temperature_2m_max":[10,11,12,13,14,15,16.5],"temperature_2m_min":[-2,1,2,3,4,5,6],
                "weather_code":[0,1,2,3,45,61,95],"sunrise":[1767156600,2,3,4,5,6,7],"sunset":[1767193500,2,3,4,5,6,7]}}"""
    }

    @Test
    fun weatherGoesAsTheWatchReadsIt() {
        val w = WeatherClient.parse(forecast())!!
        assertEquals(23, w.firstHour)
        val m = R1Protocol.buildR1P(w, "القاهرة")
        assertEquals(3, m.size)
        assertTrue(m.all { it.size <= R1Protocol.MSG_MAX && kind(it) == "R1P" })
        val now = m[0]
        assertEquals(0x10, u(now, 3))
        assertEquals(-2, now[4].toInt())
        assertEquals(3, u(now, 5))
        assertEquals(-4, now[6].toInt())
        assertEquals(71, u(now, 7))
        assertEquals(13, u(now, 8))
        assertEquals(0, u(now, 9))
        assertEquals(23, u(now, 10))
        assertEquals(1767156600L, u32(now, 11))
        assertEquals(1767193500L, u32(now, 15))
        assertEquals("القاهرة", String(now, 19, now.size - 19, Charsets.UTF_8))
        assertEquals(4 + 24 * 2, m[1].size)
        assertEquals(-3, m[1][4].toInt())
        assertEquals(61, u(m[1], 4 + 23 * 2 + 1))
        assertEquals(4 + 7 * 3, m[2].size)
        assertEquals(95, u(m[2], 4 + 6 * 3 + 2))
        assertNull(WeatherClient.parse("<html>"))
        assertNull(WeatherClient.parse("""{"current":{}}"""))
    }

    @Test
    fun weatherAsksForAPlaceToAKilometre() {
        val url = WeatherClient.url(WeatherClient.Place("Cairo", 30.04442, 31.23571))
        assertTrue(url.contains("latitude=30.04&longitude=31.24&"))
        assertTrue(WeatherClient.placesUrl("القاهرة").endsWith("%D8%A7%D9%84%D9%82%D8%A7%D9%87%D8%B1%D8%A9"))
        assertEquals(
            WeatherClient.Place("Cairo", 30.06, 31.25),
            WeatherClient.parsePlace("""{"results":[{"name":"Cairo","latitude":30.06,"longitude":31.25}]}""")
        )
        assertNull(WeatherClient.parsePlace("""{"generationtime_ms":0.5}"""))
    }

    // ----- the camera -----

    @Test
    fun aPictureGoesInPartsThatPutItTogether() {
        val jpeg = ByteArray(700) { (it * 31).toByte() }
        val parts = R1Protocol.buildR1JParts(R1Protocol.PIC_COVER, 0, 9, jpeg)
        assertEquals(6, parts.size)
        val out = ByteArray(700)
        for (m in parts.shuffled()) { // core/companion.c takes them in any order
            assertTrue(m.size <= R1Protocol.MSG_MAX && kind(m) == "R1J")
            assertEquals(listOf(0x10, 2, 0, 9), listOf(u(m, 3), u(m, 4), u(m, 5), u(m, 6)))
            assertEquals(700, u(m, 7) or (u(m, 8) shl 8))
            m.copyOfRange(11, m.size).copyInto(out, u(m, 9) or (u(m, 10) shl 8))
        }
        assertArrayEquals(jpeg, out)
        assertTrue(R1Protocol.buildR1JParts(1, 0, 1, ByteArray(R1Protocol.PIC_MAX + 1)).isEmpty())
        assertEquals(R1Protocol.R1JAsk(3, 7), R1Protocol.parseR1JAsk("R1J".toByteArray() + byteArrayOf(1, 3, 7)))
        assertEquals(R1Protocol.R1JGot(5, 0, true), R1Protocol.parseR1JGot("R1J".toByteArray() + byteArrayOf(0x13, 5, 0, 1)))
        assertNull(R1Protocol.parseR1JAsk("R1J".toByteArray() + byteArrayOf(1, 3)))
    }

    @Test
    fun cameraSaysItsZoomAndALongVideo() {
        val m = R1Protocol.buildR1CState(R1Protocol.CAM_RECORDING, 754, front = true, video = true, lamp = false, zoom10 = 20)
        assertEquals(listOf(0x10, 7, 754 and 0xFF, 3, 20, 754 shr 8), (3..8).map { u(m, it) })
    }

    // ----- the calendar -----

    @Test
    fun anEventFitsAndKeepsItsTimes() {
        val e = R1Protocol.Event(1_767_128_400L, 1_767_132_000L, false, 5, "Team | plan " + "x".repeat(200), "Room")
        val m = R1Protocol.buildR1E(2, 9, e)
        assertTrue(m.size <= R1Protocol.MSG_MAX)
        assertEquals(listOf(0x10, 2, 9), listOf(u(m, 3), u(m, 4), u(m, 5)))
        assertEquals(e.start, u32(m, 6))
        assertEquals(e.end, u32(m, 10))
        assertEquals(5 shl 4, u(m, 14))
        assertFalse(String(m, 15, m.size - 15, Charsets.UTF_8).substringBefore("x").contains("|"))
        assertEquals(0, u(R1Protocol.buildR1E(0, 0, null), 5))
        assertEquals(3, R1Protocol.parseR1E("R1E".toByteArray() + byteArrayOf(1, 3)))
    }

    // ----- songs by words -----

    @Test
    fun songsAreFoundOnce() {
        val json = """{"resultCount":3,"results":[
            {"trackName":"Tamally Maak","artistName":"Amr Diab","artworkUrl100":"https://a.example/x/100x100bb.jpg"},
            {"trackName":"Tamally maak","artistName":"Amr Diab"},{"artistName":"nobody"}]}"""
        val s = MusicSearch.parse(json)!!.single()
        assertEquals("https://a.example/x/260x260bb.jpg", MusicSearch.art(s, 260))
        assertNull(MusicSearch.parse("<html>"))
        assertTrue(MusicSearch.url("عمرو & دياب", "EG", 8).endsWith("&country=EG&term=%D8%B9%D9%85%D8%B1%D9%88+%26+%D8%AF%D9%8A%D8%A7%D8%A8"))
        assertEquals(R1Protocol.R1MCmd(9, 0, "amr diab"), R1Protocol.parseR1M("R1M".toByteArray() + byteArrayOf(9) + "amr diab".toByteArray()))
        assertEquals(0, u(R1Protocol.buildR1MFound(0, 0, "", ""), 5))
        assertTrue(R1Protocol.buildR1MFound(0, 1, "ع".repeat(90), "x").size <= R1Protocol.MSG_MAX)
    }

    // ----- the watch's faces -----

    @Test
    fun facesAreReadOnceTheyAreWhole() {
        fun m(vararg h: Int, said: String) = "R1B".toByteArray() + ByteArray(h.size) { h[it].toByte() } + said.toByteArray()
        val f = Faces()
        assertNull(f.add(m(0x10, 0, 2, 1, 1, 3, 0, 2, 1, 0x88, 0x58, 0xF8, 0x90, 0xCD, 0xFF, said = "md|Modular|Classic,Minute ring,Accent")))
        assertNull(f.add(m(0x11, 0, 0, 0x0C, said = "Left|sys.battery")))
        assertNull(f.add(m(0x10, 1, 2, 2, 0, 0, 0, 0, 0, said = "@dial|Dial|")))
        assertNull(f.add(m(0x12, 0, 2, 0x0C, said = "sys.battery|Battery")))
        val s = f.add(m(0x12, 1, 2, 0x04, said = "sys.date|Date"))!!
        assertEquals(listOf("Modular", "Dial"), s.faces.map { it.name })
        val md = s.faces[0]
        assertTrue(md.worn && !md.app && !md.hidden)
        assertEquals(listOf("Classic", "Minute ring", "Accent"), md.styles)
        assertEquals(listOf(0xFF8858F8.toInt(), 0xFF90CDFF.toInt()), md.colors)
        assertEquals(Faces.Slot("Left", 0x0C, "sys.battery"), md.slots.single())
        assertTrue(s.faces[1].app)
        assertNull(f.add("R1B".toByteArray() + byteArrayOf(0x10, 0)))
        assertEquals("R1B", kind(Faces.ask()))
        val slot = Faces.slot("md", 2, "sys.date")
        assertEquals(6, u(slot, 3)); assertEquals(2, u(slot, 4))
        assertEquals("md|sys.date", String(slot, 5, slot.size - 5))
    }

    @Test
    fun aQuietRecordingIsMadeLouderAndASilentOneLeft() {
        val quiet = ShortArray(16000) { (Math.sin(it * 0.17) * 300).toInt().toShort() }
        val loud = ImaAdpcmDecoder.louder(quiet, 16000)
        assertTrue(loud.maxOf { it.toInt() } in 3000..6000)
        val none = ShortArray(16000) { (it % 3).toShort() }
        assertArrayEquals(none, ImaAdpcmDecoder.louder(none, 16000))
        assertTrue(ImaAdpcmDecoder.louder(ShortArray(16000) { if (it % 2 == 0) 32767 else -32768 }, 16000).all { it.toInt() in -32768..32767 })
    }

    // ----- the store -----

    @Test
    fun storeReadsItsSite() {
        val sha = "ab".repeat(32)
        val json = """{"apps":[
            {"id":"tally","name":"Tally","description":"Counts","author":"IDK","version":"1.2","versionCode":3,"sizeBytes":2049,"kind":"app","url":"/f/tally.wasm","sha256":"$sha",
             "seed":"8AD7A7","icon":"/icons/tally.png","shots":["/shots/tally.webp","/shots/tally-2.webp"],"about":"Taps, counted."},
            {"id":"Bad Id","url":"/x","sha256":"$sha"},
            {"id":"nosum","url":"/x"}]}"""
        val a = StoreSite.parseApps("https://store.example", json).single()
        assertEquals("https://store.example/f/tally.wasm", a.url)
        assertEquals(3L, a.versionCode)
        assertEquals("https://store.example/icons/tally.png", a.icon)
        assertEquals("https://store.example/shots/tally-2.webp", a.shots[1])
        assertEquals("Taps, counted.", a.more)
        assertEquals(0xFF8AD7A7.toInt(), a.seed)
        assertEquals(3, a.sizeKb)
        val fw = StoreSite.parseFirmware(
            "https://store.example",
            """{"latest":{"build":65568,"version":"2.3","notes":"New faces","sizeBytes":18607176,"url":"https://files.example/fw.bin","sha256":"$sha"}}"""
        )!!
        assertEquals(0x10020L, fw.build)
        assertEquals("https://files.example/fw.bin", fw.url)
        assertNull(StoreSite.parseFirmware("https://store.example", """{"latest":null}"""))
        assertNotNull(runCatching { StoreSite.parseApps("https://store.example", "<html>") }.exceptionOrNull() as? Http.SiteException)
    }

    @Test
    fun storeMessagesFit() {
        val long = "ع".repeat(80)
        val item = R1Protocol.buildR1SItem(3, 32, 5, 70_000, "tally", long, long)
        assertTrue(item.size <= R1Protocol.MSG_MAX)
        assertEquals(5, u(item, 6))
        assertEquals(0xFFFF, u(item, 7) or (u(item, 8) shl 8))
        assertTrue(String(item, 9, item.size - 9, Charsets.UTF_8).startsWith("tally|ع"))
        assertEquals("tally|A B|x", String(R1Protocol.buildR1SItem(0, 1, 0, 1, "tally", "A|B", "x"), 9, 11, Charsets.UTF_8))
        assertEquals(9, R1Protocol.buildR1SItem(0, 0, 0, 0, "", "", "").size)
        val up = R1Protocol.buildR1U(R1Protocol.UP_AVAILABLE, 0, "2.3", "one\ntwo|three")
        assertEquals("2.3|one two three", String(up, 6, up.size - 6, Charsets.UTF_8))
        assertEquals(R1Protocol.R1SAsk(""), R1Protocol.parseR1S("R1S".toByteArray() + byteArrayOf(1)))
        assertEquals(R1Protocol.R1SAsk("tally"), R1Protocol.parseR1S("R1S".toByteArray() + byteArrayOf(2) + "tally".toByteArray()))
        assertEquals(R1Protocol.R1SAsk("tally", true), R1Protocol.parseR1S("R1S".toByteArray() + byteArrayOf(3) + "tally".toByteArray()))
        val more = R1Protocol.buildR1SAbout("é".repeat(300), 3)
        assertTrue(more.size > 1 && more.all { it.size <= R1Protocol.MSG_MAX })
        assertEquals(3 shl 4, u(more[0], 5)); assertEquals((3 shl 4) or 1, u(more.last(), 5))
        assertEquals("é".repeat(300), more.joinToString("") { String(it, 6, it.size - 6, Charsets.UTF_8) })
        assertEquals(R1Protocol.R1CCmd(2, 10), R1Protocol.parseR1C("R1C".toByteArray() + byteArrayOf(2, 10)))
        assertEquals(2, R1Protocol.parseR1U("R1U".toByteArray() + byteArrayOf(2)))
    }

    @Test
    fun telemetrySaysTheFirmwareWhenItKnows() {
        val old = ByteArray(15).also { "R1H".toByteArray().copyInto(it); it[3] = 0x12 }
        assertEquals(0L, (R1Protocol.parseR1H(old) as R1Protocol.R1HTelemetry.SystemStats).build)
        val new = old + byteArrayOf(0x20, 0, 1, 0)
        assertEquals(0x10020L, (R1Protocol.parseR1H(new) as R1Protocol.R1HTelemetry.SystemStats).build)
    }

    // ----- a new firmware -----

    private fun sha(vararg p: ByteArray) = MessageDigest.getInstance("SHA-256").also { d -> p.forEach(d::update) }.digest()

    @Test
    fun updaterSessionMakesTheKeysOfBothSides() {
        val secret = ByteArray(16) { it.toByte() }
        val mine = ByteArray(16) { (it + 40).toByte() }
        val its = ByteArray(16) { (it + 90).toByte() }
        val ask = OtaProtocol.pairRequest(mine, secret)
        assertEquals(48, ask.size)
        assertArrayEquals(sha(mine + secret), ask.copyOfRange(16, 48))
        val auth = OtaProtocol.authKey(mine, its + sha(its + secret), secret)!!
        assertArrayEquals(sha(mine + its + secret).copyOf(16), auth)
        assertNull(OtaProtocol.authKey(mine, its + sha(its + mine), secret))
        val nonce = ByteArray(20) { 7 }
        assertArrayEquals(sha(ByteArray(16) { 7 } + auth).copyOf(16), OtaProtocol.sessionKey(nonce, auth))
    }

    @Test
    fun updaterPartsAreFramesInTheClear() {
        assertEquals(OtaProtocol.Want(0x01020304L, 4096), OtaProtocol.parseWant(byteArrayOf(1, 2, 3, 4, 0, 0, 16, 0, 0, 0, 0, 0, 1)))
        assertEquals(19, OtaProtocol.pieces(4096))
        val data = ByteArray(64) { (it * 3).toByte() }
        val f = OtaProtocol.part(19, 19, data)
        assertEquals("f50044ffff001300139042", Wp2LinkCodec.bytesToHex(f.copyOf(11)))
        assertArrayEquals(data, f.copyOfRange(11, 75))
        assertEquals(CRC32().also { it.update(data) }.value, u32(f, 75))
        assertEquals(242, OtaProtocol.MTU_MIN)
    }

    @Test
    fun onlyAWholeImageGoesToTheWatch() {
        val image = ByteArray(5000) { (it * 7).toByte() }
        val b = ByteBuffer.wrap(image).order(ByteOrder.LITTLE_ENDIAN)
        "AOTA".toByteArray().copyInto(image)
        "jx402_01_3089c".toByteArray().copyInto(image, 0x60)
        b.putShort(0x12, 0x400).putInt(0x14, 5000)
        b.putInt(0x18, CRC32().also { it.update(image, 0x400, 5000 - 0x400) }.value.toInt())
        fun head(of: ByteArray) = CRC32().also { it.update(of, 8, 0x400 - 8) }.value.toInt()
        b.putInt(4, head(image))
        fun good(bytes: ByteArray): Boolean {
            val f = File.createTempFile("firmware", ".bin")
            try {
                f.writeBytes(bytes)
                return RandomAccessFile(f, "r").use { OtaProtocol.isImage(it) }
            } finally {
                f.delete()
            }
        }
        assertTrue(good(image))
        assertFalse("cut short", good(image.copyOf(4999)))
        assertFalse("a bit of its data", good(image.copyOf().also { it[4000] = (it[4000] + 1).toByte() }))
        assertFalse("a bit of its header", good(image.copyOf().also { it[0x200] = (it[0x200] + 1).toByte() }))
        val other = image.copyOf().also { "jx402_01_3089d".toByteArray().copyInto(it, 0x60) }
        ByteBuffer.wrap(other).order(ByteOrder.LITTLE_ENDIAN).putInt(4, head(other))
        assertFalse("another watch's", good(other))
        assertFalse(good(ByteArray(100)))
    }

    @Test
    fun claudeUsageForTheWatch() {
        val ours = """{"five_hour":{"used_percentage":42,"resets_at":1000900},"seven_day":{"used_percentage":63.7,"resets_at":1300000},"at":999880}"""
        assertEquals("42 900 63 300000 120", ClaudeUsage.forWatch(ours, 1_000_000))
        // over already: it starts again at nothing; one of them only; a time in words
        assertEquals("0 0 -1 0 0", ClaudeUsage.forWatch("""{"five_hour":{"utilization":80,"resets_at":"1970-01-01T00:00:10Z"}}""", 1_000_000))
        for (bad in listOf("", "[]", "{}", """{"five_hour":null}""")) assertTrue(bad, runCatching { ClaudeUsage.forWatch(bad, 5) }.exceptionOrNull() is ClaudeUsage.NoUsage)
        assertTrue(runCatching { ClaudeUsage.ask("http://plain.example/x") }.exceptionOrNull() is ClaudeUsage.NoUsage)
    }
}
