/* Insomniac GPU benchmark: C API. Results are heap-allocated JSON strings;
 * release them with ins_free() from insomniac.h. */
#ifndef INSOMNIAC_GPU_H
#define INSOMNIAC_GPU_H

#ifdef __cplusplus
extern "C" {
#endif

/* Scoring generation for GPU tests (separate from the CPU score). */
#define INS_GPU_SCORE_VERSION "GPU-0.1-UNCALIBRATED"

/* Available Vulkan devices: {"ok":true,"api":"vulkan","devices":[...]} or ok:false with an error. */
char* ins_gpu_get_info(void);

/* Render the Sakura scene.
 *   device       index from ins_gpu_get_info, or -1 for the default (discrete GPU first)
 *   width/height internal render resolution (the score uses 1920x1080)
 *   onscreen     0: render to an offscreen image (scored; no vsync, no compositor)
 *                1: present to a window (the engine opens one unless nativeWindow is given;
 *                   on Android pass an ANativeWindow*). Not comparable across systems.
 *   dumpPath     optional: write the frame at index 300 as a PPM image (offscreen only) */
char* ins_gpu_run_scene(int device, int width, int height, int warmupMs, int durationMs,
                        int onscreen, void* nativeWindow, const char* dumpPath);

int ins_gpu_get_progress(void); /* 0..1000 during ins_gpu_run_scene */
void ins_gpu_cancel(void);

#ifdef __cplusplus
}
#endif
#endif
