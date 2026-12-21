/* Insomniac GPU benchmark: C API. Results are heap-allocated JSON strings;
 * release them with ins_free() from insomniac.h. */
#ifndef INSOMNIAC_GPU_H
#define INSOMNIAC_GPU_H

#ifdef __cplusplus
extern "C" {
#endif

/* Scoring generation for GPU tests (separate from the CPU score). */
#define INS_GPU_SCORE_VERSION "GPU-0.2"

/* Graphics API for every call below. Both run the same tests and shaders and
 * are scored against the same reference, so their results compare directly.
 *   Vulkan 1.1 (default)
 *   OpenGL ES 3.1 on Android, OpenGL 4.3 core on desktops */
#define INS_GPU_API_VULKAN 0
#define INS_GPU_API_OPENGL 1
/* OpenGL ES 3.0 on Android, OpenGL 3.3 core on desktops: for GPUs and drivers
 * without ES 3.1 / GL 4.3. No compute shaders: the compute test is reported as
 * unsupported, the scene's bloom and sun shafts run as fragment passes, and the
 * GPU score (five tests) carries its own score version. */
#define INS_GPU_API_GL3 2
#define INS_GPU_API_COUNT 3
void ins_gpu_set_api(int api);
int ins_gpu_get_api(void);
const char* ins_gpu_api_name(int api); /* "Vulkan", "OpenGL ES" / "OpenGL", "OpenGL ES 3.0" / "OpenGL 3.3" */
/* Score version of results on the selected API: INS_GPU_SCORE_VERSION, or
 * INS_GPU_SCORE_VERSION "-GL3" for INS_GPU_API_GL3. */
const char* ins_gpu_score_version(void);

/* Devices for the selected API: {"ok":true,"api":"vulkan"|"opengl","devices":[...]}
 * or ok:false with an error. OpenGL reports the one device its context runs on. */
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

/* The GPU suite: six subtests, each reporting units per second like the CPU
 * workloads. 0 geometry (triangles/s), 1 texture & fill (texels/s),
 * 2 shader math (pixels/s), 3 compute (interactions/s), 4 bandwidth
 * (bytes/s), 5 the Sakura scene offscreen at 1920x1080 (frames/s). */
#define INS_GPU_TEST_COUNT 6
const char* ins_gpu_test_id(int test);
const char* ins_gpu_test_name(int test);
const char* ins_gpu_test_unit(int test);

/* Run one subtest offscreen. Result: {"ok":..,"throughput":<units/s>,...};
 * {"ok":false,"unsupported":true,...} when the selected API cannot run it. */
char* ins_gpu_run_test(int test, int device, int warmupMs, int durationMs);

/* 1000 = Galaxy S24 Ultra; 0 if not calibrated or throughput invalid. */
double ins_gpu_score(int test, double throughput);

int ins_gpu_get_progress(void); /* 0..1000 during a run */
void ins_gpu_cancel(void);

#ifdef __cplusplus
}
#endif
#endif
