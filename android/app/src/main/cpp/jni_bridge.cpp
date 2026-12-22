// JNI bindings for dev.nightshot.throughputbench.BenchmarkNative. All logic
// lives in the shared engine (core/); this file only marshals strings.
#include <jni.h>
#include "insomniac/insomniac.h"
#include "../../../../../frontend/insomniac_sysinfo.hpp"  // relative: tools/ and tests/ include this file
#ifdef __ANDROID__
#include <android/native_window_jni.h>
#include "insomniac/insomniac_gpu.h"
#endif

namespace {
jstring take(JNIEnv* env, char* json) {
    jstring result = env->NewStringUTF(json ? json : "{}");
    ins_free(json);
    return result;
}
} // namespace

#define INS_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_dev_nightshot_throughputbench_BenchmarkNative_##name

INS_JNI(jstring, getCpuInfo)(JNIEnv* env, jobject) { return take(env, ins_get_cpu_info()); }
INS_JNI(jstring, getMemoryInfo)(JNIEnv* env, jobject) { return take(env, ins_get_memory_info()); }

INS_JNI(jstring, runWorkload)(JNIEnv* env, jobject, jint workload, jint threads, jint warmupMs,
                             jint durationMs, jint targetCpu) {
    return take(env, ins_run_workload(workload, threads, warmupMs, durationMs, targetCpu));
}

INS_JNI(void, beginSingleCoreSuite)(JNIEnv*, jobject) { ins_begin_single_core_suite(); }
INS_JNI(jint, getSingleCoreSuiteProgress)(JNIEnv*, jobject) { return ins_get_single_core_suite_progress(); }
INS_JNI(void, cancelSingleCoreSuite)(JNIEnv*, jobject) { ins_cancel_single_core_suite(); }

INS_JNI(jstring, runSingleCoreSuite)(JNIEnv* env, jobject, jint targetCpu, jint warmupMs, jint durationMs,
                                    jint interTestCooldownMs) {
    return take(env, ins_run_single_core_suite(targetCpu, warmupMs, durationMs, interTestCooldownMs));
}

INS_JNI(jstring, profileCore)(JNIEnv* env, jobject, jint cpu, jint warmupMs, jint sampleMs, jint repetitions) {
    return take(env, ins_profile_core(cpu, warmupMs, sampleMs, repetitions));
}

INS_JNI(jstring, profileAllPossibleCores)(JNIEnv* env, jobject, jint warmupMs, jint sampleMs, jint repetitions,
                                         jint activationMs) {
    return take(env, ins_profile_all_possible_cores(warmupMs, sampleMs, repetitions, activationMs));
}

INS_JNI(jstring, runMemoryWorkload)(JNIEnv* env, jobject, jint kernel, jint threads, jint durationMs,
                                   jint targetCpu, jlong arrayBytes, jboolean perThreadArrays) {
    return take(env, ins_run_memory_workload(kernel, threads, durationMs, targetCpu, arrayBytes,
                                             perThreadArrays == JNI_TRUE ? 1 : 0));
}

INS_JNI(jstring, resultProof)(JNIEnv* env, jobject, jstring seed) {
    const char* text = env->GetStringUTFChars(seed, nullptr);
    jstring result = take(env, ins_result_proof(text));
    env->ReleaseStringUTFChars(seed, text);
    return result;
}

// The "system" object of result files; board and firmware come from Build (no DMI on phones).
INS_JNI(jstring, systemDetails)(JNIEnv* env, jobject, jstring board, jstring firmware) {
    insfe::SystemDetails s = insfe::collect_system_details();
    const char* b = env->GetStringUTFChars(board, nullptr);
    const char* f = env->GetStringUTFChars(firmware, nullptr);
    if (b && *b) s.board = b;
    if (f && *f) s.firmware = f;
    env->ReleaseStringUTFChars(board, b);
    env->ReleaseStringUTFChars(firmware, f);
    return env->NewStringUTF(insfe::system_json(s, "    ").c_str());
}

INS_JNI(jstring, runLatencyPoint)(JNIEnv* env, jobject, jint targetCpu, jlong bytes) {
    return take(env, ins_run_latency_point(targetCpu, bytes));
}

#ifdef __ANDROID__  // host tests compile this file without the GPU library
INS_JNI(void, setGpuApi)(JNIEnv*, jobject, jint api) { ins_gpu_set_api(api); }
INS_JNI(jint, getGpuApi)(JNIEnv*, jobject) { return ins_gpu_get_api(); }
INS_JNI(jstring, getGpuScoreVersion)(JNIEnv* env, jobject) { return env->NewStringUTF(ins_gpu_score_version()); }
INS_JNI(jstring, getGpuInfo)(JNIEnv* env, jobject) { return take(env, ins_gpu_get_info()); }
INS_JNI(jint, getGpuProgress)(JNIEnv*, jobject) { return ins_gpu_get_progress(); }
INS_JNI(void, cancelGpu)(JNIEnv*, jobject) { ins_gpu_cancel(); }

// surface == null renders offscreen (scored); a Surface presents to it (Watch mode).
INS_JNI(jstring, runGpuScene)(JNIEnv* env, jobject, jint width, jint height, jint warmupMs, jint durationMs,
                             jobject surface) {
    ANativeWindow* window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    jstring result = take(env, ins_gpu_run_scene(-1, width, height, warmupMs, durationMs, window ? 1 : 0, window, nullptr));
    if (window) ANativeWindow_release(window);
    return result;
}

INS_JNI(jstring, runGpuTest)(JNIEnv* env, jobject, jint test, jint warmupMs, jint durationMs) {
    return take(env, ins_gpu_run_test(test, -1, warmupMs, durationMs));
}
INS_JNI(jint, getGpuTestCount)(JNIEnv*, jobject) { return INS_GPU_TEST_COUNT; }
INS_JNI(jstring, getGpuTestName)(JNIEnv* env, jobject, jint test) { return env->NewStringUTF(ins_gpu_test_name(test)); }
INS_JNI(jstring, getGpuTestUnit)(JNIEnv* env, jobject, jint test) { return env->NewStringUTF(ins_gpu_test_unit(test)); }
INS_JNI(jdouble, gpuScore)(JNIEnv*, jobject, jint test, jdouble throughput) { return ins_gpu_score(test, throughput); }
#endif
