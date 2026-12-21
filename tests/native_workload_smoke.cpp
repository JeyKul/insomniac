// Host smoke test for the native engine (0.9.3b). Build like this (JINC = JDK include dir):
//   Z=app/src/main/cpp/third_party/zlib
//   for f in adler32 compress crc32 deflate inffast inflate inftrees trees uncompr zutil; do
//     clang -O3 -DZ_PREFIX -w -c $Z/$f.c -o /tmp/z_$f.o; done
//   clang++ -std=c++17 -O3 -maes -msse4.1 -c app/src/main/cpp/aes_x86.cpp -o /tmp/aes_x86.o
//   clang++ -std=c++17 -O3 -ffp-contract=fast -fexceptions -DZ_PREFIX -DINSOMNIAC_HAVE_AES_HW=1
//     -I$Z -Iapp/src/main/cpp -I$JINC -I$JINC/linux tests/native_workload_smoke.cpp
//     /tmp/aes_x86.o /tmp/z_*.o -lpthread -o smoke && ./smoke
// On arm64 use aes_armv8.cpp with -march=armv8-a+crypto instead of aes_x86.cpp.
#include "../app/src/main/cpp/benchmark_engine.cpp"
#include <iostream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace {
std::string g_lastJniString;

jstring JNICALL fakeNewStringUTF(JNIEnv*, const char* value) {
    g_lastJniString = value ? value : "";
    return reinterpret_cast<jstring>(&g_lastJniString);
}

template <typename Function>
std::string invokeJni(Function&& function) {
    JNINativeInterface_ functions{};
    functions.NewStringUTF = fakeNewStringUTF;
    JNIEnv env{&functions};
    const jstring value = function(&env, nullptr);
    if (value == nullptr) throw std::runtime_error("JNI function returned null");
    return *reinterpret_cast<std::string*>(value);
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<int> parseJsonIntArray(const std::string& json, const std::string& key) {
    const std::string marker = "\"" + key + "\":[";
    const size_t start = json.find(marker);
    if (start == std::string::npos) return {};
    const size_t open = start + marker.size();
    const size_t close = json.find(']', open);
    if (close == std::string::npos) return {};
    std::vector<int> result;
    std::stringstream values(json.substr(open, close - open));
    std::string token;
    while (std::getline(values, token, ',')) {
        if (token.empty()) continue;
        result.push_back(std::stoi(token));
    }
    return result;
}

bool jsonTrue(const std::string& json, const std::string& key) {
    return json.find("\"" + key + "\":true") != std::string::npos;
}

size_t countOccurrences(const std::string& value, const std::string& needle) {
    size_t count = 0;
    size_t position = 0;
    while ((position = value.find(needle, position)) != std::string::npos) {
        ++count;
        position += needle.size();
    }
    return count;
}

bool containsPositiveNumber(const std::string& json, const std::string& key) {
    const std::string marker = "\"" + key + "\":";
    const size_t start = json.find(marker);
    if (start == std::string::npos) return false;
    const size_t numberStart = start + marker.size();
    char* end = nullptr;
    const double value = std::strtod(json.c_str() + numberStart, &end);
    return end != json.c_str() + numberStart && std::isfinite(value) && value > 0.0;
}
}

int main() {
    try {
        // FIPS-197 AES-256 known-answer test.
        const uint8_t key[32] = {
            0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
            0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
            0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
            0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f
        };
        const uint8_t plaintext[16] = {
            0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,
            0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff
        };
        const uint8_t expected[16] = {
            0x8e,0xa2,0xb7,0xca,0x51,0x67,0x45,0xbf,
            0xea,0xfc,0x49,0x90,0x4b,0x49,0x60,0x89
        };
        uint8_t roundKeys[240], ciphertext[16];
        aes256_expand_key(key, roundKeys);
        aes256_encrypt_block(plaintext, ciphertext, roundKeys);
        require(std::memcmp(ciphertext, expected, 16) == 0, "AES-256 FIPS known-answer test failed");

        // The same FIPS-197 vector through the CTR dispatcher (hardware AES
        // when this CPU has it): the counter block is chosen to equal the
        // FIPS plaintext, so encrypting zeros yields the expected ciphertext.
        const int aesImpl = detect_aes_implementation();
        {
            const uint8_t zeros[16] = {0};
            uint8_t keystream[16];
            aes256_ctr_xor(aesImpl, roundKeys, 0x7766554433221100ULL, 0x8899aabbccddeeffULL,
                           zeros, keystream, 1);
            require(std::memcmp(keystream, expected, 16) == 0,
                    "AES-256 CTR dispatcher failed the FIPS known-answer test");
            // Hardware and software CTR must agree byte-for-byte, including
            // multi-lane tails and a counter that wraps around 2^64.
            std::vector<uint8_t> input(16U * 67U);
            for (size_t i = 0; i < input.size(); ++i) input[i] = static_cast<uint8_t>(i * 131U + 7U);
            for (size_t blocks : {1U, 3U, 4U, 7U, 8U, 9U, 16U, 17U, 67U}) {
                for (uint64_t base : {0ULL, 0xFFFFFFFFFFFFFFFAULL}) {
                    std::vector<uint8_t> sw(blocks * 16U), hw(blocks * 16U);
                    aes256_ctr_xor_software(roundKeys, 0x1234ULL, base, input.data(), sw.data(), blocks);
                    aes256_ctr_xor(aesImpl, roundKeys, 0x1234ULL, base, input.data(), hw.data(), blocks);
                    require(sw == hw, "Hardware AES-256 CTR output differs from the software reference");
                }
            }
        }
        std::cout << "AES-256 CTR dispatcher (" << aes_implementation_name(aesImpl)
                  << ") FIPS + software equivalence: PASS\n";

        // The CPU-list parser must preserve sparse IDs and ranges.
        const std::vector<int> parsed = parse_cpu_list("0-3,8,10-11");
        require(parsed == std::vector<int>({0,1,2,3,8,10,11}), "CPU-list parser lost sparse IDs");

        const std::string source = make_compiler_corpus(42);
        const uint64_t compilerHash = compile_and_optimize_source(source);
        require(compilerHash != 0, "Compiler pipeline parse/optimization test failed");

        // Execute each workload through the production CpuSuiteWorkload path.
        for (int id = 0; id < kCpuSuiteWorkloadCount; ++id) {
            const auto start = Clock::now();
            const auto end = start + std::chrono::milliseconds(100);
            const uint64_t units = run_one(id, end, static_cast<uint64_t>(id + 17));
            require(units > 0, "A CPU workload returned zero completed work");
            const double elapsed = std::chrono::duration<double>(Clock::now() - start).count();
            std::cout << "workload=" << id << " units=" << units
                      << " elapsed_s=" << std::fixed << std::setprecision(3) << elapsed << "\n";
        }

        // Invoke all exported JNI functions with a minimal host-side JNIEnv.
        const std::string inventory = invokeJni(
            Java_dev_nightshot_throughputbench_BenchmarkNative_getCpuInfo);
        require(inventory.find("\"cpus\":[") != std::string::npos,
                "getCpuInfo JNI contract did not return CPU inventory JSON");

        const std::string memoryInfo = invokeJni(
            Java_dev_nightshot_throughputbench_BenchmarkNative_getMemoryInfo);
        require(containsPositiveNumber(memoryInfo, "totalRamBytes"),
                "getMemoryInfo JNI contract did not return total RAM");

        const std::vector<int> schedulableCpus = discover_runnable_cpus();
        require(!schedulableCpus.empty(), "No online CPUs are schedulable by the app task group");

        // Regression: the JNI/UI caller may inherit a one-CPU affinity mask
        // even though the app's cpuset permits more. The disposable-thread
        // discovery must expand within that cpuset and recover the same set.
        if (schedulableCpus.size() > 1) {
            cpu_set_t originalAffinity{};
            require(sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0,
                    "Could not capture affinity before narrowed-mask regression test");
            cpu_set_t narrowedAffinity;
            CPU_ZERO(&narrowedAffinity);
            CPU_SET(schedulableCpus.front(), &narrowedAffinity);
            require(sched_setaffinity(0, sizeof(narrowedAffinity), &narrowedAffinity) == 0,
                    "Could not narrow caller affinity for regression test");
            const std::vector<int> widenedDiscovery = discover_runnable_cpus();
            cpu_set_t callerAffinityAfterProbe{};
            const bool callerMaskUnchanged =
                sched_getaffinity(0, sizeof(callerAffinityAfterProbe), &callerAffinityAfterProbe) == 0 &&
                std::memcmp(&narrowedAffinity, &callerAffinityAfterProbe, sizeof(cpu_set_t)) == 0;
            const bool restored =
                sched_setaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
            require(restored, "Could not restore caller affinity after narrowed-mask test");
            require(callerMaskUnchanged,
                    "Disposable-thread discovery changed the JNI caller's affinity mask");
            require(widenedDiscovery == schedulableCpus,
                    "Disposable-thread discovery failed to recover CPUs outside caller affinity");
        }

        const int probeCpu = schedulableCpus.front();
        cpu_set_t callerAffinityBefore{};
        require(sched_getaffinity(0, sizeof(callerAffinityBefore), &callerAffinityBefore) == 0,
                "Could not capture caller affinity before core profile");
        const std::string profile = invokeJni(
            [&](JNIEnv* env, jobject object) -> jstring {
                return Java_dev_nightshot_throughputbench_BenchmarkNative_profileCore(
                    env, object, probeCpu, 60, 160, 3);
            });
        require(jsonTrue(profile, "ok") && jsonTrue(profile, "affinityRestored"),
                "Pinned core profile JNI call failed or did not restore affinity");
        cpu_set_t callerAffinityAfter{};
        require(sched_getaffinity(0, sizeof(callerAffinityAfter), &callerAffinityAfter) == 0 &&
                std::memcmp(&callerAffinityBefore, &callerAffinityAfter, sizeof(cpu_set_t)) == 0,
                "Core profiler changed the JNI caller's affinity mask");
        require(containsPositiveNumber(profile, "throughputCompiler") &&
                containsPositiveNumber(profile, "throughputAes") &&
                containsPositiveNumber(profile, "throughputSgemm"),
                "Core profile JNI call returned incomplete workload rates");
        require(containsPositiveNumber(profile, "cpuBusyPercent"),
                "Core profile JNI call omitted CPU-busy measurement");

        // The new prebench must start one independently measured worker per
        // supplied possible CPU, with an activation phase shared by all workers.
        const size_t parallelWorkerCount = std::min<size_t>(2, schedulableCpus.size());
        const std::vector<int> parallelProbeCpus(
            schedulableCpus.begin(), schedulableCpus.begin() + parallelWorkerCount);
        const std::string simultaneousPrebench = run_simultaneous_core_prebench_json(
            parallelProbeCpus, 60, 160, 3, 500, "host_test");
        require(jsonTrue(simultaneousPrebench, "ok"),
                "Simultaneous all-core prebench did not complete");
        require(simultaneousPrebench.find("\"possibleCpuCount\":" +
                    std::to_string(parallelWorkerCount)) != std::string::npos,
                "Simultaneous prebench did not use every supplied possible CPU");
        require(simultaneousPrebench.find("\"workerCount\":" +
                    std::to_string(parallelWorkerCount)) != std::string::npos,
                "Simultaneous prebench did not create one worker per possible CPU");
        for (int cpu : parallelProbeCpus) {
            const std::string cpuMarker = "\"id\":" + std::to_string(cpu);
            const size_t cpuStart = simultaneousPrebench.find(cpuMarker);
            require(cpuStart != std::string::npos,
                    "Simultaneous prebench omitted an individually scored CPU");
            const size_t cpuEnd = simultaneousPrebench.find('}', cpuStart);
            require(cpuEnd != std::string::npos, "Simultaneous prebench emitted a malformed CPU result");
            const std::string cpuResult = simultaneousPrebench.substr(cpuStart, cpuEnd - cpuStart + 1);
            require(jsonTrue(cpuResult, "ok") && jsonTrue(cpuResult, "affinityRestored"),
                    "Simultaneous prebench did not produce a valid independent profile");
            require(cpuResult.find("\"executionCpuStart\":" + std::to_string(cpu)) != std::string::npos &&
                    cpuResult.find("\"executionCpuEnd\":" + std::to_string(cpu)) != std::string::npos,
                    "Simultaneous prebench did not independently pin a worker to its target CPU");
            require(containsPositiveNumber(cpuResult, "throughputCompiler") &&
                    containsPositiveNumber(cpuResult, "throughputAes") &&
                    containsPositiveNumber(cpuResult, "throughputSgemm"),
                    "Simultaneous prebench omitted an individual CPU's workload scores");
        }
        std::cout << "Simultaneous all-possible-CPU prebench (" << parallelWorkerCount
                  << " workers, independent per-core scores): PASS\n";

        const size_t busyMarker = profile.find("\"cpuBusyPercent\":");
        require(busyMarker != std::string::npos &&
                std::strtod(profile.c_str() + busyMarker + 17, nullptr) >= 85.0,
                "Core profile did not sustain at least 85% thread CPU time");
        require(profile.find("\"executionCpuStart\":" + std::to_string(probeCpu)) != std::string::npos &&
                profile.find("\"executionCpuEnd\":" + std::to_string(probeCpu)) != std::string::npos,
                "Core profile did not remain on the requested CPU");

        // 0.9.3b: multi-core runs target every *present* CPU (hot-unplugged
        // CPUs included), falling back to 'possible' only when 'present' is
        // unreadable.
        const char* expectedSource = nullptr;
        const std::vector<int> expectedCpuWorkers = benchmark_target_cpus(expectedSource);
        require(!expectedCpuWorkers.empty(), "Could not read present CPUs for multi-core workload regression");
        const int workerCount = std::min<int>(2, static_cast<int>(schedulableCpus.size()));
        const std::vector<int> expectedMemoryWorkers = expectedCpuWorkers;
        const std::string elapsedKey = "\"elapsedSeconds\":";
        std::cerr << "Starting full multi-core JNI regression" << std::endl;
        // The worker topology is workload-independent; one full multi-core
        // JNI run covers the parallel pin/activation coordinator. Every kernel
        // is independently exercised above and all ten are checked below in
        // the single-core JNI path.
        for (int workloadId = 0; workloadId < 1; ++workloadId) {
            const auto cpuRunWallStart = Clock::now();
            const std::string cpuRun = invokeJni(
                [&](JNIEnv* env, jobject object) -> jstring {
                    return Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(
                        env, object, workloadId, 1, 2000, 2000, -1);
                });
            const double cpuRunWallSeconds =
                std::chrono::duration<double>(Clock::now() - cpuRunWallStart).count();
            require(jsonTrue(cpuRun, "ok") && jsonTrue(cpuRun, "affinityApplied") &&
                    containsPositiveNumber(cpuRun, "throughput"),
                    "CPU benchmark JNI call failed or returned no throughput");
            require(containsPositiveNumber(cpuRun, "measuredDurationMs") &&
                    cpuRun.find("\"warmupMs\":2000") != std::string::npos,
                    "CPU benchmark JNI call omitted its warm-up / measurement timing");
            const size_t elapsedMarker = cpuRun.find(elapsedKey);
            require(elapsedMarker != std::string::npos &&
                    std::strtod(cpuRun.c_str() + elapsedMarker + elapsedKey.size(), nullptr) >= 1.99,
                    "CPU benchmark measured window was shorter than two seconds");
            require(cpuRunWallSeconds >= 3.99,
                    "CPU benchmark did not spend at least two seconds warming up before measurement");
            const auto cpuStart = parseJsonIntArray(cpuRun, "executionCpus");
            const auto cpuEnd = parseJsonIntArray(cpuRun, "executionCpusEnd");
            const auto cpuWarmupEnd = parseJsonIntArray(cpuRun, "warmupCpusEnd");
            const auto cpuTargets = parseJsonIntArray(cpuRun, "targetCpus");
            std::cerr << "Multi-core JNI returned after " << cpuRunWallSeconds << "s" << std::endl;
            require(cpuTargets == expectedCpuWorkers &&
                    cpuStart == expectedCpuWorkers && cpuEnd == expectedCpuWorkers &&
                    cpuWarmupEnd == expectedCpuWorkers &&
                    cpuRun.find("\"threadsUsed\":" + std::to_string(expectedCpuWorkers.size())) != std::string::npos &&
                    cpuStart.size() == std::set<int>(cpuStart.begin(), cpuStart.end()).size() &&
                    cpuEnd.size() == std::set<int>(cpuEnd.begin(), cpuEnd.end()).size(),
                    "Multi-core CPU benchmark did not create and pin one worker per present CPU");
            require(cpuRun.find("\"partial\":false") != std::string::npos &&
                    cpuRun.find("\"coresExpected\":" + std::to_string(expectedCpuWorkers.size())) != std::string::npos,
                    "Multi-core CPU benchmark reported a partial run on a host with every CPU online");
        }

        std::cerr << "Starting 10-workload single-core JNI regression" << std::endl;
        const int singleTargetCpu = schedulableCpus.back();
        cpu_set_t originalSingleTestAffinity{};
        require(sched_getaffinity(0, sizeof(originalSingleTestAffinity), &originalSingleTestAffinity) == 0,
                "Could not capture caller affinity before selected-core direct-pin test");
        cpu_set_t expectedCallerAffinity = originalSingleTestAffinity;
        if (schedulableCpus.size() > 1) {
            CPU_ZERO(&expectedCallerAffinity);
            CPU_SET(schedulableCpus.front(), &expectedCallerAffinity);
            require(sched_setaffinity(0, sizeof(expectedCallerAffinity), &expectedCallerAffinity) == 0,
                    "Could not narrow caller affinity before selected-core direct-pin test");
        }

        // Exercise the new single-core suite as one native worker pinned once
        // for all ten workloads. The JNI caller is deliberately restricted to
        // a different CPU; the suite worker must pin independently and remain
        // on the selected CPU without creating a new thread between workloads.
        Java_dev_nightshot_throughputbench_BenchmarkNative_beginSingleCoreSuite(nullptr, nullptr);
        std::string singleCpuSuite;
        std::atomic<bool> singleSuiteFinished{false};
        std::thread singleSuiteRunner([&]() {
            singleCpuSuite = invokeJni(
                [&](JNIEnv* env, jobject object) -> jstring {
                    return Java_dev_nightshot_throughputbench_BenchmarkNative_runSingleCoreSuite(
                        env, object, singleTargetCpu, 200, 250, 5);
                });
            singleSuiteFinished.store(true, std::memory_order_release);
        });
        int lastSuiteProgress = 0;
        int lastReportedLane = -1;
        bool suiteProgressMonotonic = true;
        bool observedIntermediateProgress = false;
        bool observedProgressPastHalf = false;
        while (!singleSuiteFinished.load(std::memory_order_acquire)) {
            const int currentProgress =
                Java_dev_nightshot_throughputbench_BenchmarkNative_getSingleCoreSuiteProgress(
                    nullptr, nullptr);
            if (currentProgress < lastSuiteProgress) suiteProgressMonotonic = false;
            if (currentProgress > 0 && currentProgress < 10000)
                observedIntermediateProgress = true;
            if (currentProgress > 5000 && currentProgress < 10000)
                observedProgressPastHalf = true;
            lastSuiteProgress = currentProgress;
            const int reportedLane = currentProgress / 1000;
            if (reportedLane != lastReportedLane) {
                std::cerr << "Single-core suite progress " << currentProgress << "/10000" << std::endl;
                lastReportedLane = reportedLane;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        singleSuiteRunner.join();
        const int finalSuiteProgress =
            Java_dev_nightshot_throughputbench_BenchmarkNative_getSingleCoreSuiteProgress(
                nullptr, nullptr);
        require(suiteProgressMonotonic && observedIntermediateProgress &&
                observedProgressPastHalf && finalSuiteProgress == 10000,
                "Single-core suite progress did not advance monotonically through all ten workloads");
        cpu_set_t callerAffinityAfterSuite{};
        require(sched_getaffinity(0, sizeof(callerAffinityAfterSuite), &callerAffinityAfterSuite) == 0 &&
                std::memcmp(&callerAffinityAfterSuite, &expectedCallerAffinity, sizeof(cpu_set_t)) == 0,
                "Single-core suite worker changed the JNI caller's affinity mask");
        require(jsonTrue(singleCpuSuite, "ok") &&
                singleCpuSuite.find("\"threadsUsed\":1") != std::string::npos &&
                singleCpuSuite.find("\"targetCpu\":" + std::to_string(singleTargetCpu)) != std::string::npos,
                "Single-core suite failed to pin one worker to the selected CPU");
        if (!(countOccurrences(singleCpuSuite, "\"workloadId\":") == 10 &&
              countOccurrences(singleCpuSuite, "\"affinityApplied\":true") == 10 &&
              countOccurrences(singleCpuSuite, "\"affinityMaskCountAfterPin\":1") == 11 &&
              countOccurrences(singleCpuSuite, "\"affinityMaskCountAtMeasureEnd\":1") == 10)) {
            std::cerr << "Single-core suite diagnostics: workloads="
                      << countOccurrences(singleCpuSuite, "\"workloadId\":")
                      << " valid=" << countOccurrences(singleCpuSuite, "\"affinityApplied\":true")
                      << " pinMasks=" << countOccurrences(singleCpuSuite, "\"affinityMaskCountAfterPin\":1")
                      << " endMasks=" << countOccurrences(singleCpuSuite, "\"affinityMaskCountAtMeasureEnd\":1")
                      << " JSON=" << singleCpuSuite << "\n";
            throw std::runtime_error("Single-core suite did not return ten valid, exclusively pinned workload lanes");
        }
        for (int workloadId = 0; workloadId < kCpuSuiteWorkloadCount; ++workloadId) {
            const std::string marker = "\"workloadId\":" + std::to_string(workloadId);
            const size_t laneStart = singleCpuSuite.find(marker);
            require(laneStart != std::string::npos, "Single-core suite omitted a workload ID");
            size_t laneEnd = singleCpuSuite.find("\"workloadId\":", laneStart + marker.size());
            if (laneEnd == std::string::npos) laneEnd = singleCpuSuite.size();
            const std::string lane = singleCpuSuite.substr(laneStart, laneEnd - laneStart);
            const std::string targetArray = "\"executionCpus\":[" + std::to_string(singleTargetCpu) + "]";
            const std::string endArray = "\"executionCpusEnd\":[" + std::to_string(singleTargetCpu) + "]";
            require(lane.find("\"ok\":true") != std::string::npos &&
                    lane.find(targetArray) != std::string::npos && lane.find(endArray) != std::string::npos &&
                    lane.find("\"affinityMaskCountAtWarmupEnd\":1") != std::string::npos &&
                    lane.find("\"affinityMaskCountAtMeasureStart\":1") != std::string::npos,
                    "A single-core suite workload migrated or lost its singleton affinity mask");
            require(containsPositiveNumber(lane, "throughput"),
                    "A single-core suite workload returned no measured throughput");
        }
        std::cout << "Single-core CPU suite JNI (one persistent worker, all ten workloads, periodic placement checks): PASS\n";
        std::cout << "Single-core suite progress (monotonic live updates, past 50%, final 100%): PASS\n";

        // The native suite remains cancellable while it is inside a workload.
        Java_dev_nightshot_throughputbench_BenchmarkNative_beginSingleCoreSuite(nullptr, nullptr);
        std::thread suiteCanceller([]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            Java_dev_nightshot_throughputbench_BenchmarkNative_cancelSingleCoreSuite(nullptr, nullptr);
        });
        const std::string cancelledSuite = invokeJni(
            [&](JNIEnv* env, jobject object) -> jstring {
                return Java_dev_nightshot_throughputbench_BenchmarkNative_runSingleCoreSuite(
                    env, object, singleTargetCpu, 300, 2000, 0);
            });
        suiteCanceller.join();
        require(jsonTrue(cancelledSuite, "cancelled"),
                "Single-core suite ignored cancellation during an active workload");
        std::cout << "Single-core suite cancellation JNI: PASS\n";

        cpu_set_t affinityAfterSingleTest{};
        const bool callerAffinityReadable =
            sched_getaffinity(0, sizeof(affinityAfterSingleTest), &affinityAfterSingleTest) == 0;
        const bool callerMaskUnchanged = callerAffinityReadable &&
            std::memcmp(&affinityAfterSingleTest, &expectedCallerAffinity, sizeof(cpu_set_t)) == 0;
        const bool callerAffinityRestored =
            sched_setaffinity(0, sizeof(originalSingleTestAffinity), &originalSingleTestAffinity) == 0;
        cpu_set_t finalCallerAffinity{};
        const bool finalAffinityMatches = callerAffinityRestored &&
            sched_getaffinity(0, sizeof(finalCallerAffinity), &finalCallerAffinity) == 0 &&
            std::memcmp(&finalCallerAffinity, &originalSingleTestAffinity, sizeof(cpu_set_t)) == 0;
        require(callerMaskUnchanged && finalAffinityMatches,
                "Single-core benchmark changed the caller mask or the test could not restore it");

        const std::string memoryRun = invokeJni(
            [&](JNIEnv* env, jobject object) -> jstring {
                return Java_dev_nightshot_throughputbench_BenchmarkNative_runMemoryWorkload(
                    env, object, 3, workerCount, 250, -1, 65536, JNI_FALSE);
            });
        require(jsonTrue(memoryRun, "ok") && jsonTrue(memoryRun, "affinityApplied") &&
                containsPositiveNumber(memoryRun, "throughputBytesPerSec"),
                "Memory benchmark JNI call failed or returned no throughput");
        const auto memoryStart = parseJsonIntArray(memoryRun, "executionCpus");
        const auto memoryEnd = parseJsonIntArray(memoryRun, "executionCpusEnd");
        require(jsonTrue(memoryRun, "affinityApplied") &&
                memoryStart == expectedMemoryWorkers && memoryEnd == expectedMemoryWorkers &&
                memoryStart.size() == std::set<int>(memoryStart.begin(), memoryStart.end()).size() &&
                memoryEnd.size() == std::set<int>(memoryEnd.begin(), memoryEnd.end()).size(),
                "Memory benchmark JNI call did not preserve the exact requested worker placement");

        // Cache sweep mode: private arrays per worker (same per-core footprint
        // in single- and multi-core), 4 KiB minimum array.
        const std::string cacheRun = invokeJni(
            [&](JNIEnv* env, jobject object) -> jstring {
                return Java_dev_nightshot_throughputbench_BenchmarkNative_runMemoryWorkload(
                    env, object, 3, workerCount, 250, -1, 4096, JNI_TRUE);
            });
        require(jsonTrue(cacheRun, "ok") && jsonTrue(cacheRun, "perThreadArrays") &&
                cacheRun.find("\"arrayBytes\":4096") != std::string::npos &&
                cacheRun.find("\"totalWorkingSetBytes\":" +
                              std::to_string(4096ULL * 3ULL * expectedMemoryWorkers.size())) != std::string::npos &&
                containsPositiveNumber(cacheRun, "throughputBytesPerSec"),
                "Per-thread cache memory run failed or reported the wrong working set");
        const std::string singleMemoryRun = invokeJni(
            [&](JNIEnv* env, jobject object) -> jstring {
                return Java_dev_nightshot_throughputbench_BenchmarkNative_runMemoryWorkload(
                    env, object, 3, 1, 250, singleTargetCpu, 16384, JNI_TRUE);
            });
        require(jsonTrue(singleMemoryRun, "ok") &&
                singleMemoryRun.find("\"executionCpus\":[" + std::to_string(singleTargetCpu) + "]") != std::string::npos &&
                singleMemoryRun.find("\"threadsUsed\":1") != std::string::npos,
                "Single-core memory run did not stay on the selected CPU");

        // Latency: dependent random pointer chase. A DRAM-sized chain must be
        // clearly slower per load than an L1-sized chain.
        const std::string latencySmall = invokeJni(
            [&](JNIEnv* env, jobject object) -> jstring {
                return Java_dev_nightshot_throughputbench_BenchmarkNative_runLatencyPoint(
                    env, object, singleTargetCpu, 16384);
            });
        const std::string latencyLarge = invokeJni(
            [&](JNIEnv* env, jobject object) -> jstring {
                return Java_dev_nightshot_throughputbench_BenchmarkNative_runLatencyPoint(
                    env, object, singleTargetCpu, 64LL * 1024LL * 1024LL);
            });
        auto latencyOf = [](const std::string& json) {
            const std::string marker = "\"latencyNs\":";
            const size_t at = json.find(marker);
            return at == std::string::npos ? -1.0 : std::strtod(json.c_str() + at + marker.size(), nullptr);
        };
        const double smallNs = latencyOf(latencySmall);
        const double largeNs = latencyOf(latencyLarge);
        require(jsonTrue(latencySmall, "ok") && jsonTrue(latencyLarge, "ok") && smallNs > 0.0 &&
                largeNs > smallNs * 3.0,
                "Latency pointer chase failed or did not separate cache from DRAM");
        std::cout << "Latency pointer chase: 16 KiB " << smallNs << " ns, 64 MiB " << largeNs << " ns: PASS\n";

        std::cout << "CPU inventory JNI: PASS\n";
        std::cout << "Expanded-affinity discovery regression: PASS\n";
        std::cout << "Memory info JNI: PASS\n";
        std::cout << "Core profile JNI: PASS " << profile << "\n";
        std::cout << "Multi-core CPU workload JNI (one worker per present CPU, independent of requested thread hint): PASS\n";
        std::cout << "Memory workload JNI: PASS " << memoryRun << "\n";
        std::cout << "AES-256 known-answer test: PASS\n";
        std::cout << "Compiler pipeline parse test: PASS (hash=" << compilerHash << ")\n";
        std::cout << "Sparse CPU-list parsing: PASS\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
    return 0;
}
