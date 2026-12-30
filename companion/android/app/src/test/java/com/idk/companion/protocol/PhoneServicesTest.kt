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

/** What the watch asks the phone for: the weather, the camera's picture, the store, a new firmware (core/companion.c). */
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

    /** The watch's side (core/companion.c on_camera): what the messages make of what it shows. */
    private fun show(messages: List<ByteArray>, glass: IntArray) {
        fun px(v: Int): Int = ((v shr 11 and 31) shl 19) or ((v shr 5 and 63) shl 10) or ((v and 31) shl 3)
        for (m in messages) {
            assertTrue(m.size <= R1Protocol.MSG_MAX && kind(m) == "R1C")
            if (u(m, 3) != 0x12) continue
            val first = u(m, 5) or (u(m, 6) shl 8)
            for (n in 0 until (m.size - 7) / 6) {
                val at = 7 + 6 * n
                val lo = u(m, at) or (u(m, at + 1) shl 8)
                val hi = u(m, at + 2) or (u(m, at + 3) shl 8)
                val bits = u(m, at + 4) or (u(m, at + 5) shl 8)
                val x = (first + n) % 24 * 4
                val y = (first + n) / 24 * 4
                for (i in 0 until 16) glass[(y + i / 4) * 96 + x + i % 4] = px(if (bits shr i and 1 == 1) hi else lo)
            }
        }
    }

    @Test
    fun cameraSendsAPictureOnceAndThenWhatMoved() {
        val px = IntArray(96 * 96) { if (it % 96 < 50) 0xF8FCF8 else 0x080408 }
        val glass = IntArray(96 * 96)
        val p = CameraPicture()
        val whole = p.messages(px)
        assertEquals(1 + 29 + 1, whole.size) // 576 blocks, 20 in a message
        assertArrayEquals(byteArrayOf(24, 24), whole[0].copyOfRange(5, 7))
        show(whole, glass)
        assertArrayEquals(px, glass)

        assertTrue(p.messages(px.copyOf()).isEmpty())
        assertTrue("a sensor's grain isn't a picture", p.messages(IntArray(px.size) { px[it] xor 0x030303 }).isEmpty())

        val next = px.copyOf()
        for (y in 40 until 44) for (x in 0 until 4) next[y * 96 + x] = 0
        val some = p.messages(next)
        assertEquals(3, some.size)
        assertEquals(7 + 6, some[1].size)
        show(some, glass)
        assertArrayEquals(next, glass)
        p.forget()
        assertEquals(31, p.messages(next).size)
    }

    @Test
    fun cameraPictureStandsUpright() {
        // 192 × 96, the left third red, then green over blue; 8 bytes of padding a row
        val w = 192
        val h = 96
        val stride = w * 4 + 8
        val b = ByteBuffer.allocate(stride * h)
        for (y in 0 until h) for (x in 0 until w) {
            val c = if (x < 72) 0 else if (y < h / 2) 1 else 2
            b.put(y * stride + x * 4 + c, 255.toByte())
        }
        fun at(p: IntArray, x: Int, y: Int) = p[y * 96 + x]
        val red = 0xFF0000; val green = 0x00FF00; val blue = 0x0000FF
        val same = CameraPicture.square(b, w, h, stride, 0, false)
        assertEquals(red, at(same, 5, 50)); assertEquals(green, at(same, 90, 5)); assertEquals(blue, at(same, 90, 90))
        val mirror = CameraPicture.square(b, w, h, stride, 0, true)
        assertEquals(red, at(mirror, 90, 50)); assertEquals(green, at(mirror, 5, 5))
        val right = CameraPicture.square(b, w, h, stride, 90, false) // turned clockwise: its left is now its top
        assertEquals(red, at(right, 50, 5)); assertEquals(green, at(right, 90, 90)); assertEquals(blue, at(right, 5, 90))
        val left = CameraPicture.square(b, w, h, stride, 270, false)
        assertEquals(red, at(left, 50, 90)); assertEquals(green, at(left, 5, 5)); assertEquals(blue, at(left, 90, 5))
        val over = CameraPicture.square(b, w, h, stride, 180, false)
        assertEquals(red, at(over, 90, 50)); assertEquals(green, at(over, 5, 90))
    }

    // ----- the store -----

    @Test
    fun storeReadsItsSite() {
        val sha = "ab".repeat(32)
        val json = """{"apps":[
            {"id":"tally","name":"Tally","description":"Counts","author":"IDK","version":"1.2","versionCode":3,"sizeBytes":2049,"kind":"app","url":"/f/tally.wasm","sha256":"$sha"},
            {"id":"Bad Id","url":"/x","sha256":"$sha"},
            {"id":"nosum","url":"/x"}]}"""
        val a = StoreSite.parseApps("https://store.example", json).single()
        assertEquals("https://store.example/f/tally.wasm", a.url)
        assertEquals(3L, a.versionCode)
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
        assertEquals("", R1Protocol.parseR1S("R1S".toByteArray() + byteArrayOf(1)))
        assertEquals("tally", R1Protocol.parseR1S("R1S".toByteArray() + byteArrayOf(2) + "tally".toByteArray()))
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
}
