package com.idk.companion.service

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import com.idk.companion.protocol.Http
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.StoreSite
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.io.ByteArrayOutputStream
import java.io.IOException

/** The pictures the watch asks for (R1J): covers, icons, screenshots. One at a time, in the order it asks. */
class Pictures(private val svc: BleWatchService) {
    private val one = Mutex()
    private var number = 0

    suspend fun answer(ask: R1Protocol.R1JAsk) = one.withLock {
        val jpeg = try {
            when (ask.kind) {
                R1Protocol.PIC_COVER -> MediaBridge.cover()?.let { jpeg(it, 200, 14 * 1024) }
                R1Protocol.PIC_QUEUE -> MediaBridge.queueCover(svc, ask.id)?.let { jpeg(it, 64, 4 * 1024) }
                R1Protocol.PIC_FOUND -> MediaBridge.foundCover(ask.id)?.let { jpeg(it, 64, 4 * 1024) }
                R1Protocol.PIC_ICON -> svc.store.icon(ask.id)?.let { jpeg(it, 72, 5 * 1024) }
                R1Protocol.PIC_SHOT -> svc.store.shot(ask.id)?.let { jpeg(it, 260, 16 * 1024) }
                else -> null
            }
        } catch (e: IOException) {
            null
        } catch (e: RuntimeException) { // (a player's picture can be anything)
            PacketLogBus.log("PICTURE", "${e.javaClass.simpleName}: ${e.message}")
            null
        }
        if (jpeg == null || !send(ask.kind, ask.id, jpeg)) svc.sendR1(R1Protocol.buildR1JNone(ask.kind, ask.id))
    }

    suspend fun send(kind: Int, id: Int, jpeg: ByteArray): Boolean {
        number = (number + 1) and 0xFF
        return svc.sendParts(R1Protocol.buildR1JParts(kind, id, number, jpeg))
    }

    companion object {
        private const val KEEP = 40
        private val kept = object : LinkedHashMap<String, Bitmap>(16, 0.75f, true) {
            override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, Bitmap>?) = size > KEEP
        }

        fun has(url: String): Bitmap? = synchronized(kept) { kept[url] }

        /** Off the main thread; the last few are kept. null: not a picture. */
        fun load(url: String): Bitmap? {
            if (!url.startsWith("https://")) return null
            synchronized(kept) { kept[url] }?.let { return it }
            val b = Http.get(url, 4L * 1024 * 1024)
            return decode(b, 600)?.also { synchronized(kept) { kept[url] = it } }
        }

        fun decode(b: ByteArray, side: Int): Bitmap? {
            val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(b, 0, b.size, o)
            o.inSampleSize = 1
            while (minOf(o.outWidth, o.outHeight) / o.inSampleSize > side * 2) o.inSampleSize *= 2
            o.inJustDecodeBounds = false
            return BitmapFactory.decodeByteArray(b, 0, b.size, o)
        }

        /** Its middle square, [side] wide, on black (JPEG has no holes), in at most [max] bytes. */
        fun jpeg(from: Bitmap, side: Int, max: Int, best: Int = 82): ByteArray? {
            // (a bitmap that lives in the graphics memory can't be drawn here)
            val src = if (from.config == Bitmap.Config.HARDWARE) from.copy(Bitmap.Config.ARGB_8888, false) ?: return null else from
            val s = minOf(src.width, src.height)
            if (s < 1) return null
            var half: Bitmap = src // halved until it is near: one big step would leave it jagged
            var cut = Rect((src.width - s) / 2, (src.height - s) / 2, (src.width + s) / 2, (src.height + s) / 2)
            while (cut.width() >= side * 4) {
                val w = cut.width() / 2
                half = Bitmap.createBitmap(w, w, Bitmap.Config.ARGB_8888).also { Canvas(it).drawBitmap(half, cut, Rect(0, 0, w, w), SMOOTH) }
                cut = Rect(0, 0, w, w)
            }
            val out = Bitmap.createBitmap(side, side, Bitmap.Config.ARGB_8888)
            Canvas(out).apply { drawColor(Color.BLACK); drawBitmap(half, cut, Rect(0, 0, side, side), SMOOTH) }
            return small(out, max, best).also { out.recycle() }
        }

        /** As good as fits. */
        fun small(b: Bitmap, max: Int, best: Int): ByteArray? {
            var q = best
            while (q >= 20) {
                val o = ByteArrayOutputStream()
                if (!b.compress(Bitmap.CompressFormat.JPEG, q, o)) return null
                if (o.size() <= max) return o.toByteArray()
                q -= 12
            }
            return null
        }

        private val SMOOTH = Paint(Paint.FILTER_BITMAP_FLAG or Paint.ANTI_ALIAS_FLAG)
    }
}
