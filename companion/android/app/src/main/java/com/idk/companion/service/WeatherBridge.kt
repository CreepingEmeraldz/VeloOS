package com.idk.companion.service

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.pm.PackageManager
import android.location.Geocoder
import android.location.Location
import android.location.LocationManager
import android.os.SystemClock
import androidx.core.content.ContextCompat
import com.idk.companion.protocol.Http
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.WeatherClient
import java.util.Locale

/**
 * The weather for the watch (R1P). Where: the city written in the System tab, else where the phone was when this app was
 * last open; the service never looks for the phone in the background. Android's place is rounded to about a kilometre
 * before anybody is asked about it.
 */
class WeatherBridge(private val svc: BleWatchService) {
    private var sentAt = 0L

    /** The watch asked, or an hour went by. */
    suspend fun send() {
        val place = place(svc) ?: return tell(R1Protocol.buildR1PError(5), "no place yet: open the System tab")
        val w = try {
            WeatherClient.parse(String(Http.get(WeatherClient.url(place), 256 * 1024), Charsets.UTF_8))
        } catch (e: Http.SiteException) {
            return tell(R1Protocol.buildR1PError(2), e.message.orEmpty())
        } catch (e: java.io.IOException) {
            return tell(R1Protocol.buildR1PError(1), "no internet")
        } ?: return tell(R1Protocol.buildR1PError(2), "an answer it can't read")
        if (R1Protocol.buildR1P(w, place.name).all { svc.sendR1(it) }) {
            sentAt = SystemClock.elapsedRealtime()
            PacketLogBus.log("WEATHER", "Sent to the watch")
        }
    }

    /** Fresh for the faces and tiles that show it. */
    suspend fun keepFresh() {
        if (place(svc) != null && (sentAt == 0L || SystemClock.elapsedRealtime() - sentAt > EVERY_MS)) send()
    }

    private suspend fun tell(m: ByteArray, why: String) {
        PacketLogBus.log("WEATHER", why)
        svc.sendR1(m)
    }

    companion object {
        private const val EVERY_MS = 55 * 60_000L
        private const val KEY_CITY = "weather_city" // what the user wrote; blank: the phone's place
        private const val KEY_NAME = "weather_place"
        private const val KEY_LAT = "weather_lat"
        private const val KEY_LON = "weather_lon"

        private fun prefs(ctx: Context) = ctx.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)

        fun city(ctx: Context): String = prefs(ctx).getString(KEY_CITY, "").orEmpty()

        fun place(ctx: Context): WeatherClient.Place? {
            val p = prefs(ctx)
            val lat = p.getString(KEY_LAT, null)?.toDoubleOrNull() ?: return null
            val lon = p.getString(KEY_LON, null)?.toDoubleOrNull() ?: return null
            return WeatherClient.Place(p.getString(KEY_NAME, "").orEmpty(), lat, lon)
        }

        private fun keep(ctx: Context, city: String, at: WeatherClient.Place) = prefs(ctx).edit()
            .putString(KEY_CITY, city).putString(KEY_NAME, at.name)
            .putString(KEY_LAT, "%.2f".format(Locale.US, at.lat)).putString(KEY_LON, "%.2f".format(Locale.US, at.lon)).apply()

        /** Off the main thread. False: no such city, or no internet. */
        fun setCity(ctx: Context, name: String): Boolean {
            val found = runCatching {
                WeatherClient.parsePlace(String(Http.get(WeatherClient.placesUrl(name), 64 * 1024), Charsets.UTF_8))
            }.getOrNull() ?: return false
            keep(ctx, name, found)
            return true
        }

        fun mayLocate(ctx: Context): Boolean =
            ContextCompat.checkSelfPermission(ctx, Manifest.permission.ACCESS_COARSE_LOCATION) == PackageManager.PERMISSION_GRANTED

        /**
         * Off the main thread, with the app open: where Android last knew the phone to be. [forget]: the city the user
         * wrote goes. True: there is a place.
         */
        @SuppressLint("MissingPermission")
        fun locate(ctx: Context, forget: Boolean = false): Boolean {
            if (!forget && city(ctx).isNotBlank()) return true
            if (!mayLocate(ctx)) return false
            val lm = ctx.getSystemService(LocationManager::class.java) ?: return false
            val at: Location = lm.getProviders(true).mapNotNull { runCatching { lm.getLastKnownLocation(it) }.getOrNull() }
                .maxByOrNull { it.time } ?: return false
            val lat = Math.round(at.latitude * 100) / 100.0
            val lon = Math.round(at.longitude * 100) / 100.0
            val was = place(ctx)
            if (city(ctx).isBlank() && was != null && was.lat == lat && was.lon == lon && was.name.isNotBlank()) return true
            @Suppress("DEPRECATION")
            val a = runCatching { Geocoder(ctx).getFromLocation(lat, lon, 1) }.getOrNull()?.firstOrNull()
            val name = a?.locality ?: a?.subAdminArea ?: a?.adminArea ?: "Here"
            keep(ctx, "", WeatherClient.Place(name, lat, lon))
            return true
        }
    }
}
