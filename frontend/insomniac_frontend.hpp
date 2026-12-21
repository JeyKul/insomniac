// Helpers shared by the desktop front ends (CLI, Windows GUI) so they run the
// benchmark sequence and scoring exactly like the Android app.
#pragma once
#include "insomniac/insomniac.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace insfe {

// Owns one JSON string from the engine; tiny key lookups, no JSON library.
struct Json {
    explicit Json(char* raw = nullptr) : text(raw ? raw : "") { ins_free(raw); }
    static Json of(std::string s) { Json j; j.text = std::move(s); return j; }
    std::string text;

    double num(const char* key, double fallback = NAN) const {
        const std::string marker = std::string("\"") + key + "\":";
        const size_t at = text.find(marker);
        return at == std::string::npos ? fallback : std::strtod(text.c_str() + at + marker.size(), nullptr);
    }
    bool flag(const char* key) const {
        return text.find(std::string("\"") + key + "\":true") != std::string::npos;
    }
    std::string str(const char* key) const {
        const std::string marker = std::string("\"") + key + "\":\"";
        const size_t at = text.find(marker);
        if (at == std::string::npos) return "";
        const size_t start = at + marker.size();
        return text.substr(start, text.find('"', start) - start);
    }
    // Objects in an array that start with `{"<key>":`, e.g. profiles or suite lanes.
    std::vector<Json> objects(const char* key) const {
        std::vector<Json> out;
        const std::string marker = std::string("{\"") + key + "\":";
        for (size_t pos = text.find(marker); pos != std::string::npos; pos = text.find(marker, pos + 1))
            out.push_back(of(text.substr(pos, text.find('}', pos) - pos + 1)));
        return out;
    }
};

inline double geomean(const std::vector<double>& v) {
    if (v.empty()) return 0.0;
    double sum = 0.0;
    for (double x : v) {
        if (!(x > 0.0)) return 0.0;
        sum += std::log(x);
    }
    return std::exp(sum / static_cast<double>(v.size()));
}

inline void sleep_ms(int ms) {
    if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Same rule as the app: profile every core and pick the highest geometric mean
// of the three frozen classifier kernels. Without hard affinity (Apple) return
// -1 so QoS places the thread on a performance core.
inline int pick_single_core_cpu() {
    if (!ins_affinity_supported()) return -1;
    Json prof(ins_profile_all_possible_cores(60, 160, 3, 2500));
    int best = -1;
    double bestIndex = 0.0;
    for (const Json& p : prof.objects("id")) {
        if (!p.flag("ok")) continue;
        const double index = geomean({p.num("throughputCompiler"), p.num("throughputAes"), p.num("throughputSgemm")});
        if (index > bestIndex) {
            bestIndex = index;
            best = static_cast<int>(p.num("id"));
        }
    }
    return best >= 0 ? best : 0;
}

inline int cpu_count() {
    return static_cast<int>(Json(ins_get_cpu_info()).objects("id").size());
}

// Android memory plans: TRIAD cache sweep from 4 KiB to 4 MiB per array
// (private arrays per worker, 800 ms each), four STREAM kernels (1500 ms) on
// the recommended array size, then the latency sweep (4 KiB up to 256 MiB or
// 1/8 of RAM, 2^k and 1.5 x 2^k steps). 1 s rest between runs, none between
// two latency points.
struct MemoryPlan {
    const char* category;  // CACHE, STREAM or LATENCY
    int kernel;            // -1 for LATENCY
    const char* kernelName;
    long long arrayBytes;
    int durationMs;
    bool perThreadArrays;
};

inline std::vector<MemoryPlan> memory_plans(bool cache, bool stream, bool latency) {
    std::vector<MemoryPlan> plans;
    if (cache)
        for (long long bytes = 4096; bytes <= 4LL * 1024 * 1024; bytes *= 2)
            plans.push_back({"CACHE", 3, "TRIAD", bytes, 800, true});
    const Json info(ins_get_memory_info());
    if (stream) {
        const double recommended = info.num("recommendedArrayBytes", 16777216.0);
        const long long arr = std::max(8LL << 20, std::min(32LL << 20, static_cast<long long>(recommended)));
        const char* names[] = {"COPY", "SCALE", "ADD", "TRIAD"};
        for (int k = 0; k < 4; ++k) plans.push_back({"STREAM", k, names[k], arr, 1500, false});
    }
    if (latency) {
        const long long ram = static_cast<long long>(info.num("totalRamBytes", 0.0));
        const long long maxBytes = ram > 0 ? std::max(16LL << 20, std::min(256LL << 20, ram / 8)) : 64LL << 20;
        for (long long bytes = 4096; bytes <= maxBytes; bytes *= 2)
            for (long long size : {bytes, bytes + bytes / 2})
                if (size <= maxBytes) plans.push_back({"LATENCY", -1, "LATENCY", size, 0, false});
    }
    return plans;
}
constexpr int kMemoryRestMs = 1000;

inline bool memory_rest_between(const MemoryPlan& previous, const MemoryPlan& next) {
    return !(std::string(previous.category) == "LATENCY" && std::string(next.category) == "LATENCY");
}

// Latency is one dependent chain, so it always runs on a single CPU.
inline Json run_memory_plan(const MemoryPlan& plan, int threads, int cpu, int latencyCpu) {
    if (std::string(plan.category) == "LATENCY") return Json(ins_run_latency_point(latencyCpu, plan.arrayBytes));
    return Json(ins_run_memory_workload(plan.kernel, threads, plan.durationMs, cpu, plan.arrayBytes,
                                        plan.perThreadArrays ? 1 : 0));
}

} // namespace insfe

namespace insfe {

// ---- The CPU benchmark sequence (identical to the Android app) ----
// Multi-core: ten workloads with `cooldownMs` rest between them. Then, if
// enabled, rest again and run the single-core suite on one core (auto-picked
// unless overridden) with the same rest between lanes.
struct CpuRunOptions {
    bool multi = true;
    bool single = true;
    int cpu = -2;           // -2 auto, -1 scheduler-placed, >= 0 explicit CPU
    int cooldownMs = 4000;  // app default: 4 s, range 0..10 s
    int warmupMs = 2000;
    int durationMs = 2000;
};

struct CpuRunSink {
    virtual ~CpuRunSink() = default;
    virtual void status(const std::string& text) = 0;
    virtual void progress(double fraction) = 0;  // 0..1 over the whole run
    virtual void row(const char* phase, int workload, double throughput, double score,
                     bool ok, const std::string& note) = 0;
    virtual void score(const char* phase, double value) = 0;
    virtual void raw(const char* what, const std::string& json) = 0;
    virtual bool cancelled() = 0;
};

struct CpuRunResult {
    double multiScore = 0.0;
    double singleScore = 0.0;
    bool valid = true;
    bool cancelled = false;
};

inline CpuRunResult run_cpu_benchmark(const CpuRunOptions& o, CpuRunSink& sink) {
    CpuRunResult result;
    const int tasks = (o.multi ? INS_WORKLOAD_COUNT : 0) + (o.single ? INS_WORKLOAD_COUNT : 0);
    int done = 0;
    auto rest = [&](int ms, const char* label) {
        if (ms <= 0) return;
        sink.status(label);
        for (int left = ms; left > 0 && !sink.cancelled(); left -= 100) sleep_ms(left < 100 ? left : 100);
    };

    if (o.multi) {
        std::vector<double> scores(INS_WORKLOAD_COUNT, 0.0);
        for (int w = 0; w < INS_WORKLOAD_COUNT; ++w) {
            if (sink.cancelled()) { result.cancelled = true; return result; }
            if (w) rest(o.cooldownMs, "Resting between tests");
            if (sink.cancelled()) { result.cancelled = true; return result; }
            sink.status(std::string("Multi-core · ") + ins_workload_name(w));
            sink.progress(static_cast<double>(done) / tasks);
            Json r(ins_run_workload(w, 0, o.warmupMs, o.durationMs, -1));
            sink.raw("multi", r.text);
            const bool ok = r.flag("ok");
            const double t = r.num("throughput", 0.0);
            const double s = ok ? ins_score(w, t) : 0.0;
            if (!ok) result.valid = false;
            scores[static_cast<size_t>(w)] = s;
            std::string note;
            if (!ok) note = "invalid: " + r.str("error");
            else if (r.flag("partial"))
                note = "ran on " + std::to_string(static_cast<int>(r.num("threadsUsed", 0))) + " of " +
                       std::to_string(static_cast<int>(r.num("coresExpected", 0))) + " CPUs";
            if (ok && w == 2 && !r.str("aesImplementation").empty()) note = r.str("aesImplementation");
            sink.row("Multi-core", w, t, s, ok, note);
            ++done;
        }
        result.multiScore = ins_aggregate_score(scores.data());
        sink.score("Multi-core", result.multiScore);
    }

    if (o.single) {
        if (o.multi) rest(o.cooldownMs, "Letting the processor cool");
        if (sink.cancelled()) { result.cancelled = true; return result; }
        int cpu = o.cpu;
        if (cpu == -2) {
            sink.status("Finding the strongest core");
            cpu = pick_single_core_cpu();
        }
        sink.status(cpu >= 0 ? "Single-core · CPU " + std::to_string(cpu) : std::string("Single-core"));
        ins_begin_single_core_suite();
        // The suite call blocks; report its native progress counter meanwhile.
        bool suiteDone = false;
        std::thread poller([&]() {
            while (!suiteDone) {
                if (sink.cancelled()) ins_cancel_single_core_suite();
                const double lanes = ins_get_single_core_suite_progress() / 1000.0;
                sink.progress((done + lanes) / tasks);
                sleep_ms(200);
            }
        });
        Json r(ins_run_single_core_suite(cpu, o.warmupMs, o.durationMs, o.cooldownMs));
        suiteDone = true;
        poller.join();
        sink.raw("single", r.text);
        if (r.flag("cancelled")) { result.cancelled = true; return result; }
        std::vector<double> scores(INS_WORKLOAD_COUNT, 0.0);
        int lanes = 0;
        for (const Json& lane : r.objects("workloadId")) {
            const int w = static_cast<int>(lane.num("workloadId"));
            if (w < 0 || w >= INS_WORKLOAD_COUNT) continue;
            ++lanes;
            const bool ok = lane.flag("ok");
            const double t = lane.num("throughput", 0.0);
            const double s = ok ? ins_score(w, t) : 0.0;
            if (!ok) result.valid = false;
            scores[static_cast<size_t>(w)] = s;
            std::string note = ok ? "" : "invalid: " + lane.str("error");
            if (ok && w == 2 && !lane.str("aesImplementation").empty()) note = lane.str("aesImplementation");
            sink.row("Single-core", w, t, s, ok, note);
        }
        if (lanes != INS_WORKLOAD_COUNT) result.valid = false;
        result.singleScore = ins_aggregate_score(scores.data());
        sink.score("Single-core", result.singleScore);
    }
    sink.progress(1.0);
    return result;
}

} // namespace insfe
