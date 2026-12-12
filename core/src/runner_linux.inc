// Linux / Android runner: hard CPU affinity, sysfs topology, hotplug handling.
// Included once into engine.cpp after workloads.inc.

namespace {

bool pin_thread(int cpu) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return sched_setaffinity(0, sizeof(cpu_set_t), &set) == 0;
}

bool thread_is_pinned_exclusively_to(int cpu) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) return false;
    cpu_set_t effective;
    CPU_ZERO(&effective);
    if (sched_getaffinity(0, sizeof(cpu_set_t), &effective) != 0) return false;
    return CPU_COUNT(&effective) == 1 && CPU_ISSET(cpu, &effective);
}

std::vector<int> discover_online_cpus();

// Hotplug governors (Qualcomm core_ctl/thermal hotplug, mpdecision, vendor
// perf HALs) take cores fully offline when idle or warm. Linux rejects an
// affinity mask containing only offline CPUs with EINVAL, and an app cannot
// online a core itself; it can only create demand and wait. This spins one
// unpinned helper per online CPU so the governor sees sustained load. It is
// only ever active while waiting for a pin, never during warm-up or
// measurement.
class HotplugWakeLoad {
public:
    ~HotplugWakeLoad() { stop(); }

    void start(const cpu_set_t* restoreMask) {
        if (!helpers_.empty()) return;
        stop_.store(false, std::memory_order_release);
        const size_t count = std::max<size_t>(1, discover_online_cpus().size());
        cpu_set_t mask{};
        const bool haveMask = restoreMask != nullptr;
        if (haveMask) mask = *restoreMask;
        for (size_t i = 0; i < count; ++i) {
            helpers_.emplace_back([this, mask, haveMask]() {
                // Threads inherit the creator's mask; widen back to the
                // original set so helpers are free to land on any online CPU.
                if (haveMask) (void)sched_setaffinity(0, sizeof(mask), &mask);
                uint64_t x = 0x9E3779B97F4A7C15ULL;
                while (!stop_.load(std::memory_order_acquire)) {
                    for (int i = 0; i < 20000; ++i) x = x * 6364136223846793005ULL + 1442695040888963407ULL;
                }
                g_sink.fetch_add(x, std::memory_order_relaxed);
            });
        }
    }

    void stop() {
        stop_.store(true, std::memory_order_release);
        for (auto& helper : helpers_) helper.join();
        helpers_.clear();
    }

    bool used() const { return used_; }
    void markUsed() { used_ = true; }

private:
    std::vector<std::thread> helpers_;
    std::atomic<bool> stop_{false};
    bool used_ = false;
};

struct ExclusivePinResult {
    bool pinned = false;
    bool cancelled = false;
    bool wakeLoadUsed = false;
    int attempts = 0;
    int lastErrno = 0;
    int cpuAfterPin = -1;
    int maskCountAfterPin = -1;
    int waitedMs = 0;
};

// How long a single-core run waits for its target CPU to accept an exclusive
// affinity mask. Long enough for load-driven hotplug to online a core.
constexpr int kExclusivePinWindowMs = 4000;

// Pin the calling thread exclusively to `cpu`, confirming the scheduler has
// actually migrated it. If the CPU is offline (EINVAL), drive wake load and
// keep retrying until `windowMs` elapses. Benchmark work never runs here.
ExclusivePinResult pin_exclusive_with_wakeup(int cpu, int windowMs,
                                             const std::atomic<bool>* cancel) {
    ExclusivePinResult result;
    if (cpu < 0 || cpu >= CPU_SETSIZE) return result;
    cpu_set_t original{};
    const bool originalKnown = sched_getaffinity(0, sizeof(original), &original) == 0;
    cpu_set_t requested{};
    CPU_ZERO(&requested);
    CPU_SET(cpu, &requested);

    HotplugWakeLoad wake;
    const auto start = Clock::now();
    const auto deadline = start + std::chrono::milliseconds(std::max(0, windowMs));
    do {
        if (cancel && cancel->load(std::memory_order_acquire)) {
            result.cancelled = true;
            break;
        }
        ++result.attempts;
        errno = 0;
        if (sched_setaffinity(0, sizeof(requested), &requested) != 0) {
            result.lastErrno = errno;
            if (result.lastErrno == EINVAL && !result.wakeLoadUsed) {
                wake.start(originalKnown ? &original : nullptr);
                result.wakeLoadUsed = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        // A successful sched_setaffinity call can precede the actual
        // migration. Wait to be observed on the requested CPU.
        for (int check = 0; check < 50; ++check) {
            cpu_set_t effective{};
            if (sched_getaffinity(0, sizeof(effective), &effective) == 0) {
                result.maskCountAfterPin = CPU_COUNT(&effective);
                result.cpuAfterPin = sched_getcpu();
                if (result.maskCountAfterPin == 1 && CPU_ISSET(cpu, &effective) &&
                    result.cpuAfterPin == cpu) {
                    result.pinned = true;
                    result.lastErrno = 0;
                    break;
                }
            }
            sched_yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (!result.pinned) std::this_thread::sleep_for(std::chrono::milliseconds(25));
    } while (!result.pinned && Clock::now() < deadline);

    // Stop helpers before returning so they never overlap warm-up/measurement.
    wake.stop();
    result.waitedMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - start).count());
    if (!result.pinned && originalKnown)
        (void)sched_setaffinity(0, sizeof(original), &original);
    return result;
}
bool read_text_file(const std::string& path, std::string& value) {
    std::ifstream in(path);
    if (!in) return false;
    std::getline(in, value);
    return !value.empty();
}

bool read_long_file(const std::string& path, long long& value) {
    std::string text;
    if (!read_text_file(path, text)) return false;
    char* end = nullptr;
    value = std::strtoll(text.c_str(), &end, 10);
    return end != text.c_str();
}

std::vector<int> parse_cpu_list(const std::string& text) {
    std::set<int> ids;
    std::stringstream input(text);
    std::string token;
    while (std::getline(input, token, ',')) {
        if (token.empty()) continue;
        size_t dash = token.find('-');
        char* end = nullptr;
        long firstLong = std::strtol(token.c_str(), &end, 10);
        if (end == token.c_str()) continue;
        long lastLong = firstLong;
        if (dash != std::string::npos) {
            const char* lastText = token.c_str() + dash + 1;
            char* lastEnd = nullptr;
            lastLong = std::strtol(lastText, &lastEnd, 10);
            if (lastEnd == lastText) continue;
        }
        if (firstLong < 0 || lastLong < firstLong || lastLong >= CPU_SETSIZE) continue;
        for (int cpu = (int)firstLong; cpu <= (int)lastLong; ++cpu) ids.insert(cpu);
    }
    return std::vector<int>(ids.begin(), ids.end());
}

bool read_cpu_list_file(const std::string& path, std::vector<int>& ids) {
    std::string value;
    if (!read_text_file(path, value)) return false;
    ids = parse_cpu_list(value);
    return !ids.empty();
}

std::vector<int> scan_cpu_directories() {
    std::vector<int> ids;
    DIR* directory = opendir("/sys/devices/system/cpu");
    if (!directory) return ids;
    struct dirent* entry = nullptr;
    while ((entry = readdir(directory)) != nullptr) {
        const char* name = entry->d_name;
        if (std::strncmp(name, "cpu", 3) != 0 || !std::isdigit(static_cast<unsigned char>(name[3]))) continue;
        char* end = nullptr;
        long id = std::strtol(name + 3, &end, 10);
        if (end == name + 3 || *end != '\0' || id < 0 || id >= CPU_SETSIZE) continue;
        ids.push_back(static_cast<int>(id));
    }
    closedir(directory);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

bool read_process_affinity(cpu_set_t& allowed);

struct CpuInventorySource {
    std::vector<int> ids;
    bool presenceKnown = false;
    bool possibleFallback = false;
};

CpuInventorySource discover_present_cpus() {
    CpuInventorySource result;
    if (read_cpu_list_file("/sys/devices/system/cpu/present", result.ids)) {
        result.presenceKnown = true;
        return result;
    }

    result.ids = scan_cpu_directories();
    if (!result.ids.empty()) {
        result.presenceKnown = true;
        return result;
    }

    // 'possible' may include CPUs which are not physically present. Keep these
    // entries visible as possible-but-unverified rather than silently dropping
    // every offline CPU or falsely claiming that they are present.
    if (read_cpu_list_file("/sys/devices/system/cpu/possible", result.ids)) {
        result.possibleFallback = true;
        return result;
    }

    // Last-resort fallback: only enumerate actual IDs in this process's
    // affinity mask. Do not synthesize 0..N-1 from a processor count because
    // Linux CPU IDs need not be contiguous and that would invent hardware.
    cpu_set_t allowed;
    if (read_process_affinity(allowed)) {
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
            if (CPU_ISSET(cpu, &allowed)) result.ids.push_back(cpu);
        result.possibleFallback = !result.ids.empty();
    }
    return result;
}

std::vector<int> discover_online_cpus() {
    std::vector<int> ids;
    if (read_cpu_list_file("/sys/devices/system/cpu/online", ids)) return ids;

    const CpuInventorySource present = discover_present_cpus();
    std::vector<int> result;
    for (int cpu : present.ids) {
        if (cpu == 0) {
            result.push_back(cpu);
            continue;
        }
        char path[160];
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
        long long online = -1;
        if (read_long_file(path, online)) {
            if (online == 1) result.push_back(cpu);
        }
    }
    return result;
}

bool cpu_online_state(int cpu, const std::vector<int>& onlineIds, bool onlineListKnown,
                      const cpu_set_t& allowed, bool affinityKnown, bool& stateKnown) {
    if (onlineListKnown) {
        stateKnown = true;
        return std::find(onlineIds.begin(), onlineIds.end(), cpu) != onlineIds.end();
    }
    if (cpu == 0) {
        stateKnown = true;
        return true;
    }
    char path[160];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
    long long value = -1;
    if (read_long_file(path, value)) {
        stateKnown = true;
        return value == 1;
    }
    if (affinityKnown && CPU_ISSET(cpu, &allowed)) {
        stateKnown = true;
        return true;
    }
    stateKnown = false;
    return false;
}

bool read_process_affinity(cpu_set_t& allowed) {
    CPU_ZERO(&allowed);
    return sched_getaffinity(0, sizeof(cpu_set_t), &allowed) == 0;
}

// Discover the app's complete schedulable online set from a disposable
// thread. Its inherited affinity mask may be narrower than the task's cpuset;
// sched_setaffinity() can widen it within that cpuset. The kernel filters the
// requested online set to CPUs the task is actually permitted to use, and
// sched_getaffinity() returns that effective set. The probe exits afterwards,
// so it never changes the affinity of the UI/JNI caller or benchmark workers.
std::vector<int> discover_runnable_cpus() {
    const std::vector<int> online = discover_online_cpus();
    if (online.empty()) return {};

    std::vector<int> runnable;
    std::thread probe([&]() {
        cpu_set_t requested;
        CPU_ZERO(&requested);
        for (int cpu : online) {
            if (cpu >= 0 && cpu < CPU_SETSIZE) CPU_SET(cpu, &requested);
        }
        if (sched_setaffinity(0, sizeof(cpu_set_t), &requested) != 0) return;

        cpu_set_t effective;
        if (sched_getaffinity(0, sizeof(cpu_set_t), &effective) != 0) return;
        for (int cpu : online) {
            if (cpu >= 0 && cpu < CPU_SETSIZE && CPU_ISSET(cpu, &effective))
                runnable.push_back(cpu);
        }
    });
    probe.join();
    return runnable;
}

uint64_t parse_size_bytes(const std::string& value) {
    std::string token;
    for (char ch : value) {
        if (ch == ' ' || ch == '\t') continue;
        token.push_back(ch);
    }
    if (token.empty()) return 0;
    char* end = nullptr;
    const unsigned long long number = std::strtoull(token.c_str(), &end, 10);
    if (end == token.c_str()) return 0;
    uint64_t multiplier = 1;
    if (*end == 'K' || *end == 'k') multiplier = 1024ULL;
    else if (*end == 'M' || *end == 'm') multiplier = 1024ULL * 1024ULL;
    else if (*end == 'G' || *end == 'g') multiplier = 1024ULL * 1024ULL * 1024ULL;
    return number > std::numeric_limits<uint64_t>::max() / multiplier
        ? 0 : static_cast<uint64_t>(number) * multiplier;
}

uint64_t read_total_ram_bytes() {
    std::ifstream in("/proc/meminfo");
    std::string key, unit;
    uint64_t value = 0;
    while (in >> key >> value >> unit) {
        if (key == "MemTotal:") return value * 1024ULL;
        std::string ignored;
        std::getline(in, ignored);
    }
    return 0;
}

uint64_t read_largest_cpu_cache_bytes() {
    std::vector<int> cpus = discover_online_cpus();
    if (cpus.empty()) cpus.push_back(0);

    uint64_t largest = 0;
    for (int cpu : cpus) {
        char root[192];
        std::snprintf(root, sizeof(root), "/sys/devices/system/cpu/cpu%d/cache", cpu);
        DIR* dir = opendir(root);
        if (!dir) continue;

        struct dirent* entry = nullptr;
        while ((entry = readdir(dir)) != nullptr) {
            if (std::strncmp(entry->d_name, "index", 5) != 0) continue;
            const std::string base = std::string(root) + "/" + entry->d_name;
            std::string levelText, type, sizeText;
            if (!read_text_file(base + "/level", levelText) ||
                !read_text_file(base + "/type", type) ||
                !read_text_file(base + "/size", sizeText)) continue;

            const long level = std::strtol(levelText.c_str(), nullptr, 10);
            if (level < 2) continue;
            if (type != "Unified" && type != "Data") continue;
            largest = std::max(largest, parse_size_bytes(sizeText));
        }
        closedir(dir);
    }
    return largest;
}

uint64_t recommended_stream_array_bytes() {
    return compute_recommended_stream_bytes(read_total_ram_bytes(), read_largest_cpu_cache_bytes());
}

std::string run_memory_benchmark_json(int kernel, int requestedThreads,
                                      int durationMs, int targetCpu,
                                      uint64_t requestedArrayBytes) {
    const std::vector<int> eligible = discover_runnable_cpus();
    if (eligible.empty()) {
        return "{\"ok\":false,\"error\":\"no_eligible_cpus\"}";
    }
    if (targetCpu >= 0 &&
        std::find(eligible.begin(), eligible.end(), targetCpu) == eligible.end()) {
        return "{\"ok\":false,\"error\":\"target_cpu_restricted\"}";
    }

    const int threadCount = targetCpu >= 0
        ? 1
        : std::max(1, std::min(requestedThreads, static_cast<int>(eligible.size())));

    const uint64_t arrayBytes = clamp_memory_array_bytes(requestedArrayBytes);
    const size_t elements = static_cast<size_t>(arrayBytes / sizeof(float));
    const uint64_t totalMappingBytes = arrayBytes * 3ULL;

    if (elements < static_cast<size_t>(threadCount) * 64ULL ||
        totalMappingBytes > std::numeric_limits<size_t>::max()) {
        return "{\"ok\":false,\"error\":\"invalid_working_set\"}";
    }

    void* mapping = mmap(nullptr, static_cast<size_t>(totalMappingBytes),
                         PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) {
        return "{\"ok\":false,\"error\":\"allocation_failed\"}";
    }

    float* a = static_cast<float*>(mapping);
    float* b = a + elements;
    float* c = b + elements;

    init_memory_arrays(a, b, c, elements);

    // One untimed pass faults in pages and gives each kernel a consistent start.
    execute_memory_kernel(kernel, a, b, c, 0, elements);

    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<int> affinityApplied{1};
    std::atomic<uint64_t> totalLogicalBytes{0};
    std::vector<int> observedCpus(static_cast<size_t>(threadCount), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(threadCount), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(threadCount));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(threadCount));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(threadCount));
    Clock::time_point benchmarkEnd;

    const uint64_t bytesPerElement = memory_bytes_per_element(kernel);
    if (bytesPerElement == 0) {
        munmap(mapping, static_cast<size_t>(totalMappingBytes));
        return "{\"ok\":false,\"error\":\"invalid_kernel\"}";
    }

    for (int worker = 0; worker < threadCount; ++worker) {
        size_t begin = 0, finish = 0;
        memory_worker_range(elements, threadCount, worker, begin, finish);
        const int cpu = targetCpu >= 0 ? targetCpu : eligible[static_cast<size_t>(worker)];

        workers.emplace_back([&, worker, begin, finish, cpu]() {
            if (!pin_thread(cpu)) affinityApplied.store(0, std::memory_order_relaxed);
            observedCpus[static_cast<size_t>(worker)] = sched_getcpu();
            ready.fetch_add(1, std::memory_order_release);

            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();

            workerStarts[static_cast<size_t>(worker)] = Clock::now();
            const uint64_t bytes = run_memory_worker(kernel, a, b, c, begin, finish, benchmarkEnd);
            observedCpusEnd[static_cast<size_t>(worker)] = sched_getcpu();
            workerEnds[static_cast<size_t>(worker)] = Clock::now();
            totalLogicalBytes.fetch_add(bytes, std::memory_order_relaxed);
        });
    }

    while (ready.load(std::memory_order_acquire) < threadCount) std::this_thread::yield();
    const auto benchmarkStart = Clock::now();
    benchmarkEnd = benchmarkStart +
        std::chrono::milliseconds(std::max(kMinMemoryDurationMs, durationMs));
    go.store(true, std::memory_order_release);

    for (auto& worker : workers) worker.join();

    auto firstStart = workerStarts.front();
    auto lastEnd = workerEnds.front();
    for (int worker = 1; worker < threadCount; ++worker) {
        firstStart = std::min(firstStart, workerStarts[static_cast<size_t>(worker)]);
        lastEnd = std::max(lastEnd, workerEnds[static_cast<size_t>(worker)]);
    }
    const double elapsed = std::chrono::duration<double>(lastEnd - firstStart).count();
    const uint64_t logicalBytes = totalLogicalBytes.load(std::memory_order_relaxed);
    const double throughput = elapsed > 0.0
        ? static_cast<double>(logicalBytes) / elapsed : 0.0;

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"kernel\":\"" << memory_kernel_name(kernel) << "\""
         << ",\"throughputBytesPerSec\":" << throughput
         << ",\"logicalBytes\":" << logicalBytes
         << ",\"elapsedSeconds\":" << elapsed
         << ",\"arrayBytes\":" << arrayBytes
         << ",\"totalWorkingSetBytes\":" << totalMappingBytes
         << ",\"threadsUsed\":" << threadCount
         << ",\"affinityApplied\":" << (affinityApplied.load() ? "true" : "false")
         << ",\"executionCpu\":" << (observedCpus.empty() ? -1 : observedCpus[0])
         << ",\"executionCpus\":[";
    for (size_t i = 0; i < observedCpus.size(); ++i) {
        if (i) json << ",";
        json << observedCpus[i];
    }
    json << "],\"executionCpusEnd\":[";
    for (size_t i = 0; i < observedCpusEnd.size(); ++i) {
        if (i) json << ",";
        json << observedCpusEnd[i];
    }
    json << "]}";

    munmap(mapping, static_cast<size_t>(totalMappingBytes));
    return json.str();
}

double median_value(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    if (values.size() % 2 == 0) return (values[middle - 1] + values[middle]) * 0.5;
    return values[middle];
}

double timespec_seconds(const timespec& value) {
    return static_cast<double>(value.tv_sec) + static_cast<double>(value.tv_nsec) / 1.0e9;
}

std::string run_core_probe_json(int cpu, int warmupMs, int sampleMs, int repetitions) {
    cpu_set_t originalAffinity;
    if (cpu < 0 || cpu >= CPU_SETSIZE ||
        sched_getaffinity(0, sizeof(cpu_set_t), &originalAffinity) != 0) {
        return "{\"ok\":false,\"error\":\"affinity_unavailable\"}";
    }

    // Do not reject a CPU merely because it is absent from the caller's
    // current mask. Attempt the pin: sched_setaffinity will permit expansion
    // inside the app's cpuset and reject system/cgroup-restricted CPUs.
    if (!pin_thread(cpu)) return "{\"ok\":false,\"error\":\"pin_failed\"}";
    const int observedStart = sched_getcpu();
    if (observedStart != cpu) {
        sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
        return "{\"ok\":false,\"error\":\"cpu_mismatch\"}";
    }

    const int warmup = std::max(20, std::min(250, warmupMs));
    const int sample = std::max(50, std::min(300, sampleMs));
    const int repeats = std::max(2, std::min(5, repetitions));
    // These are intentionally different, application-style workloads. In
    // particular, they no longer reuse the old scalar microbenchmarks whose
    // inner loops polled the wall clock on every tiny arithmetic iteration.
    // The profiler uses the source/IR pipeline, AES-128 CTR and SGEMM.
    const int workloads[] = {0, 2, 3};
    std::vector<double> rates[3];
    std::vector<CoreProfileWorkload> prepared;
    prepared.reserve(3);
    for (int index = 0; index < 3; ++index)
        prepared.emplace_back(workloads[index], static_cast<uint64_t>(cpu + 1 + index * 31));

    for (int index = 0; index < 3; ++index) {
        const auto warmEnd = Clock::now() + std::chrono::milliseconds(warmup);
        (void)prepared[static_cast<size_t>(index)].runUntil(warmEnd);
    }

    timespec cpuBefore{}, cpuAfter{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuBefore);
    const auto wallStart = Clock::now();
    for (int repeat = 0; repeat < repeats; ++repeat) {
        // Rotate workload order after all buffers and datasets have been prepared.
        for (int offset = 0; offset < 3; ++offset) {
            const int index = (offset + repeat) % 3;
            const auto start = Clock::now();
            const auto deadline = start + std::chrono::milliseconds(sample);
            const uint64_t units = prepared[static_cast<size_t>(index)].runUntil(deadline);
            const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            if (seconds > 0.0 && units > 0)
                rates[index].push_back(static_cast<double>(units) / seconds);
        }
    }
    const auto wallEnd = Clock::now();
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuAfter);

    const int observedEnd = sched_getcpu();
    const bool restored = sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;
    const double compilerRate = median_value(rates[0]);
    const double aesRate = median_value(rates[1]);
    const double sgemmRate = median_value(rates[2]);
    const double wallSeconds = std::chrono::duration<double>(wallEnd - wallStart).count();
    const double cpuSeconds = timespec_seconds(cpuAfter) - timespec_seconds(cpuBefore);
    const double busyPercent = wallSeconds > 0.0
        ? std::max(0.0, std::min(100.0, cpuSeconds / wallSeconds * 100.0)) : 0.0;
    const bool valid = observedEnd == cpu && restored && compilerRate > 0.0 &&
        aesRate > 0.0 && sgemmRate > 0.0 && busyPercent >= 85.0;

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (valid ? "true" : "false")
         << ",\"affinityApplied\":true"
         << ",\"affinityRestored\":" << (restored ? "true" : "false")
         << ",\"executionCpuStart\":" << observedStart
         << ",\"executionCpuEnd\":" << observedEnd
         << ",\"samplesPerWorkload\":" << repeats
         << ",\"throughputCompiler\":" << compilerRate
         << ",\"throughputAes\":" << aesRate
         << ",\"throughputSgemm\":" << sgemmRate
         << ",\"cpuBusyPercent\":" << busyPercent
         << ",\"error\":\"" << (valid ? "" : (busyPercent < 85.0 ? "probe_not_saturated" : "probe_validation_failed")) << "\"}";
    return json.str();
}

struct CoreProbeMetrics {
    bool ok = false;
    bool affinityRestored = false;
    int executionCpuStart = -1;
    int executionCpuEnd = -1;
    double compilerRate = 0.0;
    double aesRate = 0.0;
    double sgemmRate = 0.0;
    double busyPercent = 0.0;
};

CoreProbeMetrics measure_pinned_core_profile(
    int cpu, int warmupMs, int sampleMs, int repetitions,
    std::vector<CoreProfileWorkload>& prepared,
    const cpu_set_t& originalAffinity) {
    CoreProbeMetrics result;
    result.executionCpuStart = sched_getcpu();
    const auto placementDeadline = Clock::now() + std::chrono::milliseconds(100);
    while (result.executionCpuStart != cpu && Clock::now() < placementDeadline) {
        std::this_thread::yield();
        result.executionCpuStart = sched_getcpu();
    }
    if (result.executionCpuStart != cpu || prepared.size() != 3) {
        result.affinityRestored = sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;
        return result;
    }

    const int warmup = std::max(20, std::min(250, warmupMs));
    const int sample = std::max(50, std::min(300, sampleMs));
    const int repeats = std::max(2, std::min(5, repetitions));
    for (int index = 0; index < 3; ++index) {
        const auto warmEnd = Clock::now() + std::chrono::milliseconds(warmup);
        (void)prepared[static_cast<size_t>(index)].runUntil(warmEnd);
    }

    timespec cpuBefore{}, cpuAfter{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuBefore);
    const auto wallStart = Clock::now();
    std::vector<double> rates[3];
    for (int repeat = 0; repeat < repeats; ++repeat) {
        for (int offset = 0; offset < 3; ++offset) {
            const int index = (offset + repeat) % 3;
            const auto start = Clock::now();
            const auto deadline = start + std::chrono::milliseconds(sample);
            const uint64_t units = prepared[static_cast<size_t>(index)].runUntil(deadline);
            const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            if (seconds > 0.0 && units > 0)
                rates[index].push_back(static_cast<double>(units) / seconds);
        }
    }
    const auto wallEnd = Clock::now();
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuAfter);

    result.executionCpuEnd = sched_getcpu();
    result.affinityRestored = sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;
    result.compilerRate = median_value(rates[0]);
    result.aesRate = median_value(rates[1]);
    result.sgemmRate = median_value(rates[2]);
    const double wallSeconds = std::chrono::duration<double>(wallEnd - wallStart).count();
    const double cpuSeconds = timespec_seconds(cpuAfter) - timespec_seconds(cpuBefore);
    result.busyPercent = wallSeconds > 0.0
        ? std::max(0.0, std::min(100.0, cpuSeconds / wallSeconds * 100.0)) : 0.0;
    result.ok = result.executionCpuEnd == cpu && result.affinityRestored &&
        result.compilerRate > 0.0 && result.aesRate > 0.0 && result.sgemmRate > 0.0 &&
        result.busyPercent >= 85.0;
    return result;
}

std::string run_simultaneous_core_prebench_json(
    const std::vector<int>& possibleCpus, int warmupMs, int sampleMs,
    int repetitions, int activationMs, const char* cpuListSource) {
    if (possibleCpus.empty()) return "{\"ok\":false,\"error\":\"no_possible_cpus\",\"profiles\":[]}";
    if (possibleCpus.size() > static_cast<size_t>(CPU_SETSIZE))
        return "{\"ok\":false,\"error\":\"possible_cpu_count_exceeds_cpu_setsize\",\"profiles\":[]}";

    struct WorkerResult {
        bool pinSucceeded = false;
        CoreProbeMetrics metrics;
    };
    std::vector<WorkerResult> results(possibleCpus.size());
    std::vector<std::thread> workers;
    workers.reserve(possibleCpus.size());
    std::atomic<size_t> ready{0};
    std::atomic<size_t> activationDone{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> beginMeasurement{false};
    Clock::time_point activationEnd;

    const int activation = std::max(500, std::min(5000, activationMs));
    const int activationSliceMs = 25;
    const int pinRetryMs = 50;

    for (size_t workerIndex = 0; workerIndex < possibleCpus.size(); ++workerIndex) {
        const int targetCpu = possibleCpus[workerIndex];
        workers.emplace_back([&, workerIndex, targetCpu]() {
            cpu_set_t originalAffinity{};
            const bool originalAffinityKnown =
                sched_getaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;

            std::vector<CoreProfileWorkload> prepared;
            prepared.reserve(3);
            prepared.emplace_back(0, static_cast<uint64_t>(targetCpu + 1));
            prepared.emplace_back(2, static_cast<uint64_t>(targetCpu + 32));
            prepared.emplace_back(3, static_cast<uint64_t>(targetCpu + 63));

            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();

            bool pinned = false;
            auto nextPinAttempt = Clock::now();
            size_t activationWorkload = 0;
            while (Clock::now() < activationEnd) {
                const auto now = Clock::now();
                if (!pinned && originalAffinityKnown && now >= nextPinAttempt) {
                    // An offline target can reject affinity with EINVAL. Keep
                    // this worker runnable and retry while the all-core load
                    // gives the kernel's hotplug policy a chance to online it.
                    pinned = pin_thread(targetCpu);
                    nextPinAttempt = now + std::chrono::milliseconds(pinRetryMs);
                }

                const auto sliceEnd = std::min(
                    activationEnd,
                    Clock::now() + std::chrono::milliseconds(activationSliceMs));
                (void)prepared[activationWorkload].runUntil(sliceEnd);
                activationWorkload = (activationWorkload + 1U) % prepared.size();
            }

            results[workerIndex].pinSucceeded = pinned;
            activationDone.fetch_add(1, std::memory_order_release);
            if (!pinned || !originalAffinityKnown) {
                if (originalAffinityKnown)
                    (void)sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
                return;
            }

            while (!beginMeasurement.load(std::memory_order_acquire)) std::this_thread::yield();
            results[workerIndex].metrics = measure_pinned_core_profile(
                targetCpu, warmupMs, sampleMs, repetitions, prepared, originalAffinity);
        });
    }

    while (ready.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    activationEnd = Clock::now() + std::chrono::milliseconds(activation);
    beginActivation.store(true, std::memory_order_release);
    while (activationDone.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    beginMeasurement.store(true, std::memory_order_release);

    for (auto& worker : workers) worker.join();

    size_t profiledCount = 0;
    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"possibleCpuCount\":" << possibleCpus.size()
         << ",\"workerCount\":" << workers.size()
         << ",\"activationMs\":" << activation
         << ",\"cpuListSource\":\"" << (cpuListSource ? cpuListSource : "unknown") << "\""
         << ",\"profiles\":[";
    for (size_t i = 0; i < possibleCpus.size(); ++i) {
        if (i) json << ",";
        const int cpu = possibleCpus[i];
        const WorkerResult& worker = results[i];
        const CoreProbeMetrics& metrics = worker.metrics;
        if (worker.pinSucceeded && metrics.ok) ++profiledCount;
        const char* error = !worker.pinSucceeded ? "activation_timeout_or_restricted" :
                            (metrics.ok ? "" : "probe_validation_failed");
        json << "{\"id\":" << cpu
             << ",\"ok\":" << (worker.pinSucceeded && metrics.ok ? "true" : "false")
             << ",\"affinityApplied\":" << (worker.pinSucceeded ? "true" : "false")
             << ",\"affinityRestored\":" << (metrics.affinityRestored ? "true" : "false")
             << ",\"executionCpuStart\":" << metrics.executionCpuStart
             << ",\"executionCpuEnd\":" << metrics.executionCpuEnd
             << ",\"throughputCompiler\":" << metrics.compilerRate
             << ",\"throughputAes\":" << metrics.aesRate
             << ",\"throughputSgemm\":" << metrics.sgemmRate
             << ",\"cpuBusyPercent\":" << metrics.busyPercent
             << ",\"error\":\"" << error << "\"}";
    }
    json << "],\"profiledCount\":" << profiledCount << "}";
    return json.str();
}
}

static std::string impl_getCpuInfo() {
    cpu_set_t allowed;
    const bool affinityKnown = read_process_affinity(allowed);
    const CpuInventorySource inventory = discover_present_cpus();
    const std::vector<int> runnableIds = discover_runnable_cpus();
    std::vector<int> possibleIds;
    const bool possibleListKnown =
        read_cpu_list_file("/sys/devices/system/cpu/possible", possibleIds);
    if (!possibleListKnown) possibleIds = inventory.ids;
    std::vector<int> inventoryIds = inventory.ids;
    for (int cpu : possibleIds) inventoryIds.push_back(cpu);
    std::sort(inventoryIds.begin(), inventoryIds.end());
    inventoryIds.erase(std::unique(inventoryIds.begin(), inventoryIds.end()), inventoryIds.end());
    std::vector<int> onlineIds;
    const bool onlineListKnown = read_cpu_list_file("/sys/devices/system/cpu/online", onlineIds);

    std::ostringstream out;
    out << "{\"cpus\":[";
    bool first = true;
    for (int cpu : inventoryIds) {
        const bool present = std::binary_search(inventory.ids.begin(), inventory.ids.end(), cpu);
        const bool possible = std::binary_search(possibleIds.begin(), possibleIds.end(), cpu);
        bool onlineKnown = false;
        bool online = cpu_online_state(cpu, onlineIds, onlineListKnown,
                                       allowed, affinityKnown, onlineKnown);
        // A disposable-thread affinity expansion detects every online CPU
        // permitted by the app's effective cpuset, not merely CPUs present in
        // the caller's inherited mask. A successful schedulable-set probe also
        // proves online state if this kernel omits per-CPU online metadata.
        const bool appAllowed = std::binary_search(runnableIds.begin(), runnableIds.end(), cpu);
        if (!onlineKnown && appAllowed) {
            online = true;
            onlineKnown = true;
        }
        char path[192];
        long long capacity = -1;
        long long clusterId = -1;

        std::snprintf(path, sizeof(path),
                      "/sys/devices/system/cpu/cpu%d/cpu_capacity", cpu);
        read_long_file(path, capacity);
        std::snprintf(path, sizeof(path),
                      "/sys/devices/system/cpu/cpu%d/topology/cluster_id", cpu);
        read_long_file(path, clusterId);
        if (clusterId == 65535L || clusterId == 4294967295L) clusterId = -1;

        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << cpu
            << ",\"present\":" << (present ? "true" : "false")
            << ",\"presenceKnown\":" << (inventory.presenceKnown ? "true" : "false")
            << ",\"possible\":" << (possible ? "true" : "false")
            << ",\"possibleFallback\":" << ((!possibleListKnown || inventory.possibleFallback) ? "true" : "false")
            << ",\"online\":" << (online ? "true" : "false")
            << ",\"onlineKnown\":" << (onlineKnown ? "true" : "false")
            << ",\"allowed\":" << (appAllowed ? "true" : "false")
            << ",\"capacity\":" << capacity
            << ",\"clusterId\":" << clusterId << "}";
    }
    out << "],\"affinityKnown\":" << (affinityKnown ? "true" : "false")
        << ",\"onlineListKnown\":" << (onlineListKnown ? "true" : "false")
        << ",\"inventoryComplete\":" << (inventory.presenceKnown ? "true" : "false") << "}";

    const std::string json = out.str();
    return std::string(json.c_str());
}

namespace {

std::string run_single_core_workload_json(
    int workload, int targetCpu, int warmupMs, int durationMs,
    const char* cpuListSource) {
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
               "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
               "\"warmupCpusEnd\":[],\"error\":\"invalid_target_cpu\"}";
    }

    std::atomic<int> ready{0};
    std::atomic<int> warmupReady{0};
    std::atomic<bool> beginWarmup{false};
    std::atomic<bool> beginMeasure{false};
    bool pinSucceeded = false;
    bool warmupPlacementOk = false;
    bool measurementStartPlacementOk = false;
    bool measurementEndExclusive = false;
    bool originalAffinityKnown = false;
    int originalMaskCount = -1;
    int pinErrno = 0;
    int pinAttempts = 0;
    int cpuAfterPin = -1;
    int maskCountAfterPin = -1;
    bool wakeLoadUsed = false;
    int pinWaitMs = 0;
    int cpuAtWarmupStart = -1;
    int cpuAtWarmupEnd = -1;
    int maskCountAtWarmupEnd = -1;
    int cpuAtMeasureStart = -1;
    int cpuAtMeasureEnd = -1;
    int maskCountAtMeasureStart = -1;
    int maskCountAtMeasureEnd = -1;
    uint64_t completedUnits = 0;
    Clock::time_point warmupEnd;
    Clock::time_point measurementEnd;
    Clock::time_point measurementStartTime;
    Clock::time_point measurementEndTime;

    std::thread worker([&]() {
        cpu_set_t originalAffinity{};
        originalAffinityKnown =
            sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
        if (originalAffinityKnown) originalMaskCount = CPU_COUNT(&originalAffinity);

        // Retry only the affinity operation. Never execute benchmark work on
        // an arbitrary CPU while waiting for the requested CPU to become
        // schedulable (it may be hotplugged off). This is important for both
        // score integrity and the visible per-core usage trace.
        const ExclusivePinResult pin =
            pin_exclusive_with_wakeup(targetCpu, kExclusivePinWindowMs, nullptr);
        pinAttempts = pin.attempts;
        pinErrno = pin.lastErrno;
        cpuAfterPin = pin.cpuAfterPin;
        maskCountAfterPin = pin.maskCountAfterPin;
        wakeLoadUsed = pin.wakeLoadUsed;
        pinWaitMs = pin.waitedMs;
        pinSucceeded = pin.pinned && thread_is_pinned_exclusively_to(targetCpu);

        if (!pinSucceeded) {
            ready.store(1, std::memory_order_release);
            return;
        }

        // Construct and first-touch the measured dataset only after the
        // dedicated native worker has an exclusive one-CPU affinity mask.
        CpuSuiteWorkload prepared(workload, kSingleCoreSeed);
        ready.store(1, std::memory_order_release);
        while (!beginWarmup.load(std::memory_order_acquire))
            std::this_thread::yield();

        cpuAtWarmupStart = sched_getcpu();
        (void)prepared.runUntil(warmupEnd);
        cpuAtWarmupEnd = sched_getcpu();
        cpu_set_t warmupMask{};
        if (sched_getaffinity(0, sizeof(warmupMask), &warmupMask) == 0)
            maskCountAtWarmupEnd = CPU_COUNT(&warmupMask);
        warmupPlacementOk = cpuAtWarmupStart == targetCpu &&
            cpuAtWarmupEnd == targetCpu && maskCountAtWarmupEnd == 1 &&
            thread_is_pinned_exclusively_to(targetCpu);
        warmupReady.store(1, std::memory_order_release);
        if (!warmupPlacementOk) return;

        while (!beginMeasure.load(std::memory_order_acquire))
            std::this_thread::yield();

        cpuAtMeasureStart = sched_getcpu();
        cpu_set_t measureStartMask{};
        if (sched_getaffinity(0, sizeof(measureStartMask), &measureStartMask) == 0)
            maskCountAtMeasureStart = CPU_COUNT(&measureStartMask);
        measurementStartPlacementOk = cpuAtMeasureStart == targetCpu &&
            maskCountAtMeasureStart == 1 && thread_is_pinned_exclusively_to(targetCpu);
        if (!measurementStartPlacementOk) return;
        measurementStartTime = Clock::now();
        completedUnits = prepared.runUntil(measurementEnd);
        measurementEndTime = Clock::now();
        cpuAtMeasureEnd = sched_getcpu();
        cpu_set_t measureEndMask{};
        if (sched_getaffinity(0, sizeof(measureEndMask), &measureEndMask) == 0)
            maskCountAtMeasureEnd = CPU_COUNT(&measureEndMask);
        measurementEndExclusive = thread_is_pinned_exclusively_to(targetCpu);
    });

    while (ready.load(std::memory_order_acquire) == 0)
        std::this_thread::yield();

    if (!pinSucceeded) {
        worker.join();
        std::ostringstream failure;
        failure << "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                << ",\"threadsUsed\":1,\"cpuListSource\":\"" << cpuListSource << "\""
                << ",\"targetCpus\":[" << targetCpu << "]"
                << ",\"executionCpu\":" << cpuAfterPin
                << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
                << ",\"originalAffinityMaskCount\":" << originalMaskCount
                << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                << ",\"pinAttempts\":" << pinAttempts
                << ",\"pinErrno\":" << pinErrno
                << ",\"wakeLoadUsed\":" << (wakeLoadUsed ? "true" : "false")
                << ",\"pinWaitMs\":" << pinWaitMs
                << ",\"error\":\"exclusive_affinity_not_obtained\"}";
        return failure.str();
    }

    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_duration_ms(durationMs);
    warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
    beginWarmup.store(true, std::memory_order_release);
    while (warmupReady.load(std::memory_order_acquire) == 0)
        std::this_thread::yield();

    measurementEnd = Clock::now() + std::chrono::milliseconds(duration);
    beginMeasure.store(true, std::memory_order_release);
    worker.join();

    const double seconds = std::chrono::duration<double>(
        measurementEndTime - measurementStartTime).count();
    const double throughput = seconds > 0.0
        ? static_cast<double>(completedUnits) / seconds : 0.0;
    const bool measurementPlacementOk = measurementStartPlacementOk &&
        cpuAtMeasureEnd == targetCpu && maskCountAtMeasureEnd == 1 && measurementEndExclusive;
    const bool valid = pinSucceeded && warmupPlacementOk &&
        measurementPlacementOk && completedUnits > 0 && seconds > 0.0;
    const char* validationError = valid ? "" :
        (!warmupPlacementOk ? "affinity_lost_during_warmup" :
         (!measurementStartPlacementOk ? "affinity_not_exclusive_at_measure_start" :
          "placement_changed_during_workload"));

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (valid ? "true" : "false")
         << ",\"throughput\":" << throughput
         << ",\"affinityApplied\":" << (valid ? "true" : "false")
         << ",\"threadsUsed\":1"
         << ",\"cpuListSource\":\"" << cpuListSource << "\""
         << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration
         << ",\"targetCpus\":[" << targetCpu << "]"
         << ",\"executionCpu\":" << cpuAtMeasureStart
         << ",\"executionCpus\":[" << cpuAtMeasureStart << "]"
         << ",\"executionCpusEnd\":[" << cpuAtMeasureEnd << "]"
         << ",\"warmupCpusEnd\":[" << cpuAtWarmupEnd << "]"
         << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
         << ",\"originalAffinityMaskCount\":" << originalMaskCount
         << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
         << ",\"affinityMaskCountAtWarmupEnd\":" << maskCountAtWarmupEnd
         << ",\"affinityMaskCountAtMeasureStart\":" << maskCountAtMeasureStart
         << ",\"affinityMaskCountAtMeasureEnd\":" << maskCountAtMeasureEnd
         << ",\"executionCpuAfterPin\":" << cpuAfterPin
         << ",\"executionCpuAtWarmupStart\":" << cpuAtWarmupStart
         << ",\"executionCpuAtWarmupEnd\":" << cpuAtWarmupEnd
         << ",\"pinAttempts\":" << pinAttempts
         << ",\"pinErrno\":" << pinErrno
         << ",\"wakeLoadUsed\":" << (wakeLoadUsed ? "true" : "false")
         << ",\"pinWaitMs\":" << pinWaitMs
         << ",\"elapsedSeconds\":" << seconds
         << ",\"error\":\"" << validationError << "\"}";
    return json.str();
}

bool single_worker_placement_ok(int targetCpu, int* executionCpu, int* affinityCount) {
    const int current = sched_getcpu();
    cpu_set_t effective{};
    const bool affinityKnown =
        sched_getaffinity(0, sizeof(effective), &effective) == 0;
    const int count = affinityKnown ? CPU_COUNT(&effective) : -1;
    if (executionCpu) *executionCpu = current;
    if (affinityCount) *affinityCount = count;
    return current == targetCpu && affinityKnown && count == 1 &&
        CPU_ISSET(targetCpu, &effective);
}

uint64_t run_until_with_placement_checks(
    CpuSuiteWorkload& workload, Clock::time_point end, int targetCpu,
    bool& placementOk, bool& cancelled, int& lastCpu, int& lastMaskCount,
    int progressBasePermille, int progressSpanPermille) {
    uint64_t completed = 0;
    constexpr int kPlacementCheckIntervalMs = 20;
    const auto phaseStart = Clock::now();
    const auto phaseDuration = std::max(
        std::chrono::nanoseconds(1),
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - phaseStart));
    while (Clock::now() < end) {
        if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
            cancelled = true;
            break;
        }
        const auto sliceEnd = std::min(
            end, Clock::now() + std::chrono::milliseconds(kPlacementCheckIntervalMs));
        completed += workload.runUntil(sliceEnd);
        if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
            cancelled = true;
            break;
        }
        if (!single_worker_placement_ok(targetCpu, &lastCpu, &lastMaskCount)) {
            placementOk = false;
            break;
        }

        // The native suite runs synchronously from Kotlin's executor. Publish
        // fractional phase progress atomically so the UI can poll it while the
        // JNI call is still executing instead of remaining frozen at 50%.
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now() - phaseStart);
        const double fraction = std::clamp(
            static_cast<double>(elapsed.count()) / static_cast<double>(phaseDuration.count()),
            0.0, 1.0);
        const int phaseProgress = static_cast<int>(
            std::floor(static_cast<double>(progressSpanPermille) * fraction));
        g_singleCoreSuiteProgressPermille.store(
            progressBasePermille + phaseProgress, std::memory_order_release);
    }

    if (!cancelled && placementOk && Clock::now() >= end) {
        g_singleCoreSuiteProgressPermille.store(
            progressBasePermille + progressSpanPermille, std::memory_order_release);
    }
    return completed;
}

std::string run_single_core_suite_json(
    int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs,
    const char* cpuListSource) {
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"invalid_target_cpu\"}";
    }

    const int warmup = clamp_warmup_ms(warmupMs);
    // The app requests 2,000 ms per lane. Keep a shorter native minimum so
    // host regression tests can exercise all ten lanes without a long delay.
    const int duration = clamp_suite_duration_ms(durationMs);
    const int interTestCooldown = clamp_cooldown_ms(interTestCooldownMs);
    std::string resultJson;
    std::thread worker([&]() {
        cpu_set_t originalAffinity{};
        const bool originalAffinityKnown =
            sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
        const int originalMaskCount = originalAffinityKnown ? CPU_COUNT(&originalAffinity) : -1;
        // Wait for the target CPU even if it is currently hotplugged off.
        const ExclusivePinResult pin = pin_exclusive_with_wakeup(
            targetCpu, kExclusivePinWindowMs, &g_cancelSingleCoreSuite);
        const int pinErrno = pin.lastErrno;
        const int pinAttempts = pin.attempts;
        const int cpuAfterPin = pin.cpuAfterPin;
        const int maskCountAfterPin = pin.maskCountAfterPin;
        const bool pinSucceeded = pin.pinned && thread_is_pinned_exclusively_to(targetCpu);
        bool cancelled = pin.cancelled;

        std::ostringstream json;
        json << "{\"targetCpu\":" << targetCpu
             << ",\"threadsUsed\":1"
             << ",\"cpuListSource\":\"" << cpuListSource << "\""
             << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
             << ",\"originalAffinityMaskCount\":" << originalMaskCount
             << ",\"pinAttempts\":" << pinAttempts
             << ",\"pinErrno\":" << pinErrno
             << ",\"executionCpuAfterPin\":" << cpuAfterPin
             << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
             << ",\"wakeLoadUsed\":" << (pin.wakeLoadUsed ? "true" : "false")
             << ",\"pinWaitMs\":" << pin.waitedMs
             << ",\"results\":[";

        bool allLanesValid = pinSucceeded;
        bool firstLane = true;
        bool stopAfterFailure = !pinSucceeded || cancelled;
        for (int workloadId = 0; workloadId < kCpuSuiteWorkloadCount; ++workloadId) {
            if (!firstLane) json << ",";
            firstLane = false;

            if (stopAfterFailure) {
                json << "{\"workloadId\":" << workloadId
                     << ",\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                     << ",\"threadsUsed\":1,\"executionCpu\":-1"
                     << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                     << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                     << ",\"affinityMaskCountAtWarmupEnd\":-1"
                     << ",\"affinityMaskCountAtMeasureStart\":-1"
                     << ",\"affinityMaskCountAtMeasureEnd\":-1"
                     << ",\"pinAttempts\":" << pinAttempts
                     << ",\"pinErrno\":" << pinErrno
                     << ",\"error\":\"" << (cancelled ? "cancelled" :
                            (pinSucceeded ? "not_run_after_affinity_loss" : "exclusive_affinity_not_obtained")) << "\"}";
                allLanesValid = false;
                continue;
            }

            const int laneProgressBase = workloadId * 1000;
            g_singleCoreSuiteProgressPermille.store(laneProgressBase, std::memory_order_release);
            const bool hasCooldown = workloadId < kCpuSuiteWorkloadCount - 1 && interTestCooldown > 0;
            const int laneProgressSpan = hasCooldown ? 900 : 1000;
            const int laneTotalMs = std::max(1, warmup + duration);
            const int warmupProgressSpan = (warmup * laneProgressSpan) / laneTotalMs;
            const int measurementProgressSpan = laneProgressSpan - warmupProgressSpan;
            CpuSuiteWorkload prepared(workloadId, suite_lane_seed(workloadId));
            int cpuAtWarmupStart = -1;
            int cpuAtWarmupEnd = -1;
            int maskCountAtWarmupEnd = -1;
            int cpuAtMeasureStart = -1;
            int cpuAtMeasureEnd = -1;
            int maskCountAtMeasureStart = -1;
            int maskCountAtMeasureEnd = -1;
            bool warmupPlacementOk = single_worker_placement_ok(
                targetCpu, &cpuAtWarmupStart, nullptr);
            bool measurementPlacementOk = false;
            bool laneCancelled = false;
            uint64_t completedUnits = 0;
            double elapsedSeconds = 0.0;
            const char* laneError = "";

            if (warmupPlacementOk) {
                bool warmupRunOk = true;
                const auto warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
                (void)run_until_with_placement_checks(
                    prepared, warmupEnd, targetCpu, warmupRunOk, laneCancelled,
                    cpuAtWarmupEnd, maskCountAtWarmupEnd,
                    laneProgressBase, warmupProgressSpan);
                warmupPlacementOk = warmupRunOk && !laneCancelled &&
                    single_worker_placement_ok(targetCpu, &cpuAtWarmupEnd, &maskCountAtWarmupEnd);
            } else {
                laneError = "affinity_not_exclusive_at_warmup_start";
            }
            if (laneCancelled) laneError = "cancelled";
            if (!warmupPlacementOk && laneError[0] == '\0')
                laneError = "affinity_lost_during_warmup";

            if (warmupPlacementOk) {
                measurementPlacementOk = single_worker_placement_ok(
                    targetCpu, &cpuAtMeasureStart, &maskCountAtMeasureStart);
                if (!measurementPlacementOk) laneError = "affinity_not_exclusive_at_measure_start";
            }

            if (measurementPlacementOk) {
                bool measurementRunOk = true;
                const auto measurementStart = Clock::now();
                const auto measurementEnd = measurementStart + std::chrono::milliseconds(duration);
                completedUnits = run_until_with_placement_checks(
                    prepared, measurementEnd, targetCpu, measurementRunOk, laneCancelled,
                    cpuAtMeasureEnd, maskCountAtMeasureEnd,
                    laneProgressBase + warmupProgressSpan, measurementProgressSpan);
                elapsedSeconds = std::chrono::duration<double>(Clock::now() - measurementStart).count();
                measurementPlacementOk = measurementRunOk && !laneCancelled &&
                    single_worker_placement_ok(targetCpu, &cpuAtMeasureEnd, &maskCountAtMeasureEnd);
                if (!measurementPlacementOk && laneCancelled) laneError = "cancelled";
                else if (!measurementPlacementOk) laneError = "placement_changed_during_workload";
            }

            const bool laneValid = pinSucceeded && warmupPlacementOk &&
                measurementPlacementOk && completedUnits > 0 && elapsedSeconds > 0.0;
            if (!laneValid) {
                allLanesValid = false;
                stopAfterFailure = true;
            } else if (!hasCooldown) {
                g_singleCoreSuiteProgressPermille.store(
                    laneProgressBase + 1000, std::memory_order_release);
            }
            const double throughput = elapsedSeconds > 0.0
                ? static_cast<double>(completedUnits) / elapsedSeconds : 0.0;
            json << std::fixed << std::setprecision(6)
                 << "{\"workloadId\":" << workloadId
                 << ",\"ok\":" << (laneValid ? "true" : "false")
                 << ",\"throughput\":" << throughput
                 << ",\"affinityApplied\":" << (laneValid ? "true" : "false")
                 << ",\"threadsUsed\":1"
                 << ",\"executionCpu\":" << cpuAtMeasureStart
                 << ",\"executionCpus\":[" << (cpuAtMeasureStart >= 0 ? std::to_string(cpuAtMeasureStart) : "") << "]"
                 << ",\"executionCpusEnd\":[" << (cpuAtMeasureEnd >= 0 ? std::to_string(cpuAtMeasureEnd) : "") << "]"
                 << ",\"warmupCpusEnd\":[" << (cpuAtWarmupEnd >= 0 ? std::to_string(cpuAtWarmupEnd) : "") << "]"
                 << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                 << ",\"affinityMaskCountAtWarmupEnd\":" << maskCountAtWarmupEnd
                 << ",\"affinityMaskCountAtMeasureStart\":" << maskCountAtMeasureStart
                 << ",\"affinityMaskCountAtMeasureEnd\":" << maskCountAtMeasureEnd
                 << ",\"pinAttempts\":" << pinAttempts
                 << ",\"pinErrno\":" << pinErrno
                 << ",\"elapsedSeconds\":" << elapsedSeconds
                 << ",\"error\":\"" << laneError << "\"}";

            if (laneValid && hasCooldown) {
                const auto cooldownStart = Clock::now();
                const auto cooldownEnd = cooldownStart + std::chrono::milliseconds(interTestCooldown);
                bool cooldownPlacementOk = true;
                while (Clock::now() < cooldownEnd) {
                    if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
                        cancelled = true;
                        break;
                    }
                    int observedCpu = -1;
                    int observedMask = -1;
                    if (!single_worker_placement_ok(targetCpu, &observedCpu, &observedMask)) {
                        cooldownPlacementOk = false;
                        break;
                    }
                    const double cooldownElapsedMs =
                        std::chrono::duration<double, std::milli>(Clock::now() - cooldownStart).count();
                    const double fraction = std::clamp(
                        cooldownElapsedMs / static_cast<double>(interTestCooldown), 0.0, 1.0);
                    g_singleCoreSuiteProgressPermille.store(
                        laneProgressBase + 900 + static_cast<int>(fraction * 100.0),
                        std::memory_order_release);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                if (!cooldownPlacementOk) {
                    allLanesValid = false;
                    stopAfterFailure = true;
                } else if (!cancelled) {
                    g_singleCoreSuiteProgressPermille.store(
                        laneProgressBase + 1000, std::memory_order_release);
                }
            }
        }
        const bool suiteOk = allLanesValid && !cancelled &&
            !g_cancelSingleCoreSuite.load(std::memory_order_acquire);
        if (suiteOk) {
            g_singleCoreSuiteProgressPermille.store(kCpuSuiteWorkloadCount * 1000, std::memory_order_release);
        }
        json << "],\"cancelled\":" << (cancelled || g_cancelSingleCoreSuite.load(std::memory_order_acquire) ? "true" : "false")
             << ",\"ok\":" << (suiteOk ? "true" : "false") << "}";
        resultJson = json.str();
    });
    worker.join();
    return resultJson;
}

} // namespace

static std::string impl_runWorkload(int workload, int requestedThreads, int warmupMs, int durationMs, int targetCpu) {
    (void)requestedThreads; // Multi-core worker count comes from /possible.
    if (workload < 0 || workload >= kCpuSuiteWorkloadCount) {
        return std::string("{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"error\":\"invalid_workload_id\"}");
    }

    const bool multiCore = targetCpu < 0;
    std::vector<int> cpus;
    const char* cpuListSource = multiCore ? "possible" : "possible_selected";
    std::vector<int> possibleCpus;
    const bool possibleListKnown =
        read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus);
    if (!possibleListKnown) {
        possibleCpus = discover_present_cpus().ids;
        cpuListSource = multiCore ? "present_fallback" : "present_fallback_selected";
    }

    if (!multiCore) {
        if (std::find(possibleCpus.begin(), possibleCpus.end(), targetCpu) == possibleCpus.end()) {
            return std::string(
                "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
                "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
                "\"warmupCpusEnd\":[],\"error\":\"selected_cpu_not_possible\"}");
        }
        const std::string result = run_single_core_workload_json(
            workload, targetCpu, warmupMs, durationMs, cpuListSource);
        return std::string(result.c_str());
    }

    // One worker per possible CPU that is physically present. 'possible' can
    // list CPU IDs that do not exist on this SoC; those could never be woken.
    const CpuInventorySource present = discover_present_cpus();
    if (present.presenceKnown && !present.ids.empty()) {
        std::vector<int> filtered;
        for (int cpu : possibleCpus)
            if (std::binary_search(present.ids.begin(), present.ids.end(), cpu)) filtered.push_back(cpu);
        if (!filtered.empty()) cpus = filtered;
        else cpus = possibleCpus;
    } else {
        cpus = possibleCpus;
    }
    if (cpus.empty()) {
        return std::string(
            "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
            "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
            "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
            "\"error\":\"no_possible_cpus\"}");
    }
    if (cpus.size() > static_cast<size_t>(CPU_SETSIZE)) {
        return std::string(
            "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
            "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
            "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
            "\"error\":\"possible_cpu_count_exceeds_cpu_setsize\"}");
    }

    const int candidates = static_cast<int>(cpus.size());
    std::atomic<uint64_t> total{0};
    std::atomic<int> ready{0};
    std::atomic<int> activationPinned{0};
    std::atomic<int> activationAck{0};
    std::atomic<int> warmupReady{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> stopActivation{false};
    std::atomic<bool> beginWarmup{false};
    std::atomic<bool> abortRun{false};
    std::atomic<bool> beginMeasure{false};
    std::vector<char> pinnedFlag(static_cast<size_t>(candidates), 0);
    std::vector<int> pinErrnos(static_cast<size_t>(candidates), 0);
    std::vector<char> lostFlag(static_cast<size_t>(candidates), 0);
    std::vector<int> observedCpus(static_cast<size_t>(candidates), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(candidates), -1);
    std::vector<int> observedWarmupEnd(static_cast<size_t>(candidates), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(candidates));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(candidates));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(candidates));
    Clock::time_point warmupEnd;
    Clock::time_point end;

    // Activation: every worker runs its workload while retrying its pin, so
    // hotplug governors see all-core demand and online parked cores. Stop as
    // soon as every core is pinned; otherwise keep waiting after the minimum
    // window while cores are still coming online, up to a hard cap. Cores
    // that never come online are excluded and reported instead of failing
    // the whole run.
    constexpr int kActivationMinMs = 4000;  // only reached when some core is still offline
    constexpr int kActivationSettleMs = 1000;
    constexpr int kActivationMaxMs = 8000;
    constexpr int activationSliceMs = 25;
    constexpr int pinRetryMs = 50;

    for (int t = 0; t < candidates; ++t) {
        const int requestedCpu = cpus[static_cast<size_t>(t)];
        pool.emplace_back([&, t, requestedCpu]() {
            const size_t slot = static_cast<size_t>(t);
            CpuSuiteWorkload prepared(workload, multi_core_seed(t));
            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire))
                std::this_thread::yield();

            bool pinned = false;
            auto nextPinAttempt = Clock::now();
            while (!stopActivation.load(std::memory_order_acquire)) {
                const auto now = Clock::now();
                if (!pinned && now >= nextPinAttempt) {
                    errno = 0;
                    pinned = pin_thread(requestedCpu);
                    if (!pinned) pinErrnos[slot] = errno;
                    nextPinAttempt = now + std::chrono::milliseconds(pinRetryMs);
                    if (pinned) {
                        pinErrnos[slot] = 0;
                        activationPinned.fetch_add(1, std::memory_order_release);
                    }
                }
                (void)prepared.runUntil(Clock::now() + std::chrono::milliseconds(activationSliceMs));
            }
            pinnedFlag[slot] = pinned ? 1 : 0;
            activationAck.fetch_add(1, std::memory_order_acq_rel);
            // Unpinned workers leave so they cannot steal time from measured cores.
            if (!pinned) return;

            while (!beginWarmup.load(std::memory_order_acquire))
                std::this_thread::yield();
            if (abortRun.load(std::memory_order_acquire)) return;

            (void)prepared.runUntil(warmupEnd);
            observedWarmupEnd[slot] = sched_getcpu();
            warmupReady.fetch_add(1, std::memory_order_release);

            while (!beginMeasure.load(std::memory_order_acquire))
                std::this_thread::yield();
            observedCpus[slot] = sched_getcpu();
            workerStarts[slot] = Clock::now();
            total.fetch_add(prepared.runUntil(end), std::memory_order_relaxed);
            observedCpusEnd[slot] = sched_getcpu();
            workerEnds[slot] = Clock::now();
            // If the core was hotplugged out mid-run the kernel migrated this
            // thread and widened its mask; the measurement is contaminated.
            if (observedWarmupEnd[slot] != requestedCpu || observedCpus[slot] != requestedCpu ||
                observedCpusEnd[slot] != requestedCpu || !thread_is_pinned_exclusively_to(requestedCpu))
                lostFlag[slot] = 1;
        });
    }

    while (ready.load(std::memory_order_acquire) < candidates)
        std::this_thread::yield();
    const auto activationStart = Clock::now();
    beginActivation.store(true, std::memory_order_release);
    int lastPinned = 0;
    auto lastPinChange = activationStart;
    while (true) {
        const int pinnedNow = activationPinned.load(std::memory_order_acquire);
        const auto now = Clock::now();
        if (pinnedNow >= candidates) break;
        if (pinnedNow != lastPinned) {
            lastPinned = pinnedNow;
            lastPinChange = now;
        }
        const auto elapsed = now - activationStart;
        if (elapsed >= std::chrono::milliseconds(kActivationMaxMs)) break;
        if (elapsed >= std::chrono::milliseconds(kActivationMinMs) &&
            now - lastPinChange >= std::chrono::milliseconds(kActivationSettleMs)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    stopActivation.store(true, std::memory_order_release);
    while (activationAck.load(std::memory_order_acquire) < candidates)
        std::this_thread::yield();
    const int activationMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - activationStart).count());

    std::vector<int> active;       // indices into cpus
    std::vector<int> unavailable;  // CPU IDs that never accepted affinity
    for (int t = 0; t < candidates; ++t) {
        if (pinnedFlag[static_cast<size_t>(t)]) active.push_back(t);
        else unavailable.push_back(cpus[static_cast<size_t>(t)]);
    }

    auto writeIntList = [](std::ostringstream& out, const std::vector<int>& values) {
        for (size_t i = 0; i < values.size(); ++i) {
            if (i) out << ",";
            out << values[i];
        }
    };
    auto writeCommon = [&](std::ostringstream& out) {
        out << ",\"activationMs\":" << activationMs
            << ",\"cpuListSource\":\"" << cpuListSource << "\""
            << ",\"requestedCpus\":[";
        writeIntList(out, cpus);
        out << "],\"unavailableCpus\":[";
        writeIntList(out, unavailable);
        out << "],\"unavailablePinErrnos\":[";
        bool first = true;
        for (int t = 0; t < candidates; ++t) {
            if (pinnedFlag[static_cast<size_t>(t)]) continue;
            if (!first) out << ",";
            first = false;
            out << pinErrnos[static_cast<size_t>(t)];
        }
        out << "],\"degraded\":" << (unavailable.empty() ? "false" : "true");
    };

    if (active.empty()) {
        abortRun.store(true, std::memory_order_release);
        beginWarmup.store(true, std::memory_order_release);
        for (auto& worker : pool) worker.join();
        std::ostringstream failure;
        failure << "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                << ",\"threadsUsed\":0";
        writeCommon(failure);
        failure << ",\"executionCpu\":-1,\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[]"
                << ",\"warmupCpusEnd\":[],\"error\":\"no_cpu_could_be_activated\"}";
        const std::string result = failure.str();
        return std::string(result.c_str());
    }

    const int threads = static_cast<int>(active.size());
    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_duration_ms(durationMs);
    warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
    beginWarmup.store(true, std::memory_order_release);
    while (warmupReady.load(std::memory_order_acquire) < threads)
        std::this_thread::yield();
    end = Clock::now() + std::chrono::milliseconds(duration);
    beginMeasure.store(true, std::memory_order_release);
    for (auto& worker : pool) worker.join();

    std::vector<int> targetCpus, execStart, execEnd, warmEnd, lost;
    auto firstStart = workerStarts[static_cast<size_t>(active.front())];
    auto lastEnd = workerEnds[static_cast<size_t>(active.front())];
    for (int t : active) {
        const size_t slot = static_cast<size_t>(t);
        targetCpus.push_back(cpus[slot]);
        execStart.push_back(observedCpus[slot]);
        execEnd.push_back(observedCpusEnd[slot]);
        warmEnd.push_back(observedWarmupEnd[slot]);
        if (lostFlag[slot]) lost.push_back(cpus[slot]);
        firstStart = std::min(firstStart, workerStarts[slot]);
        lastEnd = std::max(lastEnd, workerEnds[slot]);
    }
    const double seconds = std::chrono::duration<double>(lastEnd - firstStart).count();
    const double throughput = seconds <= 0.0
        ? 0.0 : static_cast<double>(total.load(std::memory_order_relaxed)) / seconds;
    const bool placementOk = lost.empty();
    const char* error = !placementOk ? "cpu_went_offline_during_run" : "";

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << ((placementOk && total.load() > 0) ? "true" : "false")
         << ",\"throughput\":" << throughput
         << ",\"affinityApplied\":" << (placementOk ? "true" : "false")
         << ",\"threadsUsed\":" << threads;
    writeCommon(json);
    json << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration
         << ",\"executionCpu\":" << execStart.front()
         << ",\"targetCpus\":[";
    writeIntList(json, targetCpus);
    json << "],\"executionCpus\":[";
    writeIntList(json, execStart);
    json << "],\"executionCpusEnd\":[";
    writeIntList(json, execEnd);
    json << "],\"warmupCpusEnd\":[";
    writeIntList(json, warmEnd);
    json << "],\"lostCpus\":[";
    writeIntList(json, lost);
    json << "],\"elapsedSeconds\":" << seconds
         << ",\"error\":\"" << error << "\"}";
    const std::string result = json.str();
    return std::string(result.c_str());
}

static std::string impl_runSingleCoreSuite(int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs) {
    g_singleCoreSuiteProgressPermille.store(0, std::memory_order_release);
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return std::string(
            "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"invalid_target_cpu\"}");
    }

    std::vector<int> possibleCpus;
    const char* source = "possible_selected";
    if (!read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus)) {
        possibleCpus = discover_present_cpus().ids;
        source = "present_fallback_selected";
    }
    if (std::find(possibleCpus.begin(), possibleCpus.end(), targetCpu) == possibleCpus.end()) {
        return std::string(
            "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"selected_cpu_not_possible\"}");
    }

    const std::string result = run_single_core_suite_json(
        targetCpu, warmupMs, durationMs, interTestCooldownMs, source);
    return std::string(result.c_str());
}




static std::string impl_profileCore(int cpu, int warmupMs, int sampleMs, int repetitions) {
    // Profile on a dedicated native thread. The calling Java executor thread
    // must never inherit a per-core affinity mask, even if restoration fails
    // because a CPU goes offline while the probe is running.
    std::string result;
    std::thread profiler([&]() {
        result = run_core_probe_json(cpu, warmupMs, sampleMs, repetitions);
    });
    profiler.join();
    return std::string(result.c_str());
}

static std::string impl_profileAllPossibleCores(int warmupMs, int sampleMs, int repetitions, int activationMs) {
    std::vector<int> possibleCpus;
    const char* source = "possible";
    if (!read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus)) {
        source = "present_fallback";
        const CpuInventorySource present = discover_present_cpus();
        possibleCpus = present.ids;
    }
    const std::string result = run_simultaneous_core_prebench_json(
        possibleCpus, warmupMs, sampleMs, repetitions, activationMs, source);
    return std::string(result.c_str());
}

static std::string impl_getMemoryInfo() {
    const uint64_t totalRam = read_total_ram_bytes();
    const uint64_t largestCache = read_largest_cpu_cache_bytes();
    const uint64_t recommended = recommended_stream_array_bytes();

    char result[256];
    std::snprintf(result, sizeof(result),
                  "{\"totalRamBytes\":%llu,\"largestCpuCacheBytes\":%llu,"
                  "\"recommendedArrayBytes\":%llu}",
                  static_cast<unsigned long long>(totalRam),
                  static_cast<unsigned long long>(largestCache),
                  static_cast<unsigned long long>(recommended));
    return std::string(result);
}

static std::string impl_runMemoryWorkload(int kernel, int requestedThreads, int durationMs,
    int targetCpu, long long arrayBytes) {
    const std::string result = run_memory_benchmark_json(
        kernel, requestedThreads, durationMs, targetCpu,
        arrayBytes > 0 ? static_cast<uint64_t>(arrayBytes) : 0ULL);
    return std::string(result.c_str());
}

