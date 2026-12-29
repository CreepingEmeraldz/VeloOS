package com.idk.companion.service

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.ContactsContract
import android.provider.Settings
import android.telecom.TelecomManager
import android.telephony.PhoneNumberUtils
import android.telephony.TelephonyManager
import androidx.core.content.ContextCompat
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol

/** Bridges Android starred Favorites & outgoing phone calls to figOS R1D. */
object DialerBridge {
    /** What became of a call: FAILED, it dials, or its number waits on the phone's dial screen. (R1D 0x11's numbers.) */
    const val FAILED = 0
    const val CALLING = 1
    const val SHOWN = 2

    private const val FAVORITES = 12 // core/companion.h CP_FAVS_MAX

    data class Favorite(val name: String, val number: String)

    private fun loadFavorites(ctx: Context): List<Favorite> {
        if (!allowed(ctx, Manifest.permission.READ_CONTACTS)) {
            PacketLogBus.log("DIALER", "READ_CONTACTS permission missing")
            return emptyList()
        }
        val out = ArrayList<Favorite>()
        val seen = HashSet<String>()
        runCatching {
            ctx.contentResolver.query(
                ContactsContract.CommonDataKinds.Phone.CONTENT_URI,
                arrayOf(
                    ContactsContract.CommonDataKinds.Phone.DISPLAY_NAME,
                    ContactsContract.CommonDataKinds.Phone.NUMBER
                ),
                "${ContactsContract.CommonDataKinds.Phone.STARRED} = 1",
                null,
                "${ContactsContract.CommonDataKinds.Phone.DISPLAY_NAME} ASC"
            )?.use { cur ->
                while (cur.moveToNext() && out.size < FAVORITES) {
                    val name = cur.getString(0).orEmpty().trim()
                    val num = clean(cur.getString(1).orEmpty())
                    if (name.isNotEmpty() && num.isNotEmpty() && seen.add(num)) out.add(Favorite(name, num))
                }
            }
        }.onFailure { PacketLogBus.log("DIALER", "Contacts query failed: ${it.javaClass.simpleName}") }
        return out
    }

    suspend fun syncFavorites(svc: BleWatchService) {
        val favs = loadFavorites(svc)
        if (favs.isEmpty()) {
            svc.sendR1(R1Protocol.buildR1DContact(0, 0, "", ""), "R1D no favourites")
            return
        }
        favs.forEachIndexed { i, f ->
            if (!svc.sendR1(R1Protocol.buildR1DContact(i, favs.size, f.name, f.number))) return
        }
        PacketLogBus.log("TX", "R1D synced ${favs.size} favorite(s)")
    }

    /** Digits, + * # and nothing else, the digits of any script as 0-9. */
    fun clean(number: String): String = buildString {
        for (c in number) {
            val d = Character.digit(c, 10)
            if (d >= 0) append(d) else if (c == '+' || c == '*' || c == '#') append(c)
        }
    }

    /** A public emergency number (123, 112 …): Android lets no app but the phone's own dialler call it. */
    fun isEmergency(ctx: Context, number: String): Boolean = runCatching {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            ctx.getSystemService(TelephonyManager::class.java).isEmergencyNumber(number)
        } else {
            oldEmergencyCheck(number)
        }
    }.getOrElse { oldEmergencyCheck(number) }

    @Suppress("DEPRECATION")
    private fun oldEmergencyCheck(number: String) = PhoneNumberUtils.isEmergencyNumber(number)

    /** With two SIMs and "ask every time" Android would wait for a choice nobody sees: then the first SIM. */
    @SuppressLint("MissingPermission")
    private fun sim(ctx: Context, telecom: TelecomManager): Bundle? {
        if (!allowed(ctx, Manifest.permission.READ_PHONE_STATE)) return null
        return runCatching {
            if (telecom.getDefaultOutgoingPhoneAccount("tel") != null) return null
            val first = telecom.callCapablePhoneAccounts.firstOrNull() ?: return null
            Bundle().apply { putParcelable(TelecomManager.EXTRA_PHONE_ACCOUNT_HANDLE, first) }
        }.getOrNull()
    }

    /**
     * Calls through Android's telecom service, which needs no window of ours: startActivity from the background is
     * dropped without a word, and the phone in a pocket is always in the background. For a public emergency number the
     * same call brings up the phone's own dial screen with the number in it.
     */
    @SuppressLint("MissingPermission")
    fun placeCall(ctx: Context, rawNumber: String): Int {
        val number = clean(rawNumber)
        if (number.isEmpty()) return FAILED
        if (allowed(ctx, Manifest.permission.CALL_PHONE)) {
            val asked = runCatching {
                val telecom = ctx.getSystemService(TelecomManager::class.java)
                telecom.placeCall(Uri.fromParts("tel", number, null), sim(ctx, telecom))
            }.onFailure { PacketLogBus.log("DIALER", "Call failed: ${it.javaClass.simpleName}") }.isSuccess
            if (asked) return if (isEmergency(ctx, number)) SHOWN else CALLING
        } else {
            PacketLogBus.log("DIALER", "CALL_PHONE permission missing")
        }
        return if (showDialer(ctx, number)) SHOWN else FAILED
    }

    fun dialIntent(number: String): Intent =
        Intent(Intent.ACTION_DIAL, Uri.fromParts("tel", clean(number), null)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)

    private fun showDialer(ctx: Context, number: String): Boolean =
        Settings.canDrawOverlays(ctx) && runCatching { ctx.startActivity(dialIntent(number)) }.isSuccess

    private fun allowed(ctx: Context, permission: String) =
        ContextCompat.checkSelfPermission(ctx, permission) == PackageManager.PERMISSION_GRANTED
}
