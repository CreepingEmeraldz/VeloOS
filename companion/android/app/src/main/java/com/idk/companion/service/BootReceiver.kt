package com.idk.companion.service

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

/** Starts BleWatchService again after a restart of the phone or an update of the app, when Auto-reconnect is on. */
class BootReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent?) {
        val action = intent?.action
        if (action == Intent.ACTION_BOOT_COMPLETED || action == Intent.ACTION_MY_PACKAGE_REPLACED) {
            BleWatchService.startIfWanted(context)
        }
    }
}
