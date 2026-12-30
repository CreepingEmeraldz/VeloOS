package com.idk.companion.protocol

import org.json.JSONArray
import org.json.JSONObject
import java.net.URLEncoder
import java.util.Locale
import kotlin.math.roundToInt

/** Open-Meteo (open-meteo.com): no key and no account; it is told a place, to about a kilometre, and nothing else. */
object WeatherClient {
    const val HOURS = 24
    const val DAYS = 7

    data class Place(val name: String, val lat: Double, val lon: Double)
    data class Hour(val tempC: Int, val code: Int)
    data class Day(val loC: Int, val hiC: Int, val code: Int)

    /** code: WMO's weather codes. firstHour: the hour of day hours[0] is. sunrise, sunset: today's, UTC seconds. */
    data class Weather(
        val tempC: Int, val code: Int, val feelsC: Int, val humidity: Int, val windKmh: Int, val day: Boolean,
        val firstHour: Int, val sunrise: Long, val sunset: Long, val hours: List<Hour>, val days: List<Day>
    )

    fun url(p: Place): String = String.format(
        Locale.US,
        "https://api.open-meteo.com/v1/forecast?latitude=%.2f&longitude=%.2f" +
            "&current=temperature_2m,apparent_temperature,relative_humidity_2m,is_day,weather_code,wind_speed_10m" +
            "&hourly=temperature_2m,weather_code&daily=temperature_2m_max,temperature_2m_min,weather_code,sunrise,sunset" +
            "&timezone=auto&timeformat=unixtime&forecast_days=%d&forecast_hours=%d",
        p.lat, p.lon, DAYS, HOURS
    )

    fun placesUrl(name: String): String =
        "https://geocoding-api.open-meteo.com/v1/search?count=1&format=json&name=" + URLEncoder.encode(name, "UTF-8")

    /** null: not an answer this can show whole. */
    fun parse(json: String): Weather? = runCatching {
        val o = JSONObject(json)
        val now = o.getJSONObject("current")
        val hourly = o.getJSONObject("hourly")
        val daily = o.getJSONObject("daily")
        val temps = hourly.getJSONArray("temperature_2m")
        val codes = hourly.getJSONArray("weather_code")
        val lo = daily.getJSONArray("temperature_2m_min")
        val hi = daily.getJSONArray("temperature_2m_max")
        val dayCodes = daily.getJSONArray("weather_code")
        val first = hourly.getJSONArray("time").getLong(0) + o.optLong("utc_offset_seconds")
        Weather(
            tempC = small(now.getDouble("temperature_2m")),
            code = now.getInt("weather_code"),
            feelsC = small(now.optDouble("apparent_temperature", now.getDouble("temperature_2m"))),
            humidity = now.optInt("relative_humidity_2m").coerceIn(0, 100),
            windKmh = now.optDouble("wind_speed_10m", 0.0).takeIf { !it.isNaN() }?.roundToInt()?.coerceIn(0, 255) ?: 0,
            day = now.optInt("is_day", 1) == 1,
            firstHour = Math.floorMod(first / 3600, 24L).toInt(),
            sunrise = daily.getJSONArray("sunrise").getLong(0),
            sunset = daily.getJSONArray("sunset").getLong(0),
            hours = List(HOURS) { Hour(at(temps, it), codes.optInt(it)) },
            days = List(DAYS) { Day(at(lo, it), at(hi, it), dayCodes.optInt(it)) }
        )
    }.getOrNull()

    fun parsePlace(json: String): Place? = runCatching {
        val o = JSONObject(json).getJSONArray("results").getJSONObject(0)
        Place(o.getString("name"), o.getDouble("latitude"), o.getDouble("longitude"))
    }.getOrNull()

    private fun at(a: JSONArray, i: Int): Int = small(a.getDouble(i))

    /** It goes to the watch as one signed byte. */
    private fun small(t: Double): Int = t.roundToInt().coerceIn(-99, 99)
}
