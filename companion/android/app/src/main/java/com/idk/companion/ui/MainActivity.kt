package com.idk.companion.ui

import android.Manifest
import android.annotation.SuppressLint
import android.content.ComponentName
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import com.idk.companion.R
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.CalendarBridge
import com.idk.companion.service.WatchNotificationListener
import com.idk.companion.service.WeatherBridge
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

enum class Page(val label: String, val icon: Int) {
    WATCH("Watch", R.drawable.ic_tab_watch), FACES("Faces", R.drawable.ic_tab_faces), STORE("Store", R.drawable.ic_tab_store),
    HEALTH("Health", R.drawable.ic_tab_health), SETTINGS("Settings", R.drawable.ic_tab_system)
}

/** What the pages ask of the app: the watch, a permission, a word to the user. */
class Actions(val activity: MainActivity) {
    fun toast(words: String) = activity.say(words)

    /** Off the pages' own scope, so it goes on when the user turns to another page; an error is a word, never a crash. */
    fun go(what: suspend CoroutineScope.() -> Unit) = activity.go(what)

    /** The watch, if it is connected; else the user is told. */
    fun watch(): BleWatchService? = BleWatchService.instance?.takeIf { it.isReady }
        ?: run { toast("Connect the watch first"); null }

    fun service(action: String, mac: String? = null) {
        if (!BleWatchService.start(activity, action, mac)) toast("Allow Bluetooth (Nearby devices) first")
    }

    fun open(intent: Intent) { if (runCatching { activity.startActivity(intent) }.isFailure) toast("This phone has no screen for it") }
}

val LocalActions = staticCompositionLocalOf<Actions> { error("no actions") }

/** What the user has allowed; read again each time the app comes to the front. */
data class Allowed(
    val bluetooth: Boolean = false, val notifications: Boolean = false, val listener: Boolean = false, val overlay: Boolean = false,
    val battery: Boolean = false, val contacts: Boolean = false, val calls: Boolean = false, val calendar: Boolean = false
)

class MainActivity : AppCompatActivity() {
    private lateinit var looks: Looks
    private val actions = Actions(this)
    private var page by mutableStateOf(Page.WATCH)
    private var allowed by mutableStateOf(Allowed())
    private var linked by mutableStateOf<String?>(null) // the store's app the site's "Install on my watch" named
    private var then: (() -> Unit)? = null

    private val asked = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        look()
        val next = then
        then = null
        next?.invoke()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        looks = Looks(this)
        savedInstanceState?.getString("page")?.let { was -> Page.entries.find { it.name == was }?.let { page = it } }
        if (savedInstanceState == null) openLink(intent)
        setContent {
            CompanionTheme(looks) {
                CompositionLocalProvider(LocalActions provides actions) {
                    Shell(page, { page = it }, looks, allowed, linked, { linked = null }, ::ask)
                }
            }
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putString("page", page.name)
    }

    override fun onStart() {
        super.onStart()
        BleWatchService.startIfWanted(this)
    }

    override fun onResume() {
        super.onResume()
        look()
        go { withContext(Dispatchers.IO) { WeatherBridge.locate(this@MainActivity) } } // where the weather is for, while the app is open
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        openLink(intent)
    }

    /** idkstore://app/ID: the app is the store's own with that id, and goes on the watch only after a yes here. */
    private fun openLink(link: Intent?) {
        val at = link?.data?.takeIf { it.scheme == "idkstore" && it.host == "app" } ?: return
        link.data = null
        linked = at.lastPathSegment ?: return
        page = Page.STORE
    }

    fun say(words: String) { if (!isDestroyed) Toast.makeText(this, words, Toast.LENGTH_SHORT).show() }

    fun go(what: suspend CoroutineScope.() -> Unit) = lifecycleScope.launch {
        try {
            what()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            PacketLogBus.log("UI", "${e.javaClass.simpleName}: ${e.message}")
            say("That didn't work: ${e.javaClass.simpleName}")
        }
    }

    private fun has(p: String) = ContextCompat.checkSelfPermission(this, p) == PackageManager.PERMISSION_GRANTED

    private fun look() {
        val heard = Settings.Secure.getString(contentResolver, "enabled_notification_listeners").orEmpty()
        val me = ComponentName(this, WatchNotificationListener::class.java)
        allowed = Allowed(
            bluetooth = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) has(Manifest.permission.BLUETOOTH_CONNECT) && has(Manifest.permission.BLUETOOTH_SCAN)
            else has(Manifest.permission.ACCESS_FINE_LOCATION),
            notifications = Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU || has(Manifest.permission.POST_NOTIFICATIONS),
            listener = heard.contains(me.flattenToString()) || heard.contains(me.flattenToShortString()),
            overlay = Settings.canDrawOverlays(this),
            battery = runCatching { getSystemService(PowerManager::class.java).isIgnoringBatteryOptimizations(packageName) }.getOrDefault(true),
            contacts = has(Manifest.permission.READ_CONTACTS), calls = has(Manifest.permission.CALL_PHONE), calendar = CalendarBridge.allowed(this)
        )
    }

    /** Asks for what is missing of these, then runs [next]: the service can't start before the answer. */
    private fun ask(what: List<String>, next: () -> Unit) {
        val missing = what.filterNot(::has)
        if (missing.isEmpty()) return next()
        then = next
        asked.launch(missing.toTypedArray())
    }

    @SuppressLint("BatteryLife")
    companion object {
        /** What the watch can't work without, by Android's version. */
        fun forWatch(): List<String> = buildList {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) { add(Manifest.permission.BLUETOOTH_SCAN); add(Manifest.permission.BLUETOOTH_CONNECT) }
            else add(Manifest.permission.ACCESS_FINE_LOCATION)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) add(Manifest.permission.POST_NOTIFICATIONS)
        }

        fun forCalls() = listOf(Manifest.permission.READ_CONTACTS, Manifest.permission.CALL_PHONE, Manifest.permission.READ_PHONE_STATE)
        fun overlay(pkg: String) = Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION, Uri.parse("package:$pkg"))
        fun listener() = Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS)
        fun battery(pkg: String) = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS, Uri.parse("package:$pkg"))
    }
}

typealias Ask = (List<String>, () -> Unit) -> Unit

@Composable
fun Shell(
    page: Page, onPage: (Page) -> Unit, looks: Looks, allowed: Allowed, linked: String?, onLinked: () -> Unit, ask: Ask
) {
    val under = rememberUnder()
    var opened by rememberSaveable { mutableStateOf<String?>(null) } // the store's app whose page is open
    BackHandler(page != Page.WATCH || opened != null) { if (opened != null) opened = null else onPage(Page.WATCH) }
    Box(Modifier.fillMaxSize()) {
        Box(Modifier.fillMaxSize().keepUnder(under, looks.glass)) {
            Backdrop(Modifier.fillMaxSize())
            AnimatedContent(
                page, label = "page",
                transitionSpec = { (fadeIn() + slideInVertically { it / 24 }) togetherWith fadeOut() }
            ) { p ->
                when (p) {
                    Page.WATCH -> WatchPage(allowed, ask, onPage)
                    Page.FACES -> FacesPage()
                    Page.STORE -> StorePage(opened, { opened = it }, linked, onLinked)
                    Page.HEALTH -> HealthPage()
                    Page.SETTINGS -> SettingsPage(looks, allowed, ask)
                }
            }
        }
        FloatingPane(under, Modifier.align(Alignment.BottomCenter).navigationBarsPadding().padding(horizontal = 16.dp, vertical = 12.dp).widthIn(max = 520.dp).fillMaxWidth()) {
            Row(Modifier.fillMaxWidth().padding(6.dp), horizontalArrangement = Arrangement.SpaceBetween) {
                for (p in Page.entries) {
                    val on = p == page
                    val c = MaterialTheme.colorScheme
                    val tint by animateColorAsState(if (on) c.onSurface else if (LocalGlass.current) c.onSurface.copy(alpha = 0.78f) else c.onSurfaceVariant, label = "tab")
                    val back by animateColorAsState(if (on) (if (LocalGlass.current) Color.White.copy(alpha = 0.20f) else c.secondaryContainer) else Color.Transparent, label = "tab")
                    Column(
                        Modifier.weight(1f).clip(RoundedCornerShape(28.dp)).background(back)
                            .clickable(role = Role.Tab) { if (on) opened = null else onPage(p) }.padding(vertical = 9.dp),
                        horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(3.dp)
                    ) {
                        Icon(painterResource(p.icon), null, Modifier.size(23.dp), tint = tint)
                        Text(p.label, color = tint, style = MaterialTheme.typography.labelSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
            }
        }
    }
}
