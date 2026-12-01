package com.sultanmiem.nexusps

import android.app.Activity
import android.content.pm.ActivityInfo
import android.graphics.Color
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.drawable.GradientDrawable
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.app.AlertDialog
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.OpenableColumns
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.Button
import android.widget.ImageView
import android.widget.ScrollView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.documentfile.provider.DocumentFile

class MainActivity : Activity() {
    private lateinit var status: TextView
    private lateinit var biosInfo: TextView
    private lateinit var discInfo: TextView
    private lateinit var folderInfo: TextView
    private lateinit var displayImage: ImageView
    private var displayBitmap: Bitmap? = null
    @Volatile private var emulationRunning = false
    private var emulationThread: Thread? = null
    @Volatile private var audioThread: Thread? = null
    @Volatile private var audioTrack: AudioTrack? = null
    private val displayHandler = Handler(Looper.getMainLooper())
    private val pickBios = 10
    private val pickDisc = 11
    private val pickFolder = 12
    private val importGames = 13
    private val prefs by lazy { getSharedPreferences("nexus_ps", MODE_PRIVATE) }
    private external fun nativeCoreVersion(): String
    private external fun nativeLoadBios(image: ByteArray): Boolean
    private external fun nativeLoadDiscImage(image: ByteArray): Boolean
    private external fun nativeLoadDiscCue(cueText: String, binFilename: String, image: ByteArray): Boolean
    private external fun nativeBiosLoaded(): Boolean
    private external fun nativeRunForCycles(cycleBudget: Long): Long
    private external fun nativeCopyDisplayFrame(): IntArray
    private external fun nativeReadAudioSamples(maxFrames: Int): ShortArray
    private external fun nativeSetControllerButtons(pressedMask: Int)
    private external fun nativeSetControllerAnalogAxes(x: Int, y: Int)
    private val pressedControllerButtons = mutableSetOf<String>()
    private var pendingCueText: String? = null
    private var pendingCueBinName: String? = null

    private val displayRefresh = object : Runnable {
        override fun run() {
            if (!emulationRunning) return
            val frame = try { nativeCopyDisplayFrame() } catch (_: Exception) { intArrayOf() }
            if (frame.size >= 3) {
                val width = frame[0].coerceIn(1, 640)
                val height = frame[1].coerceIn(1, 512)
                var bitmap = displayBitmap
                if (bitmap == null || bitmap.width != width || bitmap.height != height) {
                    bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
                    displayBitmap = bitmap
                }
                bitmap.setPixels(frame, 2, width, 0, 0, width, height)
                displayImage.setImageBitmap(bitmap)
                displayImage.contentDescription = "PS1 frame " + width + "x" + height
            }
            displayHandler.postDelayed(this, 16L)
        }
    }

    private fun startAudioOutput() {
        if (audioTrack != null) return
        try {
            val sampleRate = 44_100
            val minBuffer = AudioTrack.getMinBufferSize(
                sampleRate,
                AudioFormat.CHANNEL_OUT_STEREO,
                AudioFormat.ENCODING_PCM_16BIT
            ).coerceAtLeast(4096)
            val track = AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setSampleRate(sampleRate)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .build()
                )
                .setBufferSizeInBytes(maxOf(minBuffer, 8192))
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()
            if (track.state != AudioTrack.STATE_INITIALIZED) {
                track.release()
                status.text = "Audio output could not be initialized"
                return
            }
            audioTrack = track
            track.play()
            audioThread = Thread {
                while (emulationRunning && !Thread.currentThread().isInterrupted) {
                    try {
                        val samples = nativeReadAudioSamples(512)
                        if (samples.isEmpty()) {
                            Thread.sleep(3L)
                        } else {
                            val written = track.write(samples, 0, samples.size, AudioTrack.WRITE_BLOCKING)
                            if (written < 0) break
                        }
                    } catch (_: InterruptedException) {
                        break
                    } catch (_: Exception) {
                        break
                    }
                }
            }.apply { name = "NEXUS-PS-Audio"; start() }
        } catch (e: Exception) {
            status.text = "Audio output unavailable: " + (e.message ?: "audio error")
            stopAudioOutput()
        }
    }

    private fun stopAudioOutput() {
        audioThread?.interrupt()
        audioThread = null
        val track = audioTrack
        audioTrack = null
        if (track != null) {
            try { track.pause() } catch (_: Exception) { }
            try { track.flush() } catch (_: Exception) { }
            try { track.release() } catch (_: Exception) { }
        }
    }

    private fun startEmulation(button: Button) {
        if (!nativeBiosLoaded()) { status.text = "Load a valid PS1 BIOS before starting the emulator."; return }
        if (emulationRunning) {
            emulationRunning = false
            emulationThread?.interrupt()
            emulationThread = null
            displayHandler.removeCallbacks(displayRefresh)
            stopAudioOutput()
            requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
            button.text = "Start emulation"
            status.text = "Emulation paused"
            return
        }
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        emulationRunning = true
        button.text = "Pause emulation"
        status.text = "PS1 emulation running • GPU display active"
        displayHandler.post(displayRefresh)
        startAudioOutput()
        emulationThread = Thread {
            while (emulationRunning && !Thread.currentThread().isInterrupted) {
                try {
                    val frameStart = System.nanoTime()
                    // Run in short slices so UI, audio and controller JNI calls can
                    // acquire the native core lock between batches.
                    nativeRunForCycles(56_448L)
                    Thread.yield()
                    val elapsedMs = (System.nanoTime() - frameStart) / 1_000_000L
                    val waitMs = (2L - elapsedMs).coerceAtLeast(0L)
                    if (waitMs > 0L) Thread.sleep(waitMs)
                }
                catch (_: InterruptedException) { break }
                catch (e: Exception) {
                    emulationRunning = false
                    runOnUiThread { status.text = "Emulation stopped: " + (e.message ?: "core error"); button.text = "Start emulation" }
                    break
                }
            }
        }.apply { name = "NEXUS-PS-Emulation"; start() }
    }

    override fun onPause() {
        emulationRunning = false
        emulationThread?.interrupt()
        emulationThread = null
        displayHandler.removeCallbacks(displayRefresh)
        stopAudioOutput()
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
        super.onPause()
    }

    companion object {
        init { System.loadLibrary("nexus_ps1_android") }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(28, 48, 28, 28)
        }
        val title = TextView(this).apply { text = "NEXUS-PS"; textSize = 30f; gravity = Gravity.CENTER }
        val subtitle = TextView(this).apply { text = "PlayStation 1 • Android"; textSize = 16f; gravity = Gravity.CENTER }
        val displayTitle = TextView(this).apply { text = "PS1 DISPLAY • GPU"; textSize = 14f; gravity = Gravity.CENTER; setPadding(0, 18, 0, 8) }
        displayImage = ImageView(this).apply { setBackgroundColor(Color.BLACK); scaleType = ImageView.ScaleType.FIT_CENTER; adjustViewBounds = true; contentDescription = "PS1 GPU display" }
        displayImage.layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dpForUi(260))
        val emulationButton = Button(this).apply { text = "Open game library"; setOnClickListener { openGameLibrary() } }
        status = TextView(this).apply { text = "Native core: " + nativeCoreVersion(); textSize = 14f; setPadding(0, 28, 0, 20) }
        biosInfo = TextView(this).apply { text = if (prefs.getString("bios_uri", null) != null) "BIOS: previously validated (select again to recheck)" else "BIOS: not selected" }
        discInfo = TextView(this).apply { text = "Disc: not selected" }
        folderInfo = TextView(this).apply { text = "Games folder: not selected" }
        val biosButton = Button(this).apply { text = "Choose PS1 BIOS (524 KB / 512 KiB)"; setOnClickListener { explainFileAccess(pickBios, "*/*") } }
        val runCoreButton = Button(this).apply {
            text = "Run PS1 core (100,000 cycles)"
            setOnClickListener {
                if (!nativeBiosLoaded()) {
                    status.text = "Select and load your PS1 BIOS first"
                } else {
                    isEnabled = false
                    val executed = nativeRunForCycles(100_000L)
                    status.text = "PS1 core executed $executed CPU cycles"
                    isEnabled = true
                }
            }
        }
        val discButton = Button(this).apply { text = "Choose game (CUE or BIN)"; setOnClickListener { explainFileAccess(pickDisc, "*/*") } }
        val folderButton = Button(this).apply { text = "Choose folder containing PS1 games"; setOnClickListener { chooseGamesFolder() } }
        val importButton = Button(this).apply { text = "Refresh game library"; setOnClickListener { openGameLibrary() } }
        val controllerTitle = TextView(this).apply {
            text = "Touch Controller"
            textSize = 22f
            gravity = Gravity.CENTER
            setPadding(0, 28, 0, 12)
        }
        val controllerStatus = TextView(this).apply {
            text = "Controller: connected to PS1 digital pad"
            textSize = 13f
            gravity = Gravity.CENTER
            setPadding(0, 0, 0, 12)
        }
        val controller = createTouchController(controllerStatus)
        val notice = TextView(this).apply {
            text = "Touch controls connect to the PS1 controller. Select the folder containing your CUE/BIN game files, then scan it to load a game. Gameplay switches to landscape automatically."
            textSize = 14f
            setPadding(0, 24, 0, 20)
        }
        listOf(title, subtitle, displayTitle, displayImage, emulationButton, status, biosButton, biosInfo, runCoreButton, discButton, discInfo, folderButton, folderInfo, importButton, controllerTitle, controllerStatus, controller, notice).forEach { root.addView(it) }
        val scroll = ScrollView(this).apply { isFillViewport = true; addView(root) }
        setContentView(scroll)
        refreshFolderInfo()
        restoreSavedBios()
    }

    private fun dpForUi(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    private fun createTouchController(statusLabel: TextView): View {
        fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

        fun button(label: String, accent: Int = Color.rgb(55, 65, 81), height: Int = 52): Button {
            val inputMask = controllerButtonMask(label)
            return Button(this).apply {
                text = label
                textSize = if (label.length > 2) 11f else 17f
                isAllCaps = false
                setTextColor(Color.WHITE)
                background = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = dp(18).toFloat()
                    setColor(accent)
                    setStroke(dp(1), Color.argb(90, 255, 255, 255))
                    setGradientType(GradientDrawable.LINEAR_GRADIENT)
                }
                elevation = dp(5).toFloat()
                setOnTouchListener { view, event ->
                    when (event.actionMasked) {
                        MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                            view.alpha = 0.58f
                            view.scaleX = 0.94f
                            view.scaleY = 0.94f
                            if (inputMask != 0) updateControllerButton(label, true, statusLabel)
                            else statusLabel.text = "PSP-style controller"
                            true
                        }
                        MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> {
                            view.alpha = 1f
                            view.scaleX = 1f
                            view.scaleY = 1f
                            if (inputMask != 0) updateControllerButton(label, false, statusLabel)
                            else statusLabel.text = "Controller: connected to PS1 digital pad"
                            true
                        }
                        else -> true
                    }
                }
            }
        }

        fun buttonRow(vararg items: Pair<String, Int>): LinearLayout =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER
                items.forEach { (label, color) ->
                    val b = button(label, color, 54)
                    addView(b, LinearLayout.LayoutParams(0, dp(54), 1f).apply {
                        setMargins(dp(3), dp(3), dp(3), dp(3))
                    })
                }
            }

        val dark = Color.rgb(24, 29, 39)
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(10), dp(12), dp(10), dp(12))
            background = GradientDrawable().apply {
                cornerRadius = dp(24).toFloat()
                setColor(dark)
                setStroke(dp(1), Color.rgb(75, 85, 99))
            }
        }

        panel.addView(buttonRow("L2" to Color.rgb(67, 76, 92), "L1" to Color.rgb(67, 76, 92),
            "R1" to Color.rgb(67, 76, 92), "R2" to Color.rgb(67, 76, 92)))

        val main = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(10), 0, dp(10))
        }

        val dpad = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
        }
        dpad.addView(buttonRow(" " to dark, "↑" to Color.rgb(55, 65, 81), " " to dark))
        dpad.addView(buttonRow("←" to Color.rgb(55, 65, 81), "●" to Color.rgb(39, 47, 62), "→" to Color.rgb(55, 65, 81)))
        dpad.addView(buttonRow(" " to dark, "↓" to Color.rgb(55, 65, 81), " " to dark))
        main.addView(dpad, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))

        val face = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
        }
        face.addView(buttonRow("△" to Color.rgb(48, 105, 133), "○" to Color.rgb(143, 55, 67)))
        face.addView(buttonRow("×" to Color.rgb(48, 105, 133), "□" to Color.rgb(143, 55, 67)))
        main.addView(face, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        panel.addView(main)

        val joystickRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER; setPadding(0, dp(4), 0, dp(8)) }
        joystickRow.addView(createVirtualJoystick(statusLabel), LinearLayout.LayoutParams(dp(132), dp(132)))
        panel.addView(joystickRow)

        val centerControls = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }
        centerControls.addView(button("SELECT", Color.rgb(72, 78, 91), 42),
            LinearLayout.LayoutParams(0, dp(42), 1f).apply { setMargins(dp(28), 0, dp(8), 0) })
        centerControls.addView(button("START", Color.rgb(72, 78, 91), 42),
            LinearLayout.LayoutParams(0, dp(42), 1f).apply { setMargins(dp(8), 0, dp(28), 0) })
        panel.addView(centerControls)
        return panel
    }

    private fun createVirtualJoystick(statusLabel: TextView): View {
        val base = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.rgb(48, 57, 73) }
        val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.rgb(103, 116, 139); style = Paint.Style.STROKE; strokeWidth = 5f }
        val knob = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.rgb(75, 139, 180) }
        val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.rgb(175, 210, 230); style = Paint.Style.STROKE; strokeWidth = 3f }
        var axisX = 0f
        var axisY = 0f
        val view = object : View(this) {
            override fun onDraw(canvas: Canvas) {
                val cx = width / 2f; val cy = height / 2f; val r = minOf(width, height) * 0.43f
                canvas.drawCircle(cx, cy, r, base); canvas.drawCircle(cx, cy, r, ring)
                canvas.drawLine(cx-r*0.72f, cy, cx+r*0.72f, cy, ring); canvas.drawLine(cx, cy-r*0.72f, cx, cy+r*0.72f, ring)
                canvas.drawCircle(cx+axisX*r*0.68f, cy+axisY*r*0.68f, r*0.34f, knob)
                canvas.drawCircle(cx+axisX*r*0.68f, cy+axisY*r*0.68f, r*0.34f, edge)
            }
        }
        fun update(x: Float, y: Float) {
            val cx=view.width/2f; val cy=view.height/2f; val r=(minOf(view.width,view.height)*0.43f).coerceAtLeast(1f)
            var dx=(x-cx)/r; var dy=(y-cy)/r; val length=kotlin.math.sqrt(dx*dx+dy*dy)
            if (length > 1f) { dx/=length; dy/=length }
            val normalizedLength = kotlin.math.sqrt(dx*dx+dy*dy)
            if (normalizedLength <= 0.12f) { dx=0f; dy=0f }
            else { val scale = (normalizedLength-0.12f)/0.88f/normalizedLength; dx*=scale; dy*=scale }
            axisX=dx; axisY=dy
            val analogX = (128f + dx * 127f).toInt().coerceIn(0, 255)
            val analogY = (128f + dy * 127f).toInt().coerceIn(0, 255)
            nativeSetControllerAnalogAxes(analogX, analogY)
            statusLabel.text = "Analog X: $analogX • Y: $analogY"
            view.invalidate()
        }
        view.setOnTouchListener { _, event -> when(event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE, MotionEvent.ACTION_POINTER_DOWN -> { update(event.x,event.y); true }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_POINTER_UP -> { axisX=0f; axisY=0f; nativeSetControllerAnalogAxes(128, 128); statusLabel.text = "Analog stick centered • buttons ready"; view.invalidate(); true }
            else -> true
        } }
        return view
    }

    private fun controllerButtonMask(label: String): Int = when (label) {
        "SELECT" -> 1 shl 0
        "START" -> 1 shl 3
        "↑" -> 1 shl 4
        "→" -> 1 shl 5
        "↓" -> 1 shl 6
        "←" -> 1 shl 7
        "L2" -> 1 shl 8
        "R2" -> 1 shl 9
        "L1" -> 1 shl 10
        "R1" -> 1 shl 11
        "△" -> 1 shl 12
        "○" -> 1 shl 13
        "×" -> 1 shl 14
        "□" -> 1 shl 15
        else -> 0
    }

    private fun updateControllerButton(label: String, pressed: Boolean, statusLabel: TextView) {
        if (pressed) pressedControllerButtons.add(label) else pressedControllerButtons.remove(label)
        sendControllerState(statusLabel)
    }

    private fun sendControllerState(statusLabel: TextView) {
        val mask = pressedControllerButtons.fold(0) { acc, name -> acc or controllerButtonMask(name) }
        nativeSetControllerButtons(mask)
        statusLabel.text = if (pressedControllerButtons.isEmpty()) "DualShock analog controller connected" else "Pressed: " + pressedControllerButtons.joinToString(" + ")
    }

    private fun readBiosBytes(uri: Uri): ByteArray? =
        contentResolver.openInputStream(uri)?.use { it.readBytes() }

    private fun loadBiosIntoCore(bytes: ByteArray): Boolean =
        nativeLoadBios(bytes) && nativeBiosLoaded()

    private fun validateBios(bytes: ByteArray): String? {
        val expectedSize = 512 * 1024
        if (bytes.size != expectedSize) {
            return "Invalid BIOS size: ${bytes.size} bytes. Expected exactly 524,288 bytes (524 KB / 512 KiB)."
        }
        if (bytes.all { it == 0.toByte() } || bytes.all { (it.toInt() and 0xFF) == 0xFF }) {
            return "The file contains only repeated empty data and does not look like a BIOS image."
        }
        return null
    }

    private fun detectBiosRegion(bytes: ByteArray): String {
        // PS1 BIOS ROMs commonly include a human-readable region string.
        // If a revision omits it, report Unknown rather than guessing from the filename.
        val romText = String(bytes, Charsets.ISO_8859_1).uppercase()
        val markers = listOf(
            "FOR JAPAN AREA" to "Japan (NTSC-J)",
            "FOR U/C AREA" to "North America (NTSC-U/C)",
            "FOR EUROPE AREA" to "Europe (PAL)",
            "FOR ASIA AREA" to "Asia",
            "FOR CHINA AREA" to "China"
        )
        return markers.firstOrNull { romText.contains(it.first) }?.second
            ?: "Unknown region"
    }

    private fun restoreSavedBios() {
        val saved = prefs.getString("bios_uri", null) ?: return
        val uri = Uri.parse(saved)
        try {
            val bytes = readBiosBytes(uri)
            val error = if (bytes == null) "Android could not read the saved BIOS file." else validateBios(bytes)
            if (error != null || bytes == null || !loadBiosIntoCore(bytes)) {
                biosInfo.text = "BIOS: saved file unavailable or failed to load"
                status.text = error ?: "Could not load saved BIOS into native core"
            } else {
                val region = detectBiosRegion(bytes)
                biosInfo.text = "BIOS: $region"
                status.text = "BIOS loaded • Region: $region • PS1 boot screen is not started"
            }
        } catch (e: Exception) {
            biosInfo.text = "BIOS: saved file unavailable"
            status.text = e.message ?: "Could not restore saved BIOS"
        }
    }

    private fun explainFileAccess(requestCode: Int, mime: String) {
        AlertDialog.Builder(this).setTitle("File access")
            .setMessage("NEXUS-PS needs permission to read the file you select. Android grants access only to the selected file.")
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Continue") { _, _ -> openPicker(requestCode, mime) }.show()
    }

    private fun openPicker(requestCode: Int, mime: String) {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE); type = mime
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)
        }
        startActivityForResult(intent, requestCode)
    }

    private fun chooseGamesFolder() {
        AlertDialog.Builder(this).setTitle("Choose PS1 games folder")
            .setMessage("Choose the main folder that contains your PS1 games. Android will ask you to grant NEXUS-PS access to this folder. The app will scan its subfolders too and read game files without copying them.")
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Choose") { _, _ ->
                val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)
                }
                startActivityForResult(intent, pickFolder)
            }.show()
    }

    private fun gamesDirectory(): DocumentFile? {
        val saved = prefs.getString("games_tree_uri", null) ?: return null
        return DocumentFile.fromTreeUri(this, Uri.parse(saved))
    }

    private fun gameFiles(folder: DocumentFile): List<DocumentFile> {
        val found = mutableListOf<DocumentFile>()
        val visited = mutableSetOf<String>()

        fun scan(directory: DocumentFile, depth: Int) {
            if (depth > 8 || !visited.add(directory.uri.toString())) return
            for (entry in directory.listFiles()) {
                if (entry.isDirectory) {
                    scan(entry, depth + 1)
                } else if (entry.isFile &&
                    entry.name?.substringAfterLast('.', "")?.lowercase() in listOf("cue", "bin", "img", "iso")
                ) {
                    found.add(entry)
                }
            }
        }

        scan(folder, 0)
        // Hide BIN tracks already represented by their CUE sheet.
        val referencedBins = found.filter {
            it.name?.substringAfterLast('.', "")?.equals("cue", true) == true
        }.flatMap { cue ->
            try {
                contentResolver.openInputStream(cue.uri)?.bufferedReader()?.useLines { lines ->
                    lines.mapNotNull { line ->
                        val trimmed = line.trim()
                        if (!trimmed.startsWith("FILE ", true)) null
                        else if (trimmed.length > 5 && trimmed[5] == '"')
                            trimmed.substringAfter('"').substringBefore('"').substringAfterLast('/')
                        else trimmed.substringAfter("FILE", "").trim().substringBefore(' ').substringAfterLast('/')
                    }.toList()
                } ?: emptyList()
            } catch (_: Exception) { emptyList() }
        }.map { it.lowercase() }.toSet()
        return found.filter { file ->
            val extension = file.name?.substringAfterLast('.', "")?.lowercase()
            extension != "bin" || file.name?.lowercase() !in referencedBins
        }.sortedBy { it.name?.lowercase() ?: "" }
    }

    private fun refreshFolderInfo() {
        val folder = gamesDirectory()
        val count = if (folder != null && folder.exists()) gameFiles(folder).size else 0
        folderInfo.text = if (folder != null && folder.exists())
            "Games folder: " + (folder.name ?: "Selected") + " • " + count + " game file(s) found"
        else "Games folder: not selected"
    }

    private fun openGameLibrary() {
        val folder = gamesDirectory()
        if (folder == null || !folder.exists()) {
            AlertDialog.Builder(this).setTitle("Connect your games folder")
                .setMessage("Choose your main PS1 games folder once. NEXUS-PS will scan it and show the games here.")
                .setNegativeButton("Cancel", null)
                .setPositiveButton("Choose folder") { _, _ -> chooseGamesFolder() }.show()
            return
        }
        val files = gameFiles(folder)
        if (files.isEmpty()) {
            AlertDialog.Builder(this).setTitle("No PS1 files found")
                .setMessage("No CUE, BIN, IMG or ISO files were found in this folder or its subfolders. Choose the parent folder that contains your PS1 games.")
                .setPositiveButton("OK", null).show()
            return
        }
        val labels = files.map { file ->
            val extension = file.name?.substringAfterLast('.', "")?.lowercase()
            val type = if (extension == "cue") "CUE/BIN" else extension?.uppercase() ?: "PS1"
            "▶  " + (file.name ?: "PS1 game") + "   •   " + type
        }.toTypedArray()
        AlertDialog.Builder(this).setTitle("NEXUS-PS • Game library")
            .setItems(labels) { _, index -> loadGameFromFolder(files[index]) }
            .setNegativeButton("Close", null).show()
    }

    private data class CueFileGroup(
        val filename: String,
        val file: DocumentFile,
        val sectorSize: Int,
        val firstTrackNumber: Int
    )

    private data class CueLine(
        val text: String,
        val groupIndex: Int = -1,
        val indexFrames: Int = -1,
        val isIndex01: Boolean = false,
        val trackNumber: Int = -1
    )

    private fun parseCueTime(value: String): Int {
        val match = Regex("""^(\d+):(\d{2}):(\d{2})$""").matchEntire(value.trim())
            ?: throw IllegalStateException("Invalid CUE timestamp: $value")
        val minutes = match.groupValues[1].toInt()
        val seconds = match.groupValues[2].toInt()
        val frames = match.groupValues[3].toInt()
        if (seconds >= 60 || frames >= 75) throw IllegalStateException("Invalid CUE timestamp: $value")
        return (minutes * 60 + seconds) * 75 + frames
    }

    private fun formatCueTime(frames: Int): String {
        val safe = frames.coerceAtLeast(0)
        val minutes = safe / (60 * 75)
        val seconds = (safe / 75) % 60
        val remainder = safe % 75
        return "%02d:%02d:%02d".format(java.util.Locale.US, minutes, seconds, remainder)
    }

    private fun loadCueWithSiblingFiles(cueFile: DocumentFile): Boolean {
        val cueText = contentResolver.openInputStream(cueFile.uri)?.use {
            it.readBytes().toString(Charsets.UTF_8).removePrefix("\uFEFF")
        } ?: throw IllegalStateException("Cannot read CUE file")

        val siblings = cueFile.parentFile?.listFiles()?.filter { it.isFile }
            ?: throw IllegalStateException("Cannot list files beside the CUE sheet")
        fun findSibling(name: String): DocumentFile {
            val wanted = name.substringAfterLast('/').substringAfterLast('\\').trim()
            return siblings.firstOrNull {
                (it.name ?: "").equals(wanted, ignoreCase = true)
            } ?: throw IllegalStateException("CUE references '$wanted', but that file is not in the selected folder")
        }

        val groups = mutableListOf<CueFileGroup>()
        val parsedLines = mutableListOf<CueLine>()
        var activeGroup = -1
        var activeTrack = -1
        val filePattern = Regex("""^\s*FILE\s+(?:"([^"]+)"|(.+?))\s+([A-Za-z0-9/]+)\s*$""", RegexOption.IGNORE_CASE)

        cueText.lineSequence().forEach { original ->
            val trimmed = original.trim()
            if (trimmed.isEmpty()) {
                parsedLines.add(CueLine(""))
                return@forEach
            }
            if (trimmed.startsWith("FILE ", ignoreCase = true)) {
                val match = filePattern.matchEntire(trimmed)
                    ?: throw IllegalStateException("Unsupported FILE line in CUE: $trimmed")
                val filename = (match.groupValues[1].ifBlank { match.groupValues[2] }).trim()
                val fileType = match.groupValues[3].uppercase(java.util.Locale.ROOT)
                if (fileType != "BINARY") throw IllegalStateException("Only BINARY CUE tracks are currently supported")
                val sibling = findSibling(filename)
                activeGroup = groups.size
                groups.add(CueFileGroup(filename, sibling, 0, -1))
                parsedLines.add(CueLine(""))
                return@forEach
            }
            if (trimmed.startsWith("TRACK ", ignoreCase = true)) {
                if (activeGroup < 0) throw IllegalStateException("TRACK appears before FILE in CUE")
                val parts = trimmed.split(Regex("""\s+"""))
                if (parts.size < 3) throw IllegalStateException("Invalid TRACK line: $trimmed")
                val trackNumber = parts[1].toIntOrNull()
                    ?: throw IllegalStateException("Invalid track number in CUE")
                val format = parts[2].uppercase(java.util.Locale.ROOT)
                // CD audio tracks are raw 2352-byte sectors too. Keep the
                // original TRACK line in the normalized CUE so the native
                // CD-ROM parser can distinguish AUDIO from data tracks.
                val sectorSize = when (format) {
                    "MODE1/2048" -> 2048
                    "MODE1/2352", "MODE2/2352", "AUDIO", "AUDIO/2352" -> 2352
                    else -> throw IllegalStateException("Unsupported CUE track format: $format")
                }
                val existing = groups[activeGroup]
                if (existing.sectorSize != 0 && existing.sectorSize != sectorSize)
                    throw IllegalStateException("Mixed sector sizes in one CUE are not supported yet")
                groups[activeGroup] = existing.copy(
                    sectorSize = sectorSize,
                    firstTrackNumber = if (existing.firstTrackNumber < 0) trackNumber else existing.firstTrackNumber
                )
                activeTrack = trackNumber
                parsedLines.add(CueLine(original, activeGroup, trackNumber = trackNumber))
                return@forEach
            }
            if (trimmed.startsWith("INDEX ", ignoreCase = true)) {
                val parts = trimmed.split(Regex("""\s+"""))
                if (parts.size < 3) throw IllegalStateException("Invalid INDEX line: $trimmed")
                val indexNumber = parts[1].toIntOrNull()
                    ?: throw IllegalStateException("Invalid INDEX number in CUE")
                val frames = parseCueTime(parts[2])
                parsedLines.add(CueLine(original, activeGroup, frames, indexNumber == 1, activeTrack))
                return@forEach
            }
            parsedLines.add(CueLine(original, activeGroup, trackNumber = activeTrack))
        }

        if (groups.isEmpty()) throw IllegalStateException("CUE sheet has no FILE entries")
        if (groups.any { it.sectorSize == 0 }) throw IllegalStateException("CUE contains a FILE without a supported TRACK")
        val sectorSize = groups.first().sectorSize
        if (groups.any { it.sectorSize != sectorSize })
            throw IllegalStateException("CUE uses different sector sizes across BIN files")

        val images = groups.map { group ->
            contentResolver.openInputStream(group.file.uri)?.use { it.readBytes() }
                ?: throw IllegalStateException("Cannot read BIN file: " + group.filename)
        }
        images.forEachIndexed { index, image ->
            if (image.isEmpty() || image.size % sectorSize != 0)
                throw IllegalStateException("BIN file '" + groups[index].filename + "' has an invalid size for " + sectorSize + "-byte sectors")
        }

        val totalBytes = images.sumOf { it.size.toLong() }
        if (totalBytes > 256L * 1024L * 1024L)
            throw IllegalStateException("Combined BIN files exceed the 256 MiB safety limit for this in-memory loader")
        val merged = ByteArray(totalBytes.toInt())
        var byteOffset = 0
        images.forEach { image ->
            System.arraycopy(image, 0, merged, byteOffset, image.size)
            byteOffset += image.size
        }
        // Calculate each BIN group's sector offset before releasing the source arrays.
        // Clearing images earlier makes images[index] below throw and abort CUE loading.
        val groupSectorOffsets = LongArray(groups.size)
        var cumulativeSectors = 0L
        groups.forEachIndexed { index, _ ->
            groupSectorOffsets[index] = cumulativeSectors
            cumulativeSectors += images[index].size / sectorSize
        }

        // Release the individual BIN arrays before JNI allocates its native buffer.
        (images as? MutableList<ByteArray>)?.clear()

        val outputCue = StringBuilder()
        outputCue.append("FILE \"nexus-merged.bin\" BINARY\n")
        parsedLines.forEach { line ->
            if (line.text.isBlank()) return@forEach
            if (line.isIndex01) {
                val group = groups[line.groupIndex]
                val firstTrackInGroup = line.trackNumber == group.firstTrackNumber
                val localFrames = if (line.groupIndex > 0) line.indexFrames + 150 else line.indexFrames
                val globalFrames = groupSectorOffsets[line.groupIndex] + localFrames
                outputCue.append("INDEX 01 ").append(formatCueTime(globalFrames.coerceAtMost(Int.MAX_VALUE.toLong()).toInt())).append('\n')
            } else {
                outputCue.append(line.text.trim()).append('\n')
            }
        }

        val loaded = nativeLoadDiscCue(outputCue.toString(), "nexus-merged.bin", merged)
        if (!loaded) throw IllegalStateException("PS1 CD-ROM core rejected the normalized CUE/BIN image")
        discInfo.text = "Disc loaded: " + (cueFile.name ?: "CUE") + " • " + groups.size + " BIN file(s)"
        status.text = "CUE/BIN mounted • " + groups.size + " data file(s) combined • Ready to start emulation"
        return true
    }

    private fun loadGameFromFolder(file: DocumentFile) {
        if (!nativeBiosLoaded()) {
            status.text = "Load a valid PS1 BIOS before loading a game."
            return
        }
        val name = file.name ?: "game"
        val extension = name.substringAfterLast('.', "").lowercase()
        try {
            status.text = "Reading " + name + "..."
            if (extension == "cue") {
                loadCueWithSiblingFiles(file)
            } else {
                val image = contentResolver.openInputStream(file.uri)?.use { it.readBytes() }
                    ?: throw IllegalStateException("Cannot read game image")
                if (image.size < 2048 || (image.size % 2352 != 0 && image.size % 2048 != 0))
                    throw IllegalStateException("Unsupported disc image size")
                if (!nativeLoadDiscImage(image)) throw IllegalStateException("PS1 CD-ROM core rejected this image")
                discInfo.text = "Disc loaded: " + name
                status.text = "Disc image mounted • Ready to start emulation"
            }
        } catch (e: Exception) {
            status.text = "Game load failed: " + (e.message ?: "unknown error")
            AlertDialog.Builder(this).setTitle("Could not load game")
                .setMessage(e.message ?: "Unknown file access error")
                .setPositiveButton("OK", null).show()
        }
    }

    private fun displayName(uri: Uri): String {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
            if (cursor.moveToFirst()) return cursor.getString(0) ?: "game-file"
        }
        return uri.lastPathSegment?.substringAfterLast('/') ?: "game-file"
    }

    private fun copyIntoGamesFolder(uri: Uri): String {
        val folder = gamesDirectory() ?: throw IllegalStateException("Games folder is unavailable")
        val name = displayName(uri)
        val target = folder.createFile(contentResolver.getType(uri) ?: "application/octet-stream", name)
            ?: throw IllegalStateException("Cannot create " + name)
        val input = contentResolver.openInputStream(uri) ?: throw IllegalStateException("Cannot read " + name)
        input.use { source ->
            val output = contentResolver.openOutputStream(target.uri, "w") ?: throw IllegalStateException("Cannot write " + name)
            output.use { destination -> source.copyTo(destination) }
        }
        return name
    }

    @Deprecated("Use Activity Result APIs in a later UI pass")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (resultCode != RESULT_OK || data == null) return

        if (requestCode == pickFolder) {
            val treeUri = data.data ?: return
            val flags = data.flags and (Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            try { contentResolver.takePersistableUriPermission(treeUri, flags) }
            catch (_: SecurityException) { status.text = "Could not keep folder permission"; return }
            prefs.edit().putString("games_tree_uri", treeUri.toString()).apply()
            status.text = if (gamesDirectory() != null) "PS1 games folder connected" else "Could not access selected folder"
            refreshFolderInfo()
            return
        }

        if (requestCode == importGames) {
            val uris = mutableListOf<Uri>()
            data.clipData?.let { clip -> for (i in 0 until clip.itemCount) uris.add(clip.getItemAt(i).uri) }
                ?: data.data?.let { uris.add(it) }
            var copied = 0
            val errors = mutableListOf<String>()
            for (uri in uris) {
                try {
                    val flags = data.flags and Intent.FLAG_GRANT_READ_URI_PERMISSION
                    if (flags != 0) contentResolver.takePersistableUriPermission(uri, flags)
                    copyIntoGamesFolder(uri)
                    copied++
                } catch (e: Exception) {
                    errors.add(displayName(uri) + ": " + (e.message ?: "copy failed"))
                }
            }
            status.text = "Copied " + copied + " file(s)" + if (errors.isNotEmpty()) " • " + errors.size + " failed" else ""
            refreshFolderInfo()
            if (errors.isNotEmpty()) AlertDialog.Builder(this).setTitle("Some files were not copied")
                .setMessage(errors.joinToString("\n")).setPositiveButton("OK", null).show()
            return
        }

        val uri = data.data ?: return
        val granted = data.flags and Intent.FLAG_GRANT_READ_URI_PERMISSION
        if (granted != 0) try { contentResolver.takePersistableUriPermission(uri, granted) } catch (_: SecurityException) { }
        val name = displayName(uri)
        when (requestCode) {
            pickBios -> {
                status.text = "Checking BIOS file..."
                val bytes = try { readBiosBytes(uri) } catch (e: Exception) {
                    status.text = e.message ?: "Could not read this file."
                    null
                }
                val error = if (bytes == null) "Android could not read this file." else validateBios(bytes)
                if (error != null) {
                    prefs.edit().remove("bios_uri").apply()
                    biosInfo.text = "BIOS: invalid file"
                    status.text = "BIOS validation failed"
                    AlertDialog.Builder(this).setTitle("Invalid PS1 BIOS")
                        .setMessage(error)
                        .setPositiveButton("OK", null).show()
                } else {
                    val loaded = try { bytes != null && loadBiosIntoCore(bytes) } catch (_: Exception) { false }
                    if (loaded && bytes != null) {
                        val region = detectBiosRegion(bytes)
                        prefs.edit().putString("bios_uri", uri.toString()).apply()
                        biosInfo.text = "BIOS: $region • $name"
                        status.text = "BIOS loaded successfully • Region: $region"
                    } else {
                        prefs.edit().remove("bios_uri").apply()
                        biosInfo.text = "BIOS: validated but native loading failed"
                        status.text = "The BIOS passed file checks but could not be loaded by the core"
                    }
                }
            }
            pickDisc -> {
                val pendingCue = pendingCueText
                if (pendingCue == null && name.substringAfterLast('.', "").equals("cue", true)) {
                    val cueText = try { readBiosBytes(uri)?.toString(Charsets.UTF_8) } catch (_: Exception) { null }
                    val referencedBin = cueText?.lineSequence()?.mapNotNull { line ->
                        val trimmed = line.trim()
                        if (!trimmed.startsWith("FILE ", true)) null
                        else if (trimmed.length > 5 && trimmed[5] == '"') trimmed.substringAfter('"').substringBefore('"')
                        else trimmed.substringAfter("FILE", "").trim().substringBefore(' ')
                    }?.firstOrNull { it.isNotBlank() }
                    if (cueText == null || referencedBin == null) {
                        discInfo.text = "Disc: invalid CUE sheet"
                        status.text = "Could not find a FILE entry in this CUE sheet."
                    } else {
                        pendingCueText = cueText
                        pendingCueBinName = referencedBin.substringAfterLast('/')
                        status.text = "CUE loaded. Now choose its BIN file: $pendingCueBinName"
                        explainFileAccess(pickDisc, "*/*")
                    }
                    return
                }
                status.text = "Reading disc image..."
                val image = try { readBiosBytes(uri) } catch (e: Exception) {
                    status.text = e.message ?: "Could not read disc image"
                    null
                }
                val expectedBin = pendingCueBinName
                if (pendingCue != null && expectedBin != null && !name.equals(expectedBin, true)) {
                    pendingCueText = null
                    pendingCueBinName = null
                    discInfo.text = "Disc: wrong BIN selected"
                    status.text = "Expected $expectedBin but selected $name. Choose the CUE again."
                } else if (image == null) {
                    pendingCueText = null
                    pendingCueBinName = null
                    discInfo.text = "Disc: could not read file"
                    status.text = "Disc image read failed"
                } else if (image.size < 2048 || (image.size % 2352 != 0 && image.size % 2048 != 0)) {
                    pendingCueText = null
                    pendingCueBinName = null
                    discInfo.text = "Disc: invalid image"
                    status.text = "Unsupported disc image size. Expected raw 2352-byte or cooked 2048-byte sectors."
                } else if (!nativeBiosLoaded()) {
                    pendingCueText = null
                    pendingCueBinName = null
                    discInfo.text = "Disc: selected, BIOS required"
                    status.text = "Load a valid PS1 BIOS before loading a game."
                } else {
                    val loaded = if (pendingCue != null) nativeLoadDiscCue(pendingCue, name, image)
                                 else nativeLoadDiscImage(image)
                    pendingCueText = null
                    pendingCueBinName = null
                    if (loaded) {
                        discInfo.text = "Disc loaded: $name • ${image.size / 1024 / 1024} MiB"
                        status.text = if (pendingCue != null) "CUE/BIN disc mounted in PS1 CD-ROM core"
                                      else "BIN disc image loaded into PS1 CD-ROM core"
                    } else {
                        discInfo.text = "Disc: core rejected image"
                        status.text = "The CD-ROM core could not mount this image."
                    }
                }
            }
        }
    }
}
