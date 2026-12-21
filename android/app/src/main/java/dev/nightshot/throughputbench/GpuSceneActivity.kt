package dev.nightshot.throughputbench

import android.app.Activity
import android.os.Bundle
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager

/**
 * Watch mode: the Sakura scene presented full screen with the engine's fps
 * overlay. Limited by the display refresh, so it is never scored.
 */
class GpuSceneActivity : Activity(), SurfaceHolder.Callback {
    private var renderThread: Thread? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (android.os.Build.VERSION.SDK_INT >= 28) {
            // Draw under the camera cutout too: edge to edge.
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
        @Suppress("DEPRECATION")
        window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_FULLSCREEN or
            View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
        val view = SurfaceView(this)
        view.holder.addCallback(this)
        setContentView(view)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {}

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (renderThread != null) return
        // Internal resolution 1080 lines high at the screen's aspect ratio.
        val renderHeight = minOf(1080, minOf(width, height))
        val renderWidth = renderHeight * maxOf(width, height) / minOf(width, height)
        val surface = holder.surface
        renderThread = Thread {
            // Display priority: a background-priority render thread lands on little
            // cores and the GPU governor then never ramps up.
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY)
            BenchmarkNative.setGpuApi(intent.getIntExtra(EXTRA_API, BenchmarkNative.GPU_API_VULKAN))
            val result = BenchmarkNative.runGpuScene(renderWidth, renderHeight, 0, WATCH_MS, surface)
            android.util.Log.i("InsomniacGpu", "watch: $result")
            runOnUiThread { finish() }
        }.also { it.start() }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        // The engine must stop presenting before the surface goes away.
        BenchmarkNative.cancelGpu()
        renderThread?.join()
        renderThread = null
    }

    companion object {
        const val EXTRA_API = "gpu_api"  // BenchmarkNative.GPU_API_*
        private const val WATCH_MS = 20000  // one flight through the scene
    }
}
