// Host driver: call the multi-core and single-core JNI entry points and print raw JSON.
//   hotplug_probe multi <workload>      runWorkload(..., targetCpu=-1)
//   hotplug_probe single <workload> <cpu>
//   hotplug_probe suite <cpu>           runSingleCoreSuite with short lanes
#include "../core/src/engine.cpp"
#include "../android/app/src/main/cpp/jni_bridge.cpp"
#include <cstdio>
#include <string>

static std::string g_last;
static jstring JNICALL fakeNewStringUTF(JNIEnv*, const char* v) { g_last = v ? v : ""; return reinterpret_cast<jstring>(&g_last); }

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: %s multi|single|suite ...\n", argv[0]); return 2; }
    JNINativeInterface_ fns{};
    fns.NewStringUTF = fakeNewStringUTF;
    JNIEnv env{&fns};
    const std::string mode = argv[1];
    if (mode == "multi")
        Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(&env, nullptr, std::atoi(argv[2]), 1, 200, 2000, -1);
    else if (mode == "single" && argc > 3)
        Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(&env, nullptr, std::atoi(argv[2]), 1, 200, 2000, std::atoi(argv[3]));
    else if (mode == "suite") {
        Java_dev_nightshot_throughputbench_BenchmarkNative_beginSingleCoreSuite(&env, nullptr);
        Java_dev_nightshot_throughputbench_BenchmarkNative_runSingleCoreSuite(&env, nullptr, std::atoi(argv[2]), 50, 100, 0);
    } else return 2;
    std::printf("%s\n", g_last.c_str());
    return 0;
}
