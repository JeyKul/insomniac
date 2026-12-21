// Linux / Android runner: hard CPU affinity, sysfs topology, hotplug- and
// cpuset-tolerant placement. Included once into engine.cpp after workloads.inc.

namespace {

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

// ---------------------------------------------------------------------------
// Hotplug- and cpuset-tolerant CPU placement (0.9.3)
//
// Design rules:
//  * An online CPU is pinned with a single sched_setaffinity call. No load is
//    generated, so devices without hotplug (Exynos, core_ctl isolation, most
//    modern kernels) pay nothing.
//  * An offline CPU can only be brought online by the kernel's hotplug policy
//    (mpdecision, msm_hotplug, ...), which reacts to load. Only then is load
//    generated, and only the minimum: a low-power integer spin on the waiting
//    thread, plus extra low-power helper threads added one at a time while the
//    CPU stays offline. Everything stops the moment the pin succeeds.
//  * The kernel may legitimately break a pin later (CPU hot-unplugged during a
//    cooldown, cpuset change). That is no longer treated as a fatal error:
//    measurement runs in short slices, a slice whose placement changed is
//    discarded, the thread is re-pinned and measurement continues.
// ---------------------------------------------------------------------------
constexpr int kWakeBudgetMs = 4000;
constexpr int kWakeRampStepMs = 150;
constexpr int kWakeRetryMs = 10;
constexpr int kRestrictedGraceMs = 300;
constexpr int kPlacementSliceMs = 20;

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

bool cpu_currently_online(int cpu) {
    std::vector<int> online;
    if (read_cpu_list_file("/sys/devices/system/cpu/online", online))
        return std::binary_search(online.begin(), online.end(), cpu);
    if (cpu == 0) return true;
    char path[160];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
    long long value = -1;
    if (read_long_file(path, value)) return value == 1;
    return true;  // Unknown: the pin attempt itself is authoritative.
}

// CPUs the benchmark should use: physically present CPUs (which includes CPUs
// that are currently hot-unplugged), not 'possible', which on some kernels
// lists CPU IDs that do not exist on the SoC.
std::vector<int> benchmark_target_cpus(const char*& source) {
    std::vector<int> ids;
    if (read_cpu_list_file("/sys/devices/system/cpu/present", ids)) { source = "present"; return ids; }
    if (read_cpu_list_file("/sys/devices/system/cpu/possible", ids)) { source = "possible_fallback"; return ids; }
    ids = discover_present_cpus().ids;
    source = "inventory_fallback";
    return ids;
}

// Pin the calling thread to exactly one CPU. With waitForMigration, waits
// (yielding) until the thread is observed on that CPU.
bool try_pin_exclusive(int cpu, int& lastErrno, bool waitForMigration = true) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) { lastErrno = EINVAL; return false; }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    errno = 0;
    if (sched_setaffinity(0, sizeof(cpu_set_t), &set) != 0) {
        lastErrno = errno;
        return false;
    }
    lastErrno = 0;
    if (single_worker_placement_ok(cpu, nullptr, nullptr)) return true;
    if (!waitForMigration) return false;
    for (int check = 0; check < 50; ++check) {
        sched_yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (single_worker_placement_ok(cpu, nullptr, nullptr)) return true;
    }
    return false;
}

// Lets the calling thread run on any online CPU the cpuset permits.
void widen_affinity_to_online_cpus() {
    cpu_set_t wide;
    CPU_ZERO(&wide);
    for (int cpu : discover_online_cpus())
        if (cpu >= 0 && cpu < CPU_SETSIZE) CPU_SET(cpu, &wide);
    if (CPU_COUNT(&wide) > 0) (void)sched_setaffinity(0, sizeof(wide), &wide);
}

// Lowest-power way to look busy to a hotplug governor: a dependent integer
// multiply chain (low IPC, no SIMD/FP, no memory traffic).
uint64_t light_spin_until(Clock::time_point until, uint64_t state) {
    do {
        for (int i = 0; i < 2048; ++i)
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    } while (Clock::now() < until);
    return state;
}

struct WakeReport {
    bool pinned = false;
    bool restricted = false;
    bool cancelled = false;
    bool wasOffline = false;
    int attempts = 0;
    int lastErrno = 0;
    int helperThreads = 0;
    double wakeMs = 0.0;
};

WakeReport pin_with_minimal_wake(int cpu, int budgetMs, const std::atomic<bool>* cancel) {
    WakeReport report;
    const auto start = Clock::now();
    ++report.attempts;
    if (try_pin_exclusive(cpu, report.lastErrno)) {
        report.pinned = true;
        return report;
    }
    if (cpu < 0 || cpu >= CPU_SETSIZE) return report;

    const char* ignored = nullptr;
    const int maxHelpers = std::max(0, static_cast<int>(benchmark_target_cpus(ignored).size()) - 1);
    const auto deadline = start + std::chrono::milliseconds(std::max(0, budgetMs));
    std::atomic<bool> stopHelpers{false};
    std::vector<std::thread> helpers;
    auto nextHelperAt = start + std::chrono::milliseconds(kWakeRampStepMs);
    bool refusedWhileOnline = false;
    Clock::time_point refusedSince{};
    uint64_t spinState = static_cast<uint64_t>(cpu) * 0x9E3779B97F4A7C15ULL + 1U;

    while (true) {
        const auto now = Clock::now();
        if (cancel && cancel->load(std::memory_order_acquire)) { report.cancelled = true; break; }
        if (now >= deadline) break;
        const bool online = cpu_currently_online(cpu);
        if (!online) report.wasOffline = true;
        if (online && report.lastErrno == EINVAL) {
            // Online but refused: excluded by the app's cpuset. Allow a short
            // grace period (cpusets change right after focus transitions).
            if (!refusedWhileOnline) {
                refusedWhileOnline = true;
                refusedSince = now;
            } else if (now - refusedSince >= std::chrono::milliseconds(kRestrictedGraceMs)) {
                report.restricted = true;
                break;
            }
        } else {
            refusedWhileOnline = false;
        }
        if (!online && now >= nextHelperAt && static_cast<int>(helpers.size()) < maxHelpers) {
            const uint64_t seed = spinState ^ (helpers.size() + 1U);
            helpers.emplace_back([&stopHelpers, seed]() {
                // Threads inherit the creator's mask, which may be the
                // single (offline) target; widen to every online CPU so the
                // helper can actually run and register as load.
                widen_affinity_to_online_cpus();
                uint64_t state = seed;
                while (!stopHelpers.load(std::memory_order_relaxed))
                    state = light_spin_until(Clock::now() + std::chrono::milliseconds(2), state);
                publish_sink(state);
            });
            nextHelperAt = now + std::chrono::milliseconds(kWakeRampStepMs);
        }
        const auto retryAt = std::min(deadline, now + std::chrono::milliseconds(kWakeRetryMs));
        if (!online) spinState = light_spin_until(retryAt, spinState);
        else std::this_thread::sleep_until(retryAt);
        ++report.attempts;
        if (try_pin_exclusive(cpu, report.lastErrno)) {
            report.pinned = true;
            break;
        }
    }
    stopHelpers.store(true, std::memory_order_relaxed);
    for (auto& helper : helpers) helper.join();
    if (!report.pinned) widen_affinity_to_online_cpus();
    report.helperThreads = static_cast<int>(helpers.size());
    publish_sink(spinState);
    report.wakeMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    return report;
}

// Multi-worker activation shared by the CPU multi-core runner, the startup
// prebench and the multi-core memory benchmark.
enum WorkerPinState : int {
    kPinPending = 0,
    kPinPinned = 1,
    kPinRestricted = 2,
    kPinUnavailable = 3,
};

struct ActivationShared {
    std::atomic<int> resolved{0};
    std::atomic<int> pinned{0};
    std::atomic<bool> stop{false};
    Clock::time_point deadline;
};

// Runs on each worker. Pins immediately when the CPU is online. Otherwise the
// worker keeps running `load(sliceEnd)` (its real workload, or a light spin)
// so the hotplug policy sees demand for every target CPU, retrying the pin
// every 25 ms until pinned, refused by the cpuset, or the activation ends.
// Already pinned workers also keep loading their CPU until all workers are
// resolved, so a hotplug governor does not unplug them meanwhile.
template <typename LoadFn>
int activation_pin(int cpu, ActivationShared& shared, LoadFn&& load) {
    int err = 0;
    int state = kPinPending;
    bool counted = false;
    bool refusedWhileOnline = false;
    Clock::time_point refusedSince{};
    if (try_pin_exclusive(cpu, err, false)) state = kPinPinned;
    while (true) {
        if (state != kPinPending && !counted) {
            if (state == kPinPinned) shared.pinned.fetch_add(1, std::memory_order_acq_rel);
            shared.resolved.fetch_add(1, std::memory_order_acq_rel);
            counted = true;
            if (state != kPinPinned) return state;
        }
        const auto now = Clock::now();
        if (shared.stop.load(std::memory_order_acquire) || now >= shared.deadline) break;
        // Pending workers load in 25 ms slices between pin retries. Workers that
        // are already pinned only keep their core busy until the phase stops,
        // so they check the stop flag every 2 ms: when every CPU is online the
        // whole activation costs a few milliseconds of load at most.
        load(std::min(shared.deadline,
                      now + std::chrono::milliseconds(state == kPinPinned ? 2 : 25)));
        if (state == kPinPending) {
            if (try_pin_exclusive(cpu, err, false)) {
                state = kPinPinned;
            } else if (err == EINVAL && cpu_currently_online(cpu)) {
                const auto t = Clock::now();
                if (!refusedWhileOnline) { refusedWhileOnline = true; refusedSince = t; }
                else if (t - refusedSince >= std::chrono::milliseconds(kRestrictedGraceMs)) state = kPinRestricted;
            } else {
                refusedWhileOnline = false;
            }
        }
    }
    if (state == kPinPending) {
        // One last attempt at the end of the activation window.
        if (try_pin_exclusive(cpu, err, false)) state = kPinPinned;
        else state = kPinUnavailable;
    }
    if (!counted) {
        if (state == kPinPinned) shared.pinned.fetch_add(1, std::memory_order_acq_rel);
        shared.resolved.fetch_add(1, std::memory_order_acq_rel);
    }
    return state;
}

// How long an activation phase may wait for CPUs that are still offline.
// It always ends the moment every worker is resolved (pinned, restricted or
// given up), which takes a few milliseconds when every CPU is online.
struct ActivationWindow {
    int minMs;     // keep waiting at least this long for offline CPUs...
    int settleMs;  // ...then stop once no CPU came online for this long...
    int maxMs;     // ...and never wait longer than this.
    static ActivationWindow fixed(int ms) { return {ms, 0, ms}; }
    // Multi-core runs: load-driven hotplug (mpdecision, msm_hotplug) can need
    // a few seconds to online every core, and keeps onlining them one by one
    // while the load lasts. Cores that never come up are left out and
    // reported; the run proceeds on the rest.
    static ActivationWindow multiCore() { return {4000, 1000, 8000}; }
};

// Main-thread side: wait until every worker is resolved or the window ends,
// then stop the activation phase immediately.
double await_activation(ActivationShared& shared, int workers, const ActivationWindow& window) {
    const auto start = Clock::now();
    int lastPinned = 0;
    auto lastChange = start;
    while (shared.resolved.load(std::memory_order_acquire) < workers) {
        const auto now = Clock::now();
        const int pinned = shared.pinned.load(std::memory_order_acquire);
        if (pinned != lastPinned) { lastPinned = pinned; lastChange = now; }
        if (now >= shared.deadline || now - start >= std::chrono::milliseconds(window.maxMs)) break;
        if (now - start >= std::chrono::milliseconds(window.minMs) &&
            now - lastChange >= std::chrono::milliseconds(window.settleMs)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    shared.stop.store(true, std::memory_order_release);
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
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

struct MemoryArrays {
    void* mapping = nullptr;
    size_t mappingBytes = 0;
    float* a = nullptr;
    float* b = nullptr;
    float* c = nullptr;
    size_t elements = 0;

    bool allocate(size_t elementCount) {
        elements = elementCount;
        mappingBytes = elementCount * sizeof(float) * 3U;
        void* result = mmap(nullptr, mappingBytes, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (result == MAP_FAILED) { mapping = nullptr; return false; }
        mapping = result;
        a = static_cast<float*>(mapping);
        b = a + elements;
        c = b + elements;
        // First-touch initialisation outside the timed interval.
        init_memory_arrays(a, b, c, elements);
        return true;
    }
    ~MemoryArrays() { if (mapping) munmap(mapping, mappingBytes); }
};

std::string run_memory_benchmark_json(int kernel, int requestedThreads,
                                      int durationMs, int targetCpu,
                                      uint64_t requestedArrayBytes, bool perThreadArrays) {
    (void)requestedThreads;  // Multi-core memory uses every present CPU it can pin.
    if (memory_bytes_per_element(kernel) == 0) return "{\"ok\":false,\"error\":\"invalid_kernel\"}";

    const uint64_t arrayBytes = clamp_memory_array_bytes(requestedArrayBytes);
    const size_t elements = static_cast<size_t>(arrayBytes / sizeof(float));

    const char* source = "selected";
    std::vector<int> targets;
    if (targetCpu >= 0) targets.push_back(targetCpu);
    else targets = benchmark_target_cpus(source);
    if (targets.empty()) return "{\"ok\":false,\"error\":\"no_eligible_cpus\"}";
    const int workerCount = static_cast<int>(targets.size());

    // Shared mode (large-array STREAM): one set of arrays split between the
    // workers. Per-thread mode (cache sweep): every worker owns a private set
    // of arrays of the requested size, so each core works on the same
    // footprint in single- and multi-core runs.
    MemoryArrays shared;
    if (!perThreadArrays) {
        if (elements < static_cast<size_t>(workerCount) * 64ULL)
            return "{\"ok\":false,\"error\":\"invalid_working_set\"}";
        if (!shared.allocate(elements)) return "{\"ok\":false,\"error\":\"allocation_failed\"}";
        execute_memory_kernel(kernel, shared.a, shared.b, shared.c, 0, elements);
    }

    ActivationShared activation;
    std::atomic<int> ready{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> go{false};
    std::atomic<int> preparedCount{0};
    std::atomic<bool> allocationFailed{false};
    std::atomic<uint64_t> totalLogicalBytes{0};
    std::vector<int> pinState(static_cast<size_t>(workerCount), kPinPending);
    std::atomic<int> stateReady{0};
    std::vector<int> observedCpus(static_cast<size_t>(workerCount), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(workerCount), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(workerCount));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(workerCount));
    std::vector<std::pair<size_t, size_t>> ranges(static_cast<size_t>(workerCount), {0, 0});
    std::atomic<bool> rangesReady{false};
    std::atomic<int> placementEvents{0};
    WakeReport singleWake;
    Clock::time_point benchmarkEnd;
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(workerCount));

    for (int worker = 0; worker < workerCount; ++worker) {
        const int cpu = targets[static_cast<size_t>(worker)];
        workers.emplace_back([&, worker, cpu]() {
            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();
            int state = kPinPending;
            if (targetCpu >= 0) {
                singleWake = pin_with_minimal_wake(cpu, kWakeBudgetMs, nullptr);
                state = singleWake.pinned ? kPinPinned :
                        (singleWake.restricted ? kPinRestricted : kPinUnavailable);
                if (state == kPinPinned) activation.pinned.fetch_add(1, std::memory_order_acq_rel);
                activation.resolved.fetch_add(1, std::memory_order_acq_rel);
            } else {
                uint64_t spin = static_cast<uint64_t>(cpu) + 7U;
                state = activation_pin(cpu, activation, [&spin](Clock::time_point until) {
                    spin = light_spin_until(until, spin);
                });
                publish_sink(spin);
            }
            pinState[static_cast<size_t>(worker)] = state;
            stateReady.fetch_add(1, std::memory_order_release);
            while (!rangesReady.load(std::memory_order_acquire)) std::this_thread::yield();
            if (state != kPinPinned) return;

            MemoryArrays local;
            float* a = shared.a;
            float* b = shared.b;
            float* c = shared.c;
            size_t begin = ranges[static_cast<size_t>(worker)].first;
            size_t finish = ranges[static_cast<size_t>(worker)].second;
            if (perThreadArrays) {
                if (!local.allocate(elements)) allocationFailed.store(true, std::memory_order_release);
                else {
                    a = local.a; b = local.b; c = local.c;
                    begin = 0;
                    finish = elements;
                    execute_memory_kernel(kernel, a, b, c, begin, finish);
                }
            }
            preparedCount.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            if (allocationFailed.load(std::memory_order_acquire)) return;

            if (!single_worker_placement_ok(cpu, nullptr, nullptr)) {
                placementEvents.fetch_add(1, std::memory_order_relaxed);
                int err = 0;
                (void)try_pin_exclusive(cpu, err);
            }
            observedCpus[static_cast<size_t>(worker)] = sched_getcpu();
            workerStarts[static_cast<size_t>(worker)] = Clock::now();
            const uint64_t bytes = stream_until(kernel, a, b, c, begin, finish, benchmarkEnd);
            observedCpusEnd[static_cast<size_t>(worker)] = sched_getcpu();
            workerEnds[static_cast<size_t>(worker)] = Clock::now();
            totalLogicalBytes.fetch_add(bytes, std::memory_order_relaxed);
        });
    }

    while (ready.load(std::memory_order_acquire) < workerCount) std::this_thread::yield();
    const ActivationWindow window = targetCpu >= 0
        ? ActivationWindow::fixed(kWakeBudgetMs + 1000) : ActivationWindow::multiCore();
    activation.deadline = Clock::now() + std::chrono::milliseconds(window.maxMs);
    beginActivation.store(true, std::memory_order_release);
    const double activationMs = await_activation(activation, workerCount, window);
    // Every worker publishes its final pin state right after resolving.
    while (stateReady.load(std::memory_order_acquire) < workerCount) std::this_thread::yield();

    std::vector<int> usedCpus, usedWorkers, unavailable, restricted;
    for (int worker = 0; worker < workerCount; ++worker) {
        const int state = pinState[static_cast<size_t>(worker)];
        const int cpu = targets[static_cast<size_t>(worker)];
        if (state == kPinPinned) { usedCpus.push_back(cpu); usedWorkers.push_back(worker); }
        else if (state == kPinRestricted) restricted.push_back(cpu);
        else unavailable.push_back(cpu);
    }
    const int used = static_cast<int>(usedWorkers.size());
    if (!perThreadArrays && used > 0) {
        for (int index = 0; index < used; ++index) {
            size_t begin = 0, finish = 0;
            memory_worker_range(elements, used, index, begin, finish);
            ranges[static_cast<size_t>(usedWorkers[static_cast<size_t>(index)])] = {begin, finish};
        }
    }
    rangesReady.store(true, std::memory_order_release);
    while (preparedCount.load(std::memory_order_acquire) < used) std::this_thread::yield();
    benchmarkEnd = Clock::now() + std::chrono::milliseconds(std::max(kMinMemoryDurationMs, durationMs));
    go.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();

    if (used == 0) {
        std::ostringstream failure;
        failure << "{\"ok\":false,\"error\":\""
                << (!restricted.empty() ? "target_cpu_restricted" : "cpu_could_not_be_brought_online") << "\"}";
        return failure.str();
    }
    if (allocationFailed.load()) return "{\"ok\":false,\"error\":\"allocation_failed\"}";

    Clock::time_point firstStart = workerStarts[static_cast<size_t>(usedWorkers.front())];
    Clock::time_point lastEnd = workerEnds[static_cast<size_t>(usedWorkers.front())];
    std::vector<int> startCpus, endCpus;
    for (int worker : usedWorkers) {
        firstStart = std::min(firstStart, workerStarts[static_cast<size_t>(worker)]);
        lastEnd = std::max(lastEnd, workerEnds[static_cast<size_t>(worker)]);
        startCpus.push_back(observedCpus[static_cast<size_t>(worker)]);
        endCpus.push_back(observedCpusEnd[static_cast<size_t>(worker)]);
    }
    const double elapsed = std::chrono::duration<double>(lastEnd - firstStart).count();
    const uint64_t logicalBytes = totalLogicalBytes.load(std::memory_order_relaxed);
    const double throughput = elapsed > 0.0 ? static_cast<double>(logicalBytes) / elapsed : 0.0;
    const uint64_t workingSet = arrayBytes * 3ULL * (perThreadArrays ? static_cast<uint64_t>(used) : 1ULL);

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"kernel\":\"" << memory_kernel_name(kernel) << "\""
         << ",\"throughputBytesPerSec\":" << throughput
         << ",\"logicalBytes\":" << logicalBytes
         << ",\"elapsedSeconds\":" << elapsed
         << ",\"arrayBytes\":" << arrayBytes
         << ",\"totalWorkingSetBytes\":" << workingSet
         << ",\"perThreadArrays\":" << (perThreadArrays ? "true" : "false")
         << ",\"threadsUsed\":" << used
         << ",\"coresExpected\":" << workerCount
         << ",\"cpuListSource\":\"" << source << "\""
         << ",\"activationMs\":" << activationMs
         << ",\"placementEvents\":" << placementEvents.load()
         << ",\"affinityApplied\":true"
         << ",\"tolerantPlacement\":true"
         << ",\"executionCpu\":" << startCpus.front()
         << ",\"targetCpus\":";
    append_list(json, usedCpus);
    json << ",\"executionCpus\":";
    append_list(json, startCpus);
    json << ",\"executionCpusEnd\":";
    append_list(json, endCpus);
    json << ",\"unavailableCpus\":";
    append_list(json, unavailable);
    json << ",\"restrictedCpus\":";
    append_list(json, restricted);
    json << "}";
    return json.str();
}

std::string run_latency_json(int targetCpu, uint64_t requestedBytes) {
    const uint64_t bytes = clamp_latency_bytes(requestedBytes);
    std::string result;
    std::thread worker([&]() {
        WakeReport wake = pin_with_minimal_wake(targetCpu, kWakeBudgetMs, nullptr);
        if (!wake.pinned) {
            result = std::string("{\"ok\":false,\"error\":\"") +
                (wake.restricted ? "target_cpu_restricted" : "cpu_could_not_be_brought_online") + "\"}";
            return;
        }
        void* mapping = mmap(nullptr, static_cast<size_t>(bytes), PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        const size_t orderBytes = static_cast<size_t>(bytes / kLatencyLineBytes) * sizeof(uint32_t);
        void* order = mmap(nullptr, orderBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapping == MAP_FAILED || order == MAP_FAILED) {
            if (mapping != MAP_FAILED) munmap(mapping, static_cast<size_t>(bytes));
            if (order != MAP_FAILED) munmap(order, orderBytes);
            result = "{\"ok\":false,\"error\":\"allocation_failed\"}";
            return;
        }
        char* base = static_cast<char*>(mapping);
        build_latency_chain(base, bytes, static_cast<uint32_t*>(order));
        munmap(order, orderBytes);
        const LatencyMeasurement m = measure_latency_chain(base, bytes,
            [&]() { return single_worker_placement_ok(targetCpu, nullptr, nullptr); },
            [&]() { return pin_with_minimal_wake(targetCpu, kWakeBudgetMs, nullptr).pinned; });
        munmap(mapping, static_cast<size_t>(bytes));
        result = m.ok ? latency_result_json(m, bytes, targetCpu, true, wake.wasOffline, "pinned")
                      : "{\"ok\":false,\"error\":\"placement_unstable\"}";
    });
    worker.join();
    return result;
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
    // inside the app's cpuset and reject system/cgroup-restricted CPUs. An
    // offline (hot-unplugged) CPU is woken with the minimal-load procedure.
    if (!pin_with_minimal_wake(cpu, kWakeBudgetMs, nullptr).pinned) {
        sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
        return "{\"ok\":false,\"error\":\"pin_failed\"}";
    }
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
        int pinState = kPinPending;
        CoreProbeMetrics metrics;
    };
    std::vector<WorkerResult> results(possibleCpus.size());
    std::vector<std::thread> workers;
    workers.reserve(possibleCpus.size());
    std::atomic<size_t> ready{0};
    std::atomic<size_t> activationDone{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> beginMeasurement{false};
    ActivationShared activation;

    const int activation_budget = std::max(500, std::min(5000, activationMs));

    for (size_t workerIndex = 0; workerIndex < possibleCpus.size(); ++workerIndex) {
        const int targetCpu = possibleCpus[workerIndex];
        workers.emplace_back([&, workerIndex, targetCpu]() {
            cpu_set_t originalAffinity{};
            const bool originalAffinityKnown =
                sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;

            std::vector<CoreProfileWorkload> prepared;
            prepared.reserve(3);
            prepared.emplace_back(0, static_cast<uint64_t>(targetCpu + 1));
            prepared.emplace_back(2, static_cast<uint64_t>(targetCpu + 32));
            prepared.emplace_back(3, static_cast<uint64_t>(targetCpu + 63));

            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();

            // Offline CPUs are brought online with the lightest busy loop
            // that still registers as demand (dependent integer multiplies);
            // the activation ends as soon as every CPU is pinned or known to
            // be unavailable. 0.9.0 always ran the full 2.5 s window with the
            // heavy profile kernels, even when all CPUs pinned instantly. The
            // profile's own warm-up and median-of-N samples are unchanged.
            uint64_t spin = static_cast<uint64_t>(targetCpu) * 0x9E3779B97F4A7C15ULL + 11U;
            const int state = activation_pin(targetCpu, activation,
                [&spin](Clock::time_point until) { spin = light_spin_until(until, spin); });
            publish_sink(spin);
            // Frequency ramp (as in 0.9.0): the profile measures relative core
            // speed, so every pinned core runs the real profile kernels until
            // the full activation window ends and the governor has settled.
            // Only the pin-wake load is light; this ramp is the startup profile.
            if (state == kPinPinned) {
                size_t rampWorkload = 0;
                while (Clock::now() < activation.deadline) {
                    (void)prepared[rampWorkload].runUntil(
                        std::min(activation.deadline, Clock::now() + std::chrono::milliseconds(25)));
                    rampWorkload = (rampWorkload + 1U) % prepared.size();
                }
            }
            const bool pinned = state == kPinPinned && originalAffinityKnown;
            results[workerIndex].pinSucceeded = pinned;
            results[workerIndex].pinState = state;
            activationDone.fetch_add(1, std::memory_order_release);
            if (!pinned) {
                if (originalAffinityKnown)
                    (void)sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
                for (auto& workload : prepared) publish_sink(workload.sink());
                return;
            }

            while (!beginMeasurement.load(std::memory_order_acquire)) std::this_thread::yield();
            int err = 0;
            if (!single_worker_placement_ok(targetCpu, nullptr, nullptr))
                (void)try_pin_exclusive(targetCpu, err);
            results[workerIndex].metrics = measure_pinned_core_profile(
                targetCpu, warmupMs, sampleMs, repetitions, prepared, originalAffinity);
            for (auto& workload : prepared) publish_sink(workload.sink());
        });
    }

    while (ready.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    activation.deadline = Clock::now() + std::chrono::milliseconds(activation_budget);
    beginActivation.store(true, std::memory_order_release);
    const double activationElapsedMs = await_activation(activation, static_cast<int>(possibleCpus.size()),
                                                        ActivationWindow::fixed(activation_budget));
    while (activationDone.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    beginMeasurement.store(true, std::memory_order_release);

    for (auto& worker : workers) worker.join();
    const int activationReportMs = static_cast<int>(activationElapsedMs + 0.5);

    size_t profiledCount = 0;
    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"possibleCpuCount\":" << possibleCpus.size()
         << ",\"workerCount\":" << workers.size()
         << ",\"activationMs\":" << activationReportMs
         << ",\"activationBudgetMs\":" << activation_budget
         << ",\"cpuListSource\":\"" << (cpuListSource ? cpuListSource : "unknown") << "\""
         << ",\"profiles\":[";
    for (size_t i = 0; i < possibleCpus.size(); ++i) {
        if (i) json << ",";
        const int cpu = possibleCpus[i];
        const WorkerResult& worker = results[i];
        const CoreProbeMetrics& metrics = worker.metrics;
        if (worker.pinSucceeded && metrics.ok) ++profiledCount;
        const char* error = !worker.pinSucceeded ?
                                (worker.pinState == kPinRestricted ? "restricted_by_cpuset" : "activation_timeout_or_offline") :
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

} // namespace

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
    return out.str();
}

namespace {

// Result of one single-core workload lane (warm-up + measurement).
struct LaneOutcome {
    bool ok = false;
    bool cancelled = false;
    const char* error = "";
    uint64_t units = 0;
    double validSeconds = 0.0;
    int cpuAtWarmupStart = -1;
    int cpuAtWarmupEnd = -1;
    int maskAtWarmupEnd = -1;
    int cpuAtMeasureStart = -1;
    int maskAtMeasureStart = -1;
    int cpuAtMeasureEnd = -1;
    int maskAtMeasureEnd = -1;
    int repins = 0;
    int discardedSlices = 0;
    int wakeHelpers = 0;
    double wakeMs = 0.0;
    bool targetWasOffline = false;
    int pinAttempts = 0;
    int pinErrno = 0;
    int aesImplementation = -1;
};

// Make sure the calling thread is exclusively on `cpu`, waking the CPU with
// the minimal-load procedure if it is hot-unplugged.
bool ensure_pinned(int cpu, LaneOutcome& lane, const std::atomic<bool>* cancel) {
    if (single_worker_placement_ok(cpu, nullptr, nullptr)) return true;
    const WakeReport wake = pin_with_minimal_wake(cpu, kWakeBudgetMs, cancel);
    lane.pinAttempts += wake.attempts;
    lane.pinErrno = wake.lastErrno;
    lane.wakeHelpers = std::max(lane.wakeHelpers, wake.helperThreads);
    lane.wakeMs += wake.wakeMs;
    lane.targetWasOffline = lane.targetWasOffline || wake.wasOffline;
    if (wake.pinned) return true;
    if (wake.cancelled) { lane.cancelled = true; lane.error = "cancelled"; }
    else if (wake.restricted) lane.error = "cpu_restricted_by_cpuset";
    else lane.error = "cpu_could_not_be_brought_online";
    return false;
}

// Runs `durationMs` of work whose placement was verified on `cpu` before and
// after every ~20 ms slice. A slice during which the kernel moved the thread
// (hot-unplug, cpuset change) is discarded, the thread is re-pinned (waking
// the CPU if needed), re-warmed briefly, and measurement continues until the
// full verified duration has been collected. Only time and work from verified
// slices enter the throughput.
using ProgressFn = std::function<void(double)>;

bool run_verified_phase(CpuSuiteWorkload& workload, int cpu, int durationMs, bool measure,
                        LaneOutcome& lane, const std::atomic<bool>* cancel,
                        const ProgressFn& progress) {
    const double target = static_cast<double>(std::max(0, durationMs)) / 1000.0;
    const auto hardDeadline = Clock::now() +
        std::chrono::milliseconds(static_cast<int64_t>(durationMs) * 3 + 2 * kWakeBudgetMs + 1000);
    double valid = 0.0;
    uint64_t units = 0;
    bool first = true;
    int lastCpu = -1;
    int lastMask = -1;
    while (valid < target) {
        if (cancel && cancel->load(std::memory_order_acquire)) {
            lane.cancelled = true;
            lane.error = "cancelled";
            return false;
        }
        if (Clock::now() > hardDeadline) {
            lane.error = "placement_unstable";
            return false;
        }
        int cpuNow = -1;
        int maskNow = -1;
        if (!single_worker_placement_ok(cpu, &cpuNow, &maskNow)) {
            ++lane.repins;
            if (!ensure_pinned(cpu, lane, cancel)) return false;
            // A CPU that was just brought back online starts at a low clock.
            if (!first || measure)
                (void)workload.runUntil(Clock::now() + std::chrono::milliseconds(250));
            continue;
        }
        if (first) {
            if (measure) { lane.cpuAtMeasureStart = cpuNow; lane.maskAtMeasureStart = maskNow; }
            else lane.cpuAtWarmupStart = cpuNow;
            first = false;
        }
        const auto sliceStart = Clock::now();
        const auto remaining = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(target - valid));
        const auto sliceEnd = sliceStart + std::min<Clock::duration>(
            std::chrono::milliseconds(kPlacementSliceMs), remaining);
        const uint64_t done = workload.runUntil(sliceEnd);
        const auto finished = Clock::now();
        int cpuAfter = -1;
        int maskAfter = -1;
        if (single_worker_placement_ok(cpu, &cpuAfter, &maskAfter)) {
            valid += std::chrono::duration<double>(finished - sliceStart).count();
            units += done;
            lastCpu = cpuAfter;
            lastMask = maskAfter;
        } else {
            ++lane.discardedSlices;
        }
        if (progress && target > 0.0) progress(std::min(1.0, valid / target));
    }
    if (measure) {
        lane.units = units;
        lane.validSeconds = valid;
        lane.cpuAtMeasureEnd = lastCpu;
        lane.maskAtMeasureEnd = lastMask;
    } else {
        int cpuNow = -1;
        int maskNow = -1;
        single_worker_placement_ok(cpu, &cpuNow, &maskNow);
        lane.cpuAtWarmupEnd = lastCpu >= 0 ? lastCpu : cpuNow;
        lane.maskAtWarmupEnd = lastMask >= 0 ? lastMask : maskNow;
        if (lane.cpuAtWarmupStart < 0) lane.cpuAtWarmupStart = cpuNow;
    }
    return true;
}

LaneOutcome run_single_core_lane(int workloadId, int cpu, int warmupMs, int durationMs,
                                 const std::atomic<bool>* cancel,
                                 const ProgressFn& warmupProgress, const ProgressFn& measureProgress) {
    LaneOutcome lane;
    if (!ensure_pinned(cpu, lane, cancel)) return lane;
    // Construct and first-touch the dataset on the target CPU.
    CpuSuiteWorkload prepared(workloadId, suite_lane_seed(workloadId));
    if (workloadId == 2) lane.aesImplementation = prepared.aesImplementation();
    bool ok = true;
    if (warmupMs > 0)
        ok = run_verified_phase(prepared, cpu, warmupMs, false, lane, cancel, warmupProgress);
    else
        single_worker_placement_ok(cpu, &lane.cpuAtWarmupEnd, &lane.maskAtWarmupEnd);
    if (ok) ok = run_verified_phase(prepared, cpu, durationMs, true, lane, cancel, measureProgress);
    publish_sink(prepared.sink());
    lane.ok = ok && lane.units > 0 && lane.validSeconds > 0.0;
    if (ok && !lane.ok) lane.error = "no_work_completed";
    return lane;
}

void append_lane_fields(std::ostringstream& json, const LaneOutcome& lane, int maskAfterPin) {
    json << ",\"executionCpu\":" << lane.cpuAtMeasureStart
         << ",\"executionCpus\":[" << (lane.cpuAtMeasureStart >= 0 ? std::to_string(lane.cpuAtMeasureStart) : "") << "]"
         << ",\"executionCpusEnd\":[" << (lane.cpuAtMeasureEnd >= 0 ? std::to_string(lane.cpuAtMeasureEnd) : "") << "]"
         << ",\"warmupCpusEnd\":[" << (lane.cpuAtWarmupEnd >= 0 ? std::to_string(lane.cpuAtWarmupEnd) : "") << "]"
         << ",\"affinityMaskCountAfterPin\":" << maskAfterPin
         << ",\"affinityMaskCountAtWarmupEnd\":" << lane.maskAtWarmupEnd
         << ",\"affinityMaskCountAtMeasureStart\":" << lane.maskAtMeasureStart
         << ",\"affinityMaskCountAtMeasureEnd\":" << lane.maskAtMeasureEnd
         << ",\"pinAttempts\":" << lane.pinAttempts
         << ",\"pinErrno\":" << lane.pinErrno
         << ",\"repins\":" << lane.repins
         << ",\"discardedSlices\":" << lane.discardedSlices
         << ",\"wakeHelperThreads\":" << lane.wakeHelpers
         << ",\"wakeMs\":" << lane.wakeMs
         << ",\"targetWasOffline\":" << (lane.targetWasOffline ? "true" : "false")
         << ",\"tolerantPlacement\":true";
    if (lane.aesImplementation >= 0)
        json << ",\"aesImplementation\":\"" << aes_implementation_name(lane.aesImplementation) << "\"";
}

// Single workload on one CPU (Score Builder single-core runs and any other
// direct single-core request). Same placement procedure as the suite.
std::string run_single_core_workload_json(
    int workload, int targetCpu, int warmupMs, int durationMs,
    const char* cpuListSource) {
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
               "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
               "\"warmupCpusEnd\":[],\"error\":\"invalid_target_cpu\"}";
    }
    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_duration_ms(durationMs);
    std::string result;
    std::thread worker([&]() {
        cpu_set_t originalAffinity{};
        const bool originalAffinityKnown =
            sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
        const LaneOutcome lane = run_single_core_lane(workload, targetCpu, warmup, duration,
                                                      nullptr, nullptr, nullptr);
        const double throughput = lane.validSeconds > 0.0
            ? static_cast<double>(lane.units) / lane.validSeconds : 0.0;
        std::ostringstream json;
        json << std::fixed << std::setprecision(6)
             << "{\"ok\":" << (lane.ok ? "true" : "false")
             << ",\"throughput\":" << throughput
             << ",\"affinityApplied\":" << (lane.ok ? "true" : "false")
             << ",\"threadsUsed\":1"
             << ",\"cpuListSource\":\"" << cpuListSource << "\""
             << ",\"warmupMs\":" << warmup
             << ",\"measuredDurationMs\":" << duration
             << ",\"targetCpus\":[" << targetCpu << "]"
             << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
             << ",\"originalAffinityMaskCount\":" << (originalAffinityKnown ? CPU_COUNT(&originalAffinity) : -1);
        append_lane_fields(json, lane, lane.maskAtWarmupEnd);
        json << ",\"executionCpuAtWarmupStart\":" << lane.cpuAtWarmupStart
             << ",\"executionCpuAtWarmupEnd\":" << lane.cpuAtWarmupEnd
             << ",\"elapsedSeconds\":" << lane.validSeconds
             << ",\"error\":\"" << lane.error << "\"}";
        result = json.str();
    });
    worker.join();
    return result;
}

std::string run_single_core_suite_json(
    int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs,
    const char* cpuListSource) {
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"invalid_target_cpu\"}";
    }

    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_suite_duration_ms(durationMs);
    const int interTestCooldown = clamp_cooldown_ms(interTestCooldownMs);
    std::string resultJson;
    std::thread worker([&]() {
        cpu_set_t originalAffinity{};
        const bool originalAffinityKnown =
            sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
        const int originalMaskCount = originalAffinityKnown ? CPU_COUNT(&originalAffinity) : -1;

        // Initial placement (waking the CPU if it is hot-unplugged).
        LaneOutcome initial;
        const bool initiallyPinned = ensure_pinned(targetCpu, initial, &g_cancelSingleCoreSuite);
        int cpuAfterPin = -1;
        int maskCountAfterPin = -1;
        single_worker_placement_ok(targetCpu, &cpuAfterPin, &maskCountAfterPin);
        bool cancelled = initial.cancelled;

        std::ostringstream json;
        json << "{\"targetCpu\":" << targetCpu
             << ",\"threadsUsed\":1"
             << ",\"cpuListSource\":\"" << cpuListSource << "\""
             << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
             << ",\"originalAffinityMaskCount\":" << originalMaskCount
             << ",\"pinAttempts\":" << initial.pinAttempts
             << ",\"pinErrno\":" << initial.pinErrno
             << ",\"executionCpuAfterPin\":" << cpuAfterPin
             << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
             << ",\"targetWasOffline\":" << (initial.targetWasOffline ? "true" : "false")
             << ",\"wakeMs\":" << std::fixed << std::setprecision(3) << initial.wakeMs
             << ",\"wakeHelperThreads\":" << initial.wakeHelpers
             << ",\"tolerantPlacement\":true"
             << ",\"results\":[";

        bool allLanesValid = initiallyPinned;
        bool stopAfterFailure = !initiallyPinned || cancelled;
        for (int workloadId = 0; workloadId < kCpuSuiteWorkloadCount; ++workloadId) {
            if (workloadId) json << ",";

            if (stopAfterFailure) {
                json << "{\"workloadId\":" << workloadId
                     << ",\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                     << ",\"threadsUsed\":1,\"executionCpu\":-1"
                     << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                     << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                     << ",\"affinityMaskCountAtWarmupEnd\":-1"
                     << ",\"affinityMaskCountAtMeasureStart\":-1"
                     << ",\"affinityMaskCountAtMeasureEnd\":-1"
                     << ",\"pinAttempts\":" << initial.pinAttempts
                     << ",\"pinErrno\":" << initial.pinErrno
                     << ",\"error\":\"" << (cancelled ? "cancelled" :
                            (initiallyPinned ? "not_run_after_lane_failure" : initial.error)) << "\"}";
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
            const ProgressFn warmupProgress = [&](double fraction) {
                g_singleCoreSuiteProgressPermille.store(
                    laneProgressBase + static_cast<int>(std::floor(warmupProgressSpan * fraction)),
                    std::memory_order_release);
            };
            const ProgressFn measureProgress = [&](double fraction) {
                g_singleCoreSuiteProgressPermille.store(
                    laneProgressBase + warmupProgressSpan +
                        static_cast<int>(std::floor(measurementProgressSpan * fraction)),
                    std::memory_order_release);
            };

            const LaneOutcome lane = run_single_core_lane(
                workloadId, targetCpu, warmup, duration, &g_cancelSingleCoreSuite,
                warmupProgress, measureProgress);
            if (lane.cancelled) cancelled = true;
            if (!lane.ok) {
                allLanesValid = false;
                stopAfterFailure = true;
            } else if (!hasCooldown) {
                g_singleCoreSuiteProgressPermille.store(laneProgressBase + 1000, std::memory_order_release);
            }
            const double throughput = lane.validSeconds > 0.0
                ? static_cast<double>(lane.units) / lane.validSeconds : 0.0;
            json << std::fixed << std::setprecision(6)
                 << "{\"workloadId\":" << workloadId
                 << ",\"ok\":" << (lane.ok ? "true" : "false")
                 << ",\"throughput\":" << throughput
                 << ",\"affinityApplied\":" << (lane.ok ? "true" : "false")
                 << ",\"threadsUsed\":1";
            append_lane_fields(json, lane, maskCountAfterPin);
            json << ",\"elapsedSeconds\":" << lane.validSeconds
                 << ",\"error\":\"" << lane.error << "\"}";

            if (lane.ok && hasCooldown) {
                // Cooldown is a plain rest. The thread stays nominally pinned,
                // but if a hotplug governor unplugs the idle CPU meanwhile
                // (and the kernel breaks the pin), that is expected: the next
                // lane re-pins and, only if needed, wakes the CPU again. 0.9.0
                // aborted the whole suite in this situation.
                const auto cooldownStart = Clock::now();
                const auto cooldownEnd = cooldownStart + std::chrono::milliseconds(interTestCooldown);
                while (Clock::now() < cooldownEnd) {
                    if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
                        cancelled = true;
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
                if (cancelled) stopAfterFailure = true;
                else g_singleCoreSuiteProgressPermille.store(laneProgressBase + 1000, std::memory_order_release);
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

// Multi-core CPU workload: one worker per present CPU, SPECrate style.
std::string run_multi_core_workload_json(int workload, int warmupMs, int durationMs) {
    const char* cpuListSource = "present";
    const std::vector<int> cpus = benchmark_target_cpus(cpuListSource);
    if (cpus.empty()) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
               "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
               "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
               "\"error\":\"no_present_cpus\"}";
    }
    if (cpus.size() > static_cast<size_t>(CPU_SETSIZE)) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
               "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
               "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
               "\"error\":\"cpu_count_exceeds_cpu_setsize\"}";
    }

    const int threads = static_cast<int>(cpus.size());
    std::atomic<uint64_t> total{0};
    std::atomic<int> ready{0};
    std::atomic<int> warmupReady{0};
    std::atomic<int> stateReady{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> beginWarmup{false};
    std::atomic<bool> beginMeasure{false};
    std::atomic<int> placementEvents{0};
    std::atomic<int> aesImplementation{-1};
    ActivationShared activation;
    std::vector<int> pinState(static_cast<size_t>(threads), kPinPending);
    std::vector<int> observedCpus(static_cast<size_t>(threads), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(threads), -1);
    std::vector<int> observedWarmupEnd(static_cast<size_t>(threads), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(threads));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(threads));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(threads));
    Clock::time_point warmupEnd;
    Clock::time_point end;

    // Keeps a worker on its CPU through warm-up/measurement. If the kernel
    // moves it (thermal core shutdown, cpuset change) it is re-pinned at the
    // next slice; its work still counts, because multi-core throughput is the
    // total work the device actually delivered in the measured window.
    auto runPlaced = [&](CpuSuiteWorkload& prepared, int cpu, Clock::time_point until) -> uint64_t {
        uint64_t done = 0;
        while (Clock::now() < until) {
            done += prepared.runUntil(std::min(until, Clock::now() + std::chrono::milliseconds(kPlacementSliceMs)));
            if (!single_worker_placement_ok(cpu, nullptr, nullptr)) {
                placementEvents.fetch_add(1, std::memory_order_relaxed);
                int err = 0;
                (void)try_pin_exclusive(cpu, err, false);
            }
        }
        return done;
    };

    for (int t = 0; t < threads; ++t) {
        const int requestedCpu = cpus[static_cast<size_t>(t)];
        pool.emplace_back([&, t, requestedCpu]() {
            CpuSuiteWorkload prepared(workload, multi_core_seed(t));
            if (workload == 2) aesImplementation.store(prepared.aesImplementation(), std::memory_order_relaxed);
            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();

            // Activation load is the lightest busy loop that still counts as
            // demand for a hotplug governor (a dependent integer multiply
            // chain, no SIMD/FP/memory traffic). It only runs while some CPU
            // is still offline; the real warm-up follows.
            uint64_t spin = static_cast<uint64_t>(requestedCpu) * 0x2545F4914F6CDD1DULL + 3U;
            const int state = activation_pin(requestedCpu, activation, [&spin](Clock::time_point until) {
                spin = light_spin_until(until, spin);
            });
            publish_sink(spin);
            pinState[static_cast<size_t>(t)] = state;
            stateReady.fetch_add(1, std::memory_order_release);
            while (!beginWarmup.load(std::memory_order_acquire)) std::this_thread::yield();
            if (state != kPinPinned) {
                publish_sink(prepared.sink());
                return;
            }

            (void)runPlaced(prepared, requestedCpu, warmupEnd);
            observedWarmupEnd[static_cast<size_t>(t)] = sched_getcpu();
            warmupReady.fetch_add(1, std::memory_order_release);

            while (!beginMeasure.load(std::memory_order_acquire)) std::this_thread::yield();
            if (!single_worker_placement_ok(requestedCpu, nullptr, nullptr)) {
                placementEvents.fetch_add(1, std::memory_order_relaxed);
                int err = 0;
                (void)try_pin_exclusive(requestedCpu, err, false);
            }
            observedCpus[static_cast<size_t>(t)] = sched_getcpu();
            workerStarts[static_cast<size_t>(t)] = Clock::now();
            total.fetch_add(runPlaced(prepared, requestedCpu, end), std::memory_order_relaxed);
            workerEnds[static_cast<size_t>(t)] = Clock::now();
            observedCpusEnd[static_cast<size_t>(t)] = sched_getcpu();
            publish_sink(prepared.sink());
        });
    }

    while (ready.load(std::memory_order_acquire) < threads) std::this_thread::yield();
    const ActivationWindow window = ActivationWindow::multiCore();
    activation.deadline = Clock::now() + std::chrono::milliseconds(window.maxMs);
    beginActivation.store(true, std::memory_order_release);
    const double activationMs = await_activation(activation, threads, window);
    while (stateReady.load(std::memory_order_acquire) < threads) std::this_thread::yield();

    std::vector<int> used, unavailable, restricted;
    for (int t = 0; t < threads; ++t) {
        const int cpu = cpus[static_cast<size_t>(t)];
        const int state = pinState[static_cast<size_t>(t)];
        if (state == kPinPinned) used.push_back(t);
        else if (state == kPinRestricted) restricted.push_back(cpu);
        else unavailable.push_back(cpu);
    }
    const int usedCount = static_cast<int>(used.size());
    const int warmup = clamp_warmup_ms(warmupMs);
    const int duration = clamp_duration_ms(durationMs);
    warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
    beginWarmup.store(true, std::memory_order_release);
    while (warmupReady.load(std::memory_order_acquire) < usedCount) std::this_thread::yield();
    end = Clock::now() + std::chrono::milliseconds(duration);
    beginMeasure.store(true, std::memory_order_release);
    for (auto& worker : pool) worker.join();

    if (usedCount == 0) {
        std::ostringstream failure;
        failure << "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                << ",\"threadsUsed\":0,\"coresExpected\":" << threads
                << ",\"activationMs\":" << activationMs
                << ",\"cpuListSource\":\"" << cpuListSource << "\""
                << ",\"executionCpu\":-1,\"targetCpus\":[],\"requestedCpus\":";
        append_list(failure, cpus);
        failure << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                << ",\"error\":\"no_cpu_could_be_pinned\"}";
        return failure.str();
    }

    std::vector<int> usedCpus, startCpus, endCpus, warmCpus;
    auto firstStart = workerStarts[static_cast<size_t>(used.front())];
    auto lastEnd = workerEnds[static_cast<size_t>(used.front())];
    for (int t : used) {
        usedCpus.push_back(cpus[static_cast<size_t>(t)]);
        startCpus.push_back(observedCpus[static_cast<size_t>(t)]);
        endCpus.push_back(observedCpusEnd[static_cast<size_t>(t)]);
        warmCpus.push_back(observedWarmupEnd[static_cast<size_t>(t)]);
        firstStart = std::min(firstStart, workerStarts[static_cast<size_t>(t)]);
        lastEnd = std::max(lastEnd, workerEnds[static_cast<size_t>(t)]);
    }
    const double seconds = std::chrono::duration<double>(lastEnd - firstStart).count();
    const double throughput = seconds <= 0.0
        ? 0.0 : static_cast<double>(total.load(std::memory_order_relaxed)) / seconds;
    const bool partial = usedCount < threads;

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (total.load() > 0 ? "true" : "false")
         << ",\"throughput\":" << throughput
         << ",\"affinityApplied\":true"
         << ",\"tolerantPlacement\":true"
         << ",\"threadsUsed\":" << usedCount
         << ",\"coresExpected\":" << threads
         << ",\"partial\":" << (partial ? "true" : "false")
         << ",\"placementEvents\":" << placementEvents.load()
         << ",\"activationMs\":" << activationMs
         << ",\"cpuListSource\":\"" << cpuListSource << "\""
         << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration
         << ",\"executionCpu\":" << startCpus.front()
         << ",\"targetCpus\":";
    append_list(json, usedCpus);
    json << ",\"requestedCpus\":";
    append_list(json, cpus);
    json << ",\"unavailableCpus\":";
    append_list(json, unavailable);
    json << ",\"restrictedCpus\":";
    append_list(json, restricted);
    json << ",\"executionCpus\":";
    append_list(json, startCpus);
    json << ",\"executionCpusEnd\":";
    append_list(json, endCpus);
    json << ",\"warmupCpusEnd\":";
    append_list(json, warmCpus);
    if (workload == 2 && aesImplementation.load() >= 0)
        json << ",\"aesImplementation\":\"" << aes_implementation_name(aesImplementation.load()) << "\"";
    json << ",\"elapsedSeconds\":" << seconds << "}";
    return json.str();
}

} // namespace

namespace {
// Single-core requests may target any kernel-possible CPU (Developer settings
// and Score Builder can select a currently offline CPU).
bool selected_cpu_possible(int targetCpu, const char*& source) {
    std::vector<int> possibleCpus;
    source = "possible_selected";
    if (!read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus)) {
        possibleCpus = discover_present_cpus().ids;
        source = "present_fallback_selected";
    }
    return std::find(possibleCpus.begin(), possibleCpus.end(), targetCpu) != possibleCpus.end();
}
} // namespace

static std::string impl_runWorkload(int workload, int requestedThreads, int warmupMs, int durationMs, int targetCpu) {
    (void)requestedThreads;  // Multi-core worker count comes from /present.
    if (workload < 0 || workload >= kCpuSuiteWorkloadCount)
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"error\":\"invalid_workload_id\"}";
    if (targetCpu >= 0) {
        const char* cpuListSource = nullptr;
        if (!selected_cpu_possible(targetCpu, cpuListSource)) {
            return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
                   "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
                   "\"warmupCpusEnd\":[],\"error\":\"selected_cpu_not_possible\"}";
        }
        return run_single_core_workload_json(workload, targetCpu, warmupMs, durationMs, cpuListSource);
    }
    return run_multi_core_workload_json(workload, warmupMs, durationMs);
}

static std::string impl_runSingleCoreSuite(int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs) {
    g_singleCoreSuiteProgressPermille.store(0, std::memory_order_release);
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE)
        return "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"invalid_target_cpu\"}";
    const char* source = nullptr;
    if (!selected_cpu_possible(targetCpu, source))
        return "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"selected_cpu_not_possible\"}";
    return run_single_core_suite_json(targetCpu, warmupMs, durationMs, interTestCooldownMs, source);
}

static std::string impl_profileCore(int cpu, int warmupMs, int sampleMs, int repetitions) {
    // Profile on a dedicated native thread. The caller's thread must never
    // inherit a per-core affinity mask, even if restoration fails because a
    // CPU goes offline while the probe is running.
    std::string result;
    std::thread profiler([&]() { result = run_core_probe_json(cpu, warmupMs, sampleMs, repetitions); });
    profiler.join();
    return result;
}

static std::string impl_profileAllPossibleCores(int warmupMs, int sampleMs, int repetitions, int activationMs) {
    // Profile every physically present CPU (hot-unplugged ones included; the
    // activation phase wakes them with the minimum load). 'possible' can list
    // IDs that do not exist on the SoC and is only used as a fallback.
    const char* source = "present";
    const std::vector<int> targetCpus = benchmark_target_cpus(source);
    return run_simultaneous_core_prebench_json(targetCpus, warmupMs, sampleMs, repetitions, activationMs, source);
}

static std::string impl_getMemoryInfo() {
    const uint64_t totalRam = read_total_ram_bytes();
    const uint64_t largestCache = read_largest_cpu_cache_bytes();
    char result[256];
    std::snprintf(result, sizeof(result),
                  "{\"totalRamBytes\":%llu,\"largestCpuCacheBytes\":%llu,\"recommendedArrayBytes\":%llu}",
                  static_cast<unsigned long long>(totalRam),
                  static_cast<unsigned long long>(largestCache),
                  static_cast<unsigned long long>(compute_recommended_stream_bytes(totalRam, largestCache)));
    return result;
}

static std::string impl_runMemoryWorkload(int kernel, int requestedThreads, int durationMs, int targetCpu,
                                          long long arrayBytes, bool perThreadArrays) {
    // Dedicated native thread so the caller never inherits a per-core mask.
    std::string result;
    std::thread runner([&]() {
        result = run_memory_benchmark_json(kernel, requestedThreads, durationMs, targetCpu,
                                           arrayBytes > 0 ? static_cast<uint64_t>(arrayBytes) : 0ULL,
                                           perThreadArrays);
    });
    runner.join();
    return result;
}

static std::string impl_runLatencyPoint(int targetCpu, long long bytes) {
    if (targetCpu < 0) {
        // No CPU chosen: the startup single-core rule is the app's job; here
        // the strongest-guess default is the first runnable CPU.
        const std::vector<int> runnable = discover_runnable_cpus();
        targetCpu = runnable.empty() ? 0 : runnable.front();
    }
    return run_latency_json(targetCpu, bytes > 0 ? static_cast<uint64_t>(bytes) : 0ULL);
}
