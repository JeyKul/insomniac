// GPU benchmark sequence shared by the desktop front ends (CLI, Windows and
// Linux GUIs), with the same settings as the Android app.
#pragma once
#include "insomniac/insomniac_gpu.h"
#include "insomniac_frontend.hpp"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace insfe {

// Scene in the suite: 1920x1080 offscreen, 2 s warm-up, 10 s measured.
constexpr int kGpuWidth = 1920;
constexpr int kGpuHeight = 1080;
constexpr int kGpuWarmupMs = 2000;
constexpr int kGpuDurationMs = 10000;
// Watch mode: one 20 s flight through the scene in a window (not scored).
constexpr int kGpuWatchMs = 20000;
// Suite: each synthetic subtest warms up 1 s and measures 3 s, the scene uses
// the settings above; 3 s rest between subtests. Short bursts with rests keep
// phones near their everyday clocks instead of measuring their cooling.
constexpr int kGpuTestWarmupMs = 1000;
constexpr int kGpuTestDurationMs = 3000;
constexpr int kGpuRestMs = 3000;

struct GpuDevice {
    int index;
    std::string name;
    std::string type;  // discrete, integrated, virtual, cpu, other
};

struct GpuInfo {
    bool ok = false;
    int defaultDevice = -1;
    std::vector<GpuDevice> devices;
    std::string error;
};

// Devices of the currently selected API (ins_gpu_set_api).
inline GpuInfo gpu_info() {
    Json r(ins_gpu_get_info());
    GpuInfo info;
    info.ok = r.flag("ok");
    info.error = r.str("error");
    info.defaultDevice = static_cast<int>(r.num("defaultDevice", -1));
    for (const Json& d : r.objects("index"))
        info.devices.push_back({static_cast<int>(d.num("index")), d.str("name"), d.str("type")});
    return info;
}

// Every runnable (API, device) pair, Vulkan devices first: what the GUIs
// offer in their GPU list. The default is Vulkan's default device, or OpenGL
// when there is no Vulkan driver. Leaves the API selection at Vulkan.
struct GpuChoice {
    int api;
    int device;
    std::string label;  // "Vulkan · Adreno 750 · integrated"
    bool isDefault;
};

inline std::vector<GpuChoice> gpu_choices() {
    std::vector<GpuChoice> out;
    for (int api : {INS_GPU_API_VULKAN, INS_GPU_API_OPENGL, INS_GPU_API_GL3}) {
        ins_gpu_set_api(api);
        const GpuInfo info = gpu_info();
        for (const auto& d : info.devices) {
            std::string label = std::string(ins_gpu_api_name(api)) + " · " + d.name;
            if (api == INS_GPU_API_VULKAN) label += " · " + d.type;
            out.push_back({api, d.index, label, false});
        }
    }
    ins_gpu_set_api(INS_GPU_API_VULKAN);
    if (!out.empty()) out.front().isDefault = true;
    return out;
}

// Runs the scene and calls progress(0..1) every 200 ms meanwhile.
template <class Progress>
Json run_gpu_scene(int device, bool onscreen, Progress progress) {
    std::atomic<bool> done{false};
    std::thread poller([&]() {
        while (!done) {
            progress(ins_gpu_get_progress() / 1000.0);
            sleep_ms(200);
        }
    });
    Json r(ins_gpu_run_scene(device, kGpuWidth, kGpuHeight, onscreen ? 0 : kGpuWarmupMs,
                             onscreen ? kGpuWatchMs : kGpuDurationMs, onscreen ? 1 : 0, nullptr, nullptr));
    done = true;
    poller.join();
    return r;
}

// Average GPU time per render pass, in pass order; empty without timestamps.
inline std::vector<std::pair<std::string, double>> gpu_pass_times(const Json& r) {
    static const char* names[] = {"shadow", "reflection", "main", "sunShafts", "bloom", "composite"};
    static const char* labels[] = {"Shadow map", "Water reflection", "Main scene", "Sun shafts", "Bloom", "Composite"};
    const size_t at = r.text.find("\"passMs\":{");
    std::vector<std::pair<std::string, double>> out;
    if (at == std::string::npos) return out;
    const Json pass = Json::of(r.text.substr(at, r.text.find('}', at) - at + 1));
    for (int i = 0; i < 6; ++i) {
        const double ms = pass.num(names[i]);
        if (ms == ms) out.emplace_back(labels[i], ms);
    }
    return out;
}

// The device object nested in a run result.
inline Json gpu_result_device(const Json& r) {
    const size_t at = r.text.find("\"device\":{");
    return Json::of(at == std::string::npos ? std::string() : r.text.substr(at + 9, r.text.find('}', at) - at - 8));
}

// "3.62 G triangles/s": SI prefix for the large per-second units.
inline std::string format_gpu_throughput(double v, const char* unit) {
    static const char* prefixes[] = {"", "K ", "M ", "G ", "T "};
    int p = 0;
    if (std::string(unit) != "frames/s")
        for (; v >= 1000.0 && p < 4; ++p) v /= 1000.0;
    const bool bytes = std::string(unit) == "bytes/s";
    char buf[64];
    std::snprintf(buf, sizeof(buf), v >= 100 ? "%.0f %s%s" : v >= 10 ? "%.1f %s%s" : "%.2f %s%s", v,
                  bytes ? std::string(prefixes[p]).substr(0, 1).c_str() : prefixes[p], bytes ? "B/s" : unit);
    return buf;
}

struct GpuSuiteSink {
    virtual ~GpuSuiteSink() = default;
    virtual void status(const std::string& text) = 0;
    virtual void progress(double fraction) = 0;  // 0..1 over the whole suite
    virtual void row(int test, double throughput, double score, bool ok, const std::string& note) = 0;
    virtual void score(double value) = 0;
    virtual void raw(const std::string& json) = 0;
    virtual bool cancelled() = 0;
};

struct GpuSuiteResult {
    double score = 0.0;
    bool valid = true;
    bool cancelled = false;
    std::string device;
};

// The six subtests in order, scored against the reference phone; the GPU
// score is their geometric mean, like the CPU suites.
inline GpuSuiteResult run_gpu_suite(int device, GpuSuiteSink& sink) {
    GpuSuiteResult result;
    std::vector<double> scores;
    double weightDone = 0.0;
    auto weight = [](int t) { return t == INS_GPU_TEST_COUNT - 1 ? (kGpuWarmupMs + kGpuDurationMs) : (kGpuTestWarmupMs + kGpuTestDurationMs); };
    double weightTotal = 0.0;
    for (int t = 0; t < INS_GPU_TEST_COUNT; ++t) weightTotal += weight(t) + (t ? kGpuRestMs : 0);
    for (int t = 0; t < INS_GPU_TEST_COUNT; ++t) {
        if (t) {
            sink.status("Resting between tests");
            for (int left = kGpuRestMs; left > 0 && !sink.cancelled(); left -= 100) sleep_ms(100);
            weightDone += kGpuRestMs;
        }
        if (sink.cancelled()) { result.cancelled = true; return result; }
        sink.status(std::string("GPU · ") + ins_gpu_test_name(t));
        const bool scene = t == INS_GPU_TEST_COUNT - 1;
        std::atomic<bool> done{false};
        std::thread poller([&]() {
            while (!done) {
                if (sink.cancelled()) ins_gpu_cancel();
                sink.progress((weightDone + weight(t) * ins_gpu_get_progress() / 1000.0) / weightTotal);
                sleep_ms(200);
            }
        });
        Json r(ins_gpu_run_test(t, device, scene ? kGpuWarmupMs : kGpuTestWarmupMs,
                                scene ? kGpuDurationMs : kGpuTestDurationMs));
        done = true;
        poller.join();
        weightDone += weight(t);
        sink.raw(r.text);
        if (r.str("error") == "cancelled") { result.cancelled = true; return result; }
        if (r.flag("unsupported")) {
            // ES 3.0 / GL 3.3 have no compute shaders: not run, not scored.
            sink.row(t, 0.0, 0.0, false, "not supported on " + std::string(ins_gpu_api_name(ins_gpu_get_api())));
            continue;
        }
        const bool ok = r.flag("ok");
        const double tp = r.num("throughput", 0.0);
        const double s = ok ? ins_gpu_score(t, tp) : 0.0;
        if (!ok) result.valid = false;
        if (result.device.empty()) result.device = gpu_result_device(r).str("name");
        scores.push_back(s);
        sink.row(t, tp, s, ok, ok ? "" : "failed: " + r.str("error"));
    }
    result.score = geomean(scores);
    sink.score(result.score);
    sink.progress(1.0);
    return result;
}

} // namespace insfe
