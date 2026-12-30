package com.idk.companion.service

import android.content.Context
import android.graphics.Bitmap
import android.net.ConnectivityManager
import android.os.SystemClock
import com.idk.companion.protocol.Http
import com.idk.companion.protocol.OtaProtocol
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.StoreSite
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.sync.Mutex
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.net.MalformedURLException
import java.util.Calendar

/** The store between its site and the watch: its list and its apps (R1S), and the watch's firmware (R1U). */
class StoreBridge(private val svc: BleWatchService) {
    /** What the Store tab and the watch show of a new firmware; state: R1Protocol.UP_…, 0 before the site was asked. */
    data class Update(val state: Int = 0, val pct: Int = 0, val why: Int = 0, val firmware: StoreSite.Firmware? = null)

    private val busy = Mutex() // one thing of the store's at a time
    @Volatile private var apps: List<StoreSite.App> = emptyList()
    @Volatile private var shown: List<StoreSite.App> = emptyList() // the watch's list, in its order
    @Volatile private var asked: StoreSite.App? = null // the one whose page the watch shows
    private var checkedAt = 0L

    // ----- the watch's Store app -----

    suspend fun list() {
        val all = try {
            catalog(svc)
        } catch (e: IOException) {
            PacketLogBus.log("STORE", "${e.message}")
            svc.sendR1(R1Protocol.buildR1SError(why(e)))
            return
        }
        apps = all
        if (all.isEmpty()) { svc.sendR1(R1Protocol.buildR1SItem(0, 0, 0, 0, "", "", "")); return }
        val has = PacketLogBus.installedApps.value.associateBy { it.id }
        fun flags(a: StoreSite.App): Int {
            val mine = has[a.id]
            return (if (mine != null) 1 else 0) or (if (mine != null && mine.version < a.versionCode) 2 else 0) or
                (if (a.isFace) 4 else 0) or (if (a.isGame) 8 else 0)
        }
        val list = all.sortedByDescending { flags(it) and 2 }.take(WATCH_LIST)
        shown = list
        list.forEachIndexed { i, a ->
            if (!svc.sendR1(R1Protocol.buildR1SItem(i, list.size, flags(a), a.sizeKb, a.id, a.name, a.about.take(56)))) return
        }
    }

    private fun find(id: String) = apps.firstOrNull { it.id == id } ?: runCatching { catalog(svc) }.getOrNull()?.firstOrNull { it.id == id }

    /** An app's page: more about it, and how many pictures there are. */
    suspend fun about(id: String) {
        val app = find(id)
        asked = app
        val text = app?.let { it.more.ifBlank { it.about } }.orEmpty().ifBlank { " " }
        for (m in R1Protocol.buildR1SAbout(text, app?.shots?.size ?: 0)) if (!svc.sendR1(m)) return
    }

    /** Off the main thread: pictures of the list's i-th app, and of the page. */
    fun icon(i: Int): Bitmap? = shown.getOrNull(i)?.icon?.let(Pictures::load)
    fun shot(i: Int): Bitmap? = asked?.shots?.getOrNull(i)?.let(Pictures::load)

    suspend fun install(id: String) {
        val app = find(id)
        if (app == null) { svc.sendR1(R1Protocol.buildR1SNotInstalled(R1Protocol.WHY_SITE)); return }
        val why = put(app) { svc.sendR1(R1Protocol.buildR1SGoing(it)) }
        svc.sendR1(if (why == null) R1Protocol.buildR1SInstalled() else R1Protocol.buildR1SNotInstalled(why))
    }

    /** From the site to the watch. null: it's there; else a WHY_…. */
    suspend fun put(app: StoreSite.App, onProgress: suspend (Int) -> Unit = {}): Int? {
        onProgress(0)
        val bytes = try {
            StoreSite.fetch(app)
        } catch (e: IOException) {
            PacketLogBus.log("STORE", "${app.id}: ${e.message}")
            return why(e)
        }
        val said = svc.installWasm(bytes, app.versionCode.toInt(), onProgress) ?: return null
        return if (ROOM.containsMatchIn(said)) R1Protocol.WHY_NO_ROOM else R1Protocol.WHY_REFUSED
    }

    // ----- a new firmware -----

    private fun build() = PacketLogBus.telemetry.value.build
    private fun file() = File(svc.cacheDir, "firmware.bin")

    /** Is there one? The watch and the Store tab are told. */
    suspend fun check() = if (busy.isLocked) show(update.value) else look()

    private suspend fun look() {
        val fw = try {
            StoreSite.firmware(url(svc))
        } catch (e: IOException) {
            PacketLogBus.log("STORE", "firmware: ${e.message}")
            if (update.value.firmware == null) show(Update(R1Protocol.UP_FAILED, why = why(e)))
            else show(update.value) // (what was known still is)
            return
        }
        checkedAt = SystemClock.elapsedRealtime()
        show(
            when {
                fw == null || fw.build <= build() -> Update(R1Protocol.UP_NONE)
                ready(fw) -> Update(R1Protocol.UP_READY, firmware = fw)
                else -> Update(R1Protocol.UP_AVAILABLE, firmware = fw)
            }
        )
    }

    private suspend fun show(u: Update) {
        update.value = u
        svc.sendR1(R1Protocol.buildR1U(u.state, if (u.state == R1Protocol.UP_FAILED) u.why else u.pct, u.firmware?.version.orEmpty(), u.firmware?.notes.orEmpty()))
    }

    private fun ready(fw: StoreSite.Firmware): Boolean =
        file().let { it.exists() && it.length() == fw.sizeBytes && StoreSite.sha256(it) == fw.sha256 }

    /** On this phone, whole and right. */
    private suspend fun download(fw: StoreSite.Firmware): Boolean {
        if (ready(fw)) return true
        show(Update(R1Protocol.UP_FETCHING, 0, firmware = fw))
        var pct = 0
        try {
            StoreSite.fetch(fw, file()) { now ->
                if (now >= pct + 5) { pct = now; update.value = Update(R1Protocol.UP_FETCHING, now.coerceAtMost(100), firmware = fw) }
            }
        } catch (e: IOException) {
            PacketLogBus.log("STORE", "firmware: ${e.message}")
            show(Update(R1Protocol.UP_FAILED, why = why(e), firmware = fw))
            return false
        }
        val good = RandomAccessFile(file(), "r").use { OtaProtocol.isImage(it) }
        if (!good) {
            PacketLogBus.log("STORE", "firmware: not an image the watch can take")
            file().delete()
            show(Update(R1Protocol.UP_FAILED, why = R1Protocol.WHY_SITE, firmware = fw))
        }
        return good
    }

    /** The user said so, here or on the watch; [alone]: nobody did, so only what is surely fine. */
    suspend fun installFirmware(alone: Boolean = false) {
        if (!busy.tryLock()) return
        try {
            if (update.value.firmware == null) look()
            val fw = update.value.firmware ?: return
            if (!download(fw)) return
            svc.requestTelemetry()
            delay(1_500) // (its answer)
            val t = PacketLogBus.telemetry.value
            if (t.batteryPct < (if (t.charging) 20 else 40)) {
                show(if (alone) Update(R1Protocol.UP_READY, firmware = fw) else Update(R1Protocol.UP_FAILED, why = R1Protocol.WHY_BATTERY, firmware = fw))
                return
            }
            if (alone) prefs(svc).edit().putLong(KEY_TRIED, fw.build).apply()
            show(Update(R1Protocol.UP_INSTALLING, 0, firmware = fw))
            val failed = RandomAccessFile(file(), "r").use { image ->
                svc.installFirmware(image) { update.value = Update(R1Protocol.UP_INSTALLING, it, firmware = fw) }
            }
            if (failed == null) {
                PacketLogBus.log("STORE", "Firmware ${fw.version} is on the watch, which restarts")
                file().delete()
                update.value = Update(R1Protocol.UP_INSTALLING, 100, firmware = fw)
            } else {
                PacketLogBus.log("STORE", "Firmware not installed: $failed")
                show(Update(R1Protocol.UP_FAILED, why = R1Protocol.WHY_REFUSED, firmware = fw))
            }
        } finally {
            busy.unlock()
        }
    }

    // ----- by itself -----

    /** Connected, and every quarter of an hour after: twice a day the site is asked; what the user allowed goes in. */
    suspend fun tick() {
        if (url(svc).isBlank()) return
        if (update.value.state == R1Protocol.UP_INSTALLING && !busy.isLocked) checkedAt = 0L // it's back from the restart
        if (checkedAt == 0L || SystemClock.elapsedRealtime() - checkedAt > EVERY_MS) {
            check()
            if (checkedAt == 0L) return // the site didn't answer
            if (autoApps(svc)) updateApps()
        }
        val u = update.value
        val fw = u.firmware ?: return
        if (u.state == R1Protocol.UP_AVAILABLE && unmetered()) {
            if (busy.tryLock()) try { if (download(fw)) show(Update(R1Protocol.UP_READY, firmware = fw)) } finally { busy.unlock() }
        }
        if (update.value.state != R1Protocol.UP_READY || !autoFirmware(svc) || build() == 0L) return
        if (prefs(svc).getLong(KEY_TRIED, 0) == fw.build) return // once by itself; again only when the user says so
        val hour = Calendar.getInstance().get(Calendar.HOUR_OF_DAY)
        if (hour !in NIGHT) return
        svc.requestTelemetry()
        delay(1_500)
        if (PacketLogBus.telemetry.value.charging) installFirmware(alone = true)
    }

    private suspend fun updateApps() {
        val all = runCatching { catalog(svc) }.getOrNull() ?: return
        apps = all
        for (mine in PacketLogBus.installedApps.value) {
            val a = all.firstOrNull { it.id == mine.id && it.versionCode > mine.version } ?: continue
            if (mine.running) continue // (it is on the watch's screen now)
            PacketLogBus.log("STORE", "${a.name}: ${if (put(a) == null) "updated to ${a.version}" else "not updated"}")
        }
    }

    private fun unmetered(): Boolean = svc.getSystemService(ConnectivityManager::class.java)?.isActiveNetworkMetered == false

    companion object {
        private const val EVERY_MS = 12 * 3600_000L
        private const val WATCH_LIST = 32 // core/companion.h CP_STORE_MAX
        private const val KEY_TRIED = "firmware_tried"
        private const val KEY_AUTO_APPS = "store_auto_apps"
        private const val KEY_AUTO_FIRMWARE = "store_auto_firmware"
        private val NIGHT = 1..5
        private val ROOM = Regex("remove one first|no more apps|no memory|flash|storage")

        val update = MutableStateFlow(Update())

        private fun prefs(ctx: Context) = ctx.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)
        fun url(ctx: Context): String =
            prefs(ctx).getString(BleWatchService.KEY_STORE_URL, "").orEmpty().trim().trimEnd('/').ifBlank { StoreSite.DEFAULT_URL }
        fun autoApps(ctx: Context): Boolean = prefs(ctx).getBoolean(KEY_AUTO_APPS, true)
        fun setAutoApps(ctx: Context, on: Boolean) = prefs(ctx).edit().putBoolean(KEY_AUTO_APPS, on).apply()
        fun autoFirmware(ctx: Context): Boolean = prefs(ctx).getBoolean(KEY_AUTO_FIRMWARE, false)
        fun setAutoFirmware(ctx: Context, on: Boolean) = prefs(ctx).edit().putBoolean(KEY_AUTO_FIRMWARE, on).apply()

        /** Off the main thread; an IOException: no internet, or not the store's site (Http.SiteException). */
        fun catalog(ctx: Context): List<StoreSite.App> {
            val base = url(ctx)
            if (base.isBlank()) throw Http.SiteException("no store address yet: write it in the System tab")
            return StoreSite.apps(base)
        }

        fun why(e: IOException): Int =
            if (e is Http.SiteException || e is MalformedURLException) R1Protocol.WHY_SITE else R1Protocol.WHY_NO_INTERNET

        fun words(why: Int): String = when (why) {
            R1Protocol.WHY_NO_INTERNET -> "This phone has no internet."
            R1Protocol.WHY_SITE -> "The store's site didn't answer as it should."
            R1Protocol.WHY_NO_ROOM -> "The watch has no room for it: remove an app first."
            R1Protocol.WHY_BATTERY -> "Charge the watch first: at least 40%, or 20% on its charger."
            else -> "The watch didn't take it: see the log in the System tab."
        }
    }
}
