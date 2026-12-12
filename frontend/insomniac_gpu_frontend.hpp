// GPU benchmark sequence shared by the desktop front ends (CLI, Windows and
// Linux GUIs), with the same settings as the Android app.
#pragma once
#include "insomniac/insomniac_gpu.h"
#include "insomniac_frontend.hpp"

#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace insfe {

// Scored run: 1920x1080 offscreen, 3 s warm-up, 15 s measured.
constexpr int kGpuWidth = 1920;
constexpr int kGpuHeight = 1080;
constexpr int kGpuWarmupMs = 3000;
constexpr int kGpuDurationMs = 15000;
// Watch mode: a window until it is closed (or two minutes).
constexpr int kGpuWatchMs = 120000;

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

} // namespace insfe
