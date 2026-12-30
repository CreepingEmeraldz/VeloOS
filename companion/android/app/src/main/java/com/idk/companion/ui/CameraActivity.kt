package com.idk.companion.ui

import android.Manifest
import android.annotation.SuppressLint
import android.app.NotificationManager
import android.content.ContentValues
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.Matrix
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.provider.MediaStore
import android.view.Gravity
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.camera.core.Camera
import androidx.camera.core.CameraSelector
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.ImageCapture
import androidx.camera.core.ImageCaptureException
import androidx.camera.core.ImageProxy
import androidx.camera.core.Preview
import androidx.camera.core.UseCase
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.video.FallbackStrategy
import androidx.camera.video.MediaStoreOutputOptions
import androidx.camera.video.Quality
import androidx.camera.video.QualitySelector
import androidx.camera.video.Recorder
import androidx.camera.video.Recording
import androidx.camera.video.VideoCapture
import androidx.camera.video.VideoRecordEvent
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import com.idk.companion.R
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.CameraBridge
import com.idk.companion.service.Pictures
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicReference

/**
 * The phone's camera while the watch looks through it: opened by the watch, closed when it stops looking. Photos and videos
 * go to the phone's gallery; nothing of what the camera sees leaves the phone but the small picture the watch shows.
 */
class CameraActivity : AppCompatActivity() {
    private lateinit var preview: PreviewView
    private lateinit var said: TextView
    private val eye = Executors.newSingleThreadExecutor()
    private val seen = AtomicReference<Bitmap?>(null) // the newest picture, until the watch can take one
    @Volatile private var hungry = true // the watch waits for a picture (any thread)
    @Volatile private var front = false
    private var video = false
    private var lamp = false
    private var zoom = 1f
    private var step = 1 // which of STEPS the link keeps up with
    private var analysed = true // the camera gives the watch's pictures itself; else they are taken off the screen
    private var provider: ProcessCameraProvider? = null
    private var camera: Camera? = null
    private var eyes: ImageAnalysis? = null
    private var photo: ImageCapture? = null
    private var film: VideoCapture<Recorder>? = null
    private var recording: Recording? = null
    private var recorded = 0 // seconds
    private var counting: Job? = null
    private var quiet = false // the watch was told already how this ends
    private var hiddenAt = 0L // (over a lock screen Android hides it for a moment while it opens)

    private val asked = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        if (needed().isEmpty()) start() else fail(1)
    }
    private val askedMic = registerForActivityResult(ActivityResultContracts.RequestPermission()) { bind() } // (without it: no sound)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        }
        preview = PreviewView(this).apply { implementationMode = PreviewView.ImplementationMode.COMPATIBLE } // (its picture can be read)
        said = TextView(this).apply {
            text = getString(R.string.camera_watching)
            setTextColor(0xFFFFFFFF.toInt())
            textSize = 16f
            gravity = Gravity.CENTER
            setPadding(32, 32, 32, 96)
        }
        setContentView(FrameLayout(this).apply {
            addView(preview, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(said, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.BOTTOM))
        })
        front = savedInstanceState?.getBoolean("front") ?: false
        video = savedInstanceState?.getBoolean("video") ?: false
        CameraBridge.screen = this
        runCatching { getSystemService(NotificationManager::class.java).cancel(BleWatchService.CAMERA_NOTIF_ID) }
        val missing = needed()
        if (missing.isEmpty()) start()
        else {
            tell(R1Protocol.CAM_TOUCH)
            asked.launch(missing.toTypedArray())
        }
        lifecycleScope.launch {
            while (recording != null || CameraBridge.watching() && (hiddenAt == 0L || SystemClock.elapsedRealtime() - hiddenAt < HIDDEN_MS)) delay(1_000)
            finish()
        }
        lifecycleScope.launch { show() }
    }

    override fun onStart() { super.onStart(); hiddenAt = 0L }
    override fun onStop() { hiddenAt = SystemClock.elapsedRealtime(); super.onStop() }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean("front", front)
        outState.putBoolean("video", video)
    }

    override fun onDestroy() {
        if (CameraBridge.screen === this) CameraBridge.screen = null
        if (isFinishing && !quiet && CameraBridge.watching()) tell(R1Protocol.CAM_FAILED) // closed here, on the phone
        recording?.stop()
        eyes?.clearAnalyzer() // (before its thread ends, or the camera finds nobody there)
        runCatching { provider?.unbindAll() }
        super.onDestroy()
        eye.shutdown()
    }

    private fun has(permission: String) = ContextCompat.checkSelfPermission(this, permission) == PackageManager.PERMISSION_GRANTED

    private fun needed(): List<String> = buildList {
        add(Manifest.permission.CAMERA)
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) add(Manifest.permission.WRITE_EXTERNAL_STORAGE)
    }.filterNot(::has)

    private fun tell(state: Int, value: Int = 0) {
        val svc = BleWatchService.instance ?: return
        val m = R1Protocol.buildR1CState(state, value, front, video, lamp, (zoom * 10).toInt())
        svc.later { svc.sendR1(m) }
    }

    private fun stands() = if (recording != null) tell(R1Protocol.CAM_RECORDING, recorded) else tell(R1Protocol.CAM_READY)

    /** value: 1 the camera isn't allowed. */
    private fun fail(value: Int) {
        quiet = true
        tell(R1Protocol.CAM_FAILED, value)
        finish()
    }

    /** Another camera app comes: this one goes without a word. */
    fun leave() {
        quiet = true
        finish()
    }

    /** The watch opened its camera again while this was still up. */
    fun watchCame() {
        if (camera != null) stands()
    }

    private fun start() {
        val soon = runCatching { ProcessCameraProvider.getInstance(this) }.getOrElse { return fail(0) }
        soon.addListener({
            provider = runCatching { soon.get() }.getOrNull()
            if (!isDestroyed) runCatching { bind() }.onFailure { PacketLogBus.log("CAMERA", "${it.message}"); fail(0) }
        }, ContextCompat.getMainExecutor(this))
    }

    @SuppressLint("UnsafeOptInUsageError")
    private fun bind() {
        val p = provider ?: return fail(0)
        if (isDestroyed || recording != null) return
        val which = if (front) CameraSelector.DEFAULT_FRONT_CAMERA else CameraSelector.DEFAULT_BACK_CAMERA
        val glass = Preview.Builder().build().also { it.setSurfaceProvider(preview.surfaceProvider) }
        val main: UseCase = if (video) {
            VideoCapture.withOutput(
                Recorder.Builder().setQualitySelector(
                    QualitySelector.fromOrderedList(listOf(Quality.FHD, Quality.HD, Quality.SD), FallbackStrategy.lowerQualityOrHigherThan(Quality.SD))
                ).build()
            ).also { film = it; photo = null }
        } else ImageCapture.Builder().setCaptureMode(ImageCapture.CAPTURE_MODE_MINIMIZE_LATENCY).build().also { photo = it; film = null }
        eyes?.clearAnalyzer()
        val look = ImageAnalysis.Builder()
            .setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST)
            .setOutputImageFormat(ImageAnalysis.OUTPUT_IMAGE_FORMAT_RGBA_8888)
            .build()
        look.setAnalyzer(eye) { image -> look(image) }
        fun tie(vararg uses: UseCase): Boolean = try {
            p.unbindAll()
            camera = p.bindToLifecycle(this, which, *uses)
            true
        } catch (e: IllegalArgumentException) { // no such camera, or not all of these at once on this phone
            PacketLogBus.log("CAMERA", "${e.message}")
            false
        } catch (e: IllegalStateException) {
            PacketLogBus.log("CAMERA", "${e.message}")
            false
        }
        analysed = tie(glass, main, look)
        eyes = if (analysed) look else null
        if (!analysed && !tie(glass, main)) return fail(0)
        lamp = false
        zoom = 1f
        said.text = getString(if (video) R.string.camera_video else R.string.camera_watching)
        stands()
    }

    fun flip() {
        val p = provider ?: return
        val other = if (front) CameraSelector.DEFAULT_BACK_CAMERA else CameraSelector.DEFAULT_FRONT_CAMERA
        if (busy() || !runCatching { p.hasCamera(other) }.getOrDefault(false)) return
        front = !front
        bind()
    }

    private fun busy() = counting?.isActive == true || recording != null

    fun setVideo(on: Boolean) {
        if (busy() || provider == null || on == video) return stands()
        video = on
        if (on && !has(Manifest.permission.RECORD_AUDIO)) askedMic.launch(Manifest.permission.RECORD_AUDIO) else bind()
    }

    fun zoom(to: Float) {
        val c = camera ?: return
        val can = c.cameraInfo.zoomState.value
        zoom = to.coerceIn(can?.minZoomRatio ?: 1f, minOf(can?.maxZoomRatio ?: 1f, 10f))
        c.cameraControl.setZoomRatio(zoom)
        stands()
    }

    fun lamp(on: Boolean) {
        val c = camera ?: return
        lamp = on && c.cameraInfo.hasFlashUnit()
        c.cameraControl.enableTorch(lamp)
        stands()
    }

    /** A photo, or a video's start, after so many seconds. */
    fun shoot(wait: Int) {
        if (counting?.isActive == true) return
        counting = lifecycleScope.launch {
            for (left in wait.coerceIn(0, 10) downTo 1) {
                said.text = left.toString()
                tell(R1Protocol.CAM_COUNTING, left)
                delay(1_000)
            }
            if (video) record(true) else take()
        }
    }

    private fun values(kind: String, type: String) = ContentValues().apply {
        put(MediaStore.MediaColumns.DISPLAY_NAME, kind + SimpleDateFormat("_yyyyMMdd_HHmmss", Locale.US).format(Date()))
        put(MediaStore.MediaColumns.MIME_TYPE, type)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) put(MediaStore.MediaColumns.RELATIVE_PATH, "DCIM/Camera")
    }

    private fun take() {
        val to = ImageCapture.OutputFileOptions.Builder(contentResolver, MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values("IMG", "image/jpeg"))
            .setMetadata(ImageCapture.Metadata().apply { isReversedHorizontal = front }).build()
        (photo ?: return).takePicture(to, ContextCompat.getMainExecutor(this), object : ImageCapture.OnImageSavedCallback {
            override fun onImageSaved(output: ImageCapture.OutputFileResults) = saved()

            override fun onError(e: ImageCaptureException) {
                PacketLogBus.log("CAMERA", "No photo: ${e.message}")
                if (!isDestroyed) fail(0)
            }
        })
    }

    private fun saved() {
        if (isDestroyed) return
        said.text = getString(R.string.camera_saved)
        tell(R1Protocol.CAM_TAKEN)
        lifecycleScope.launch {
            delay(900)
            said.text = getString(if (video) R.string.camera_video else R.string.camera_watching)
            stands()
        }
    }

    @SuppressLint("MissingPermission")
    fun record(on: Boolean) {
        val now = recording
        if (!on) { now?.stop(); return }
        val f = film
        if (now != null || f == null) return stands()
        val to = MediaStoreOutputOptions.Builder(contentResolver, MediaStore.Video.Media.EXTERNAL_CONTENT_URI)
            .setContentValues(values("VID", "video/mp4")).build()
        recorded = 0
        recording = runCatching {
            f.output.prepareRecording(this, to)
                .apply { if (has(Manifest.permission.RECORD_AUDIO)) withAudioEnabled() }
                .start(ContextCompat.getMainExecutor(this), ::onRecording)
        }.onFailure { PacketLogBus.log("CAMERA", "No video: ${it.message}") }.getOrNull()
        stands()
    }

    private fun onRecording(e: VideoRecordEvent) {
        when (e) {
            is VideoRecordEvent.Status -> {
                val s = (e.recordingStats.recordedDurationNanos / 1_000_000_000L).toInt()
                if (s == recorded) return
                recorded = s
                said.text = String.format(Locale.US, "● %d:%02d", s / 60, s % 60)
                tell(R1Protocol.CAM_RECORDING, s)
            }
            is VideoRecordEvent.Finalize -> {
                recording = null
                if (e.hasError() && e.error != VideoRecordEvent.Finalize.ERROR_SOURCE_INACTIVE) {
                    PacketLogBus.log("CAMERA", "The video ended: ${e.error}")
                    if (!isDestroyed) stands()
                } else saved()
            }
        }
    }

    // ----- what the watch sees -----

    /** The camera's newest picture, upright (the eye's thread); it waits here until the watch can take one. */
    private fun look(image: ImageProxy) = image.use {
        if (!hungry) return@use
        val p = it.planes[0]
        val wide = Bitmap.createBitmap(p.rowStride / p.pixelStride, it.height, Bitmap.Config.ARGB_8888)
        wide.copyPixelsFromBuffer(p.buffer)
        val turn = Matrix().apply {
            postRotate(it.imageInfo.rotationDegrees.toFloat())
            if (front) postScale(-1f, 1f)
        }
        val s = minOf(it.width, it.height)
        seen.set(Bitmap.createBitmap(wide, (it.width - s) / 2, (it.height - s) / 2, s, s, turn, true))
        hungry = false
    }

    /** One picture after another to the watch, as big and as fine as the link carries at about two a second. */
    private suspend fun show() {
        while (true) {
            hungry = true
            val b = if (analysed) seen.getAndSet(null) else preview.bitmap
            val svc = BleWatchService.instance
            if (b == null || svc == null || camera == null || !CameraBridge.watching()) { delay(40); continue }
            val (side, quality) = STEPS[step]
            val began = SystemClock.elapsedRealtime()
            val ok = withContext(Dispatchers.IO) {
                Pictures.jpeg(b, side, 12 * 1024, quality)?.let { svc.pictures.send(R1Protocol.PIC_CAMERA, 0, it) } ?: false
            }
            val took = SystemClock.elapsedRealtime() - began
            if (took > 700 && step > 0) step-- else if (took < 300 && step < STEPS.lastIndex) step++
            if (!ok) delay(500)
        }
    }

    private companion object {
        const val HIDDEN_MS = 5_000L
        val STEPS = listOf(140 to 38, 180 to 42, 220 to 46, 260 to 52)
    }
}
