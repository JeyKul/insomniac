// Host-only test, not part of the app.
// Build (Linux, from the project root; JINC = JDK include directory):
//   Z=app/src/main/cpp/third_party/zlib
//   for f in adler32 compress crc32 deflate inffast inflate inftrees trees uncompr zutil; do
//     clang -O3 -DZ_PREFIX -w -c $Z/$f.c -o /tmp/z_$f.o; done
//   clang++ -std=c++17 -O3 -maes -msse4.1 -c app/src/main/cpp/aes_x86.cpp -o /tmp/aes_x86.o
//   clang++ -std=c++17 -O2 -DZ_PREFIX -DINSOMNIAC_HAVE_AES_HW=1 -I$Z -Iapp/src/main/cpp
//     -I$JINC -I$JINC/linux -DNEW_ENGINE
//     -DENGINE_PATH='"app/src/main/cpp/benchmark_engine.cpp"' tests/hotplug_sim.cpp
//     /tmp/aes_x86.o /tmp/z_*.o -lpthread
// WARNING: this program takes CPUs offline through /sys/devices/system/cpu/cpuN/online.
// Run it only as root on a disposable Linux VM, never on a phone or a shared machine.
// The "cpuset" mode expects to be started inside a cpuset cgroup limited to CPUs 0-2.
// Real hotplug / cpuset simulation on the build VM (root, real Linux kernel).
// Mode argument selects the scenario. Uses the production JNI entry points.
#include ENGINE_PATH
#include <iostream>
#include <fstream>
#include <stdexcept>

namespace {
std::string g_last;
jstring JNICALL fakeNewStringUTF(JNIEnv*, const char* v) { g_last = v ? v : ""; return reinterpret_cast<jstring>(&g_last); }
template <typename F> std::string jni(F&& f) {
    JNINativeInterface_ fns{}; fns.NewStringUTF = fakeNewStringUTF; JNIEnv env{&fns};
    jstring v = f(&env, nullptr); return *reinterpret_cast<std::string*>(v);
}
void setOnline(int cpu, bool on) {
    std::ofstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/online");
    f << (on ? "1" : "0");
}
std::string field(const std::string& j, const std::string& k) {
    size_t a = j.find("\"" + k + "\":"); if (a == std::string::npos) return "?";
    a += k.size() + 3; size_t b = a; int depth = 0;
    while (b < j.size()) { char c = j[b]; if (c == '[') depth++; if (c == ']') { if (depth == 0) break; depth--; if (depth == 0) { b++; break; } }
        if (depth == 0 && (c == ',' || c == '}')) break; b++; }
    return j.substr(a, b - a);
}
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "sc_offline_then_wake") {
        // Target CPU 3 starts offline; a 'governor' brings it online 600 ms later.
        setOnline(3, false);
        std::thread gov([] { std::this_thread::sleep_for(std::chrono::milliseconds(600)); setOnline(3, true); });
        Java_dev_nightshot_throughputbench_BenchmarkNative_beginSingleCoreSuite(nullptr, nullptr);
        std::string r = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runSingleCoreSuite(e, o, 3, 200, 300, 1); });
        gov.join();
        std::cout << "ok=" << field(r, "ok") << " targetWasOffline(first)=" << field(r, "targetWasOffline")
                  << " wakeMs(first)=" << field(r, "wakeMs") << " helpers=" << field(r, "wakeHelperThreads") << "\n";
        std::cout << r.substr(0, 600) << "\n";
    } else if (mode == "sc_unplug_mid_run") {
        // CPU 3 is hot-unplugged for 700 ms in the middle of the suite and
        // back online afterwards (thermal/hotplug governor behaviour).
        setOnline(3, true);
        std::thread gov([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500)); setOnline(3, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(700)); setOnline(3, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(1500)); setOnline(3, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(300)); setOnline(3, true);
        });
        Java_dev_nightshot_throughputbench_BenchmarkNative_beginSingleCoreSuite(nullptr, nullptr);
        std::string r = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runSingleCoreSuite(e, o, 3, 200, 300, 1); });
        gov.join();
        size_t repinTotal = 0, pos = 0;
        while ((pos = r.find("\"repins\":", pos)) != std::string::npos) { repinTotal += std::stoul(r.substr(pos + 9)); pos += 9; }
        size_t disc = 0; pos = 0;
        while ((pos = r.find("\"discardedSlices\":", pos)) != std::string::npos) { disc += std::stoul(r.substr(pos + 18)); pos += 18; }
        std::cout << "ok=" << field(r, "ok") << " lanes_ok=" << [&]{ size_t c=0,q=0; while((q=r.find("\"ok\":true",q))!=std::string::npos){++c;q+=9;} return c; }() << " repins=" << repinTotal << " discardedSlices=" << disc << "\n";
    } else if (mode == "mc_offline_cpu") {
        // CPU 2 offline for the whole run, nothing brings it back: partial run.
        setOnline(2, false);
        std::string r = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(e, o, 3, 4, 500, 2000, -1); });
        setOnline(2, true);
        std::cout << "ok=" << field(r, "ok") << " partial=" << field(r, "partial") << " targetCpus=" << field(r, "targetCpus")
                  << " unavailable=" << field(r, "unavailableCpus") << " activationMs=" << field(r, "activationMs")
                  << " threadsUsed=" << field(r, "threadsUsed") << " coresExpected=" << field(r, "coresExpected") << "\n";
    } else if (mode == "mc_offline_then_wake") {
        setOnline(2, false);
        std::thread gov([] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); setOnline(2, true); });
        std::string r = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(e, o, 3, 4, 500, 2000, -1); });
        gov.join();
        std::cout << "ok=" << field(r, "ok") << " partial=" << field(r, "partial") << " targetCpus=" << field(r, "targetCpus")
                  << " activationMs=" << field(r, "activationMs") << " placementEvents=" << field(r, "placementEvents") << "\n";
    } else if (mode == "mc_unplug_mid_run") {
        std::thread gov([] { std::this_thread::sleep_for(std::chrono::milliseconds(1200)); setOnline(1, false);
                             std::this_thread::sleep_for(std::chrono::milliseconds(500)); setOnline(1, true); });
        std::string r = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(e, o, 3, 4, 500, 2000, -1); });
        gov.join();
        std::cout << "ok=" << field(r, "ok") << " partial=" << field(r, "partial") << " placementEvents=" << field(r, "placementEvents")
                  << " executionCpusEnd=" << field(r, "executionCpusEnd") << "\n";
    } else if (mode == "cpuset") {
        // Run inside a cpuset cgroup limited to CPUs 0-2: CPU 3 is online but
        // restricted. MC must use 0-2 (partial), SC on 3 must report restricted.
        std::string r = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(e, o, 3, 4, 500, 2000, -1); });
        std::cout << "MC ok=" << field(r, "ok") << " partial=" << field(r, "partial") << " targetCpus=" << field(r, "targetCpus")
                  << " restricted=" << field(r, "restrictedCpus") << " activationMs=" << field(r, "activationMs") << "\n";
        std::string s = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(e, o, 3, 1, 200, 500, 3); });
        std::cout << "SC(3) ok=" << field(s, "ok") << " error=" << field(s, "error") << "\n";
#ifdef NEW_ENGINE
        std::string m = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_runMemoryWorkload(e, o, 3, 4, 300, -1, 1 << 20, JNI_FALSE); });
        std::cout << "MEM ok=" << field(m, "ok") << " targetCpus=" << field(m, "targetCpus") << " restricted=" << field(m, "restrictedCpus") << "\n";
        std::string p = jni([](JNIEnv* e, jobject o) { return Java_dev_nightshot_throughputbench_BenchmarkNative_profileAllPossibleCores(e, o, 60, 160, 3, 2500); });
        std::cout << "PREBENCH ok=" << field(p, "ok") << " activationMs=" << field(p, "activationMs") << " profiled=" << field(p, "profiledCount") << " :: " << p.substr(0, 300) << "\n";
#endif
    }
    setOnline(1, true); setOnline(2, true); setOnline(3, true);
    return 0;
}
