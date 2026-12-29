package com.idk.companion

import android.app.Application
import com.idk.companion.protocol.PacketLogBus
import java.io.File
import java.util.Date

/** Keeps the last crash on the phone (nothing is sent anywhere), and shows it in the System tab's log at the next start. */
class App : Application() {
    override fun onCreate() {
        super.onCreate()
        val file = File(filesDir, "last_crash.txt")
        runCatching {
            if (file.exists()) {
                file.readLines().take(14).forEach { PacketLogBus.log("CRASH", it.trim()) }
                file.delete()
            }
        }
        val before = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, e ->
            runCatching { file.writeText("${Date()} on ${thread.name}\n${e.stackTraceToString()}") }
            before?.uncaughtException(thread, e)
        }
    }
}
