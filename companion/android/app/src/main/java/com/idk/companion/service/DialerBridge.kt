package com.idk.companion.service

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.provider.ContactsContract
import androidx.core.content.ContextCompat
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import kotlinx.coroutines.delay

/** Bridges Android starred Favorites & outgoing phone calls to figOS R1D. */
object DialerBridge {
    data class Favorite(val name: String, val number: String)

    fun loadFavorites(ctx: Context, maxCount: Int = 12): List<Favorite> {
        if (ContextCompat.checkSelfPermission(ctx, Manifest.permission.READ_CONTACTS) != PackageManager.PERMISSION_GRANTED) {
            PacketLogBus.log("DIALER", "READ_CONTACTS permission missing")
            return emptyList()
        }
        val out = mutableListOf<Favorite>()
        val seen = HashSet<String>()
        val projection = arrayOf(
            ContactsContract.CommonDataKinds.Phone.DISPLAY_NAME,
            ContactsContract.CommonDataKinds.Phone.NUMBER
        )
        runCatching {
            ctx.contentResolver.query(
                ContactsContract.CommonDataKinds.Phone.CONTENT_URI,
                projection,
                "${ContactsContract.CommonDataKinds.Phone.STARRED} = 1",
                null,
                "${ContactsContract.CommonDataKinds.Phone.DISPLAY_NAME} ASC"
            )?.use { cur ->
                while (cur.moveToNext() && out.size < maxCount) {
                    val name = cur.getString(0).orEmpty().trim()
                    val num = cur.getString(1).orEmpty().replace(Regex("[\\s-]"), "")
                    if (name.isNotEmpty() && num.isNotEmpty() && seen.add(num)) {
                        out.add(Favorite(name, num))
                    }
                }
            }
        }.onFailure {
            PacketLogBus.log("DIALER", "Contacts query failed: ${it.message}")
        }
        return out
    }

    suspend fun syncFavorites(svc: BleWatchService) {
        val favs = loadFavorites(svc, 12)
        if (favs.isEmpty()) {
            svc.sendR1(R1Protocol.buildR1DContact(0, 0, "", ""), "R1D favs clear")
            return
        }
        favs.forEachIndexed { idx, fav ->
            svc.sendR1(R1Protocol.buildR1DContact(idx, favs.size, fav.name, fav.number))
            delay(35)
        }
        PacketLogBus.log("TX", "R1D synced ${favs.size} favorite(s)")
    }

    fun placeCall(ctx: Context, rawNumber: String) {
        val number = rawNumber.trim()
        if (number.isEmpty()) return
        val hasCall = ContextCompat.checkSelfPermission(ctx, Manifest.permission.CALL_PHONE) == PackageManager.PERMISSION_GRANTED
        val action = if (hasCall) Intent.ACTION_CALL else Intent.ACTION_DIAL
        val intent = Intent(action, Uri.parse("tel:$number")).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        runCatching {
            ctx.startActivity(intent)
            PacketLogBus.log("DIALER", "${if (hasCall) "Calling" else "Dialing"} $number")
        }.onFailure {
            PacketLogBus.log("DIALER", "Call failed: ${it.message}")
        }
    }
}
