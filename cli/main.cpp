// Insomniac desktop CLI (Linux, macOS, Windows). Runs the same benchmark
// sequence and defaults as the Android app: multi-core suite, cooldown, then
// the single-core suite on the strongest core, scored against the Nokia 8.
#include "insomniac/insomniac.h"
#include "insomniac_frontend.hpp"
#include "insomniac_result.hpp"
#ifdef INS_HAVE_GPU
#include "insomniac/insomniac_gpu.h"
#include "insomniac_gpu_frontend.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {
using insfe::Json;
using insfe::geomean;
using insfe::sleep_ms;

struct GpuOptions {
    int api = 0;  // INS_GPU_API_VULKAN / INS_GPU_API_OPENGL
    int device = -1;
    bool onscreen = false;
    int width = 1920;
    int height = 1080;
    int durationMs = 15000;
    const char* dump = nullptr;
};

struct Options {
    bool single = true;
    bool multi = true;
    int cpu = -2;  // -2 = auto
    int cooldownMs = 4000;
    int warmupMs = 2000;
    int durationMs = 2000;
    const char* jsonPath = nullptr;
    const char* resultPath = nullptr;  // signed-proof result file for the bot
    bool quiet = false;
};

void usage() {
    std::printf(
        "Insomniac %s (%s) - CPU benchmark, score generation %s\n\n"
        "usage: insomniac [command] [options]\n\n"
        "commands:\n"
        "  run (default)        multi-core then single-core suite, scored\n"
        "  info                 CPU and memory inventory (JSON)\n"
        "  memory               cache sweep + STREAM bandwidth\n"
        "  workload <id>        one workload, raw JSON (use --cpu for single-core)\n"
        "  proof <seed>         result-file proof checksums for a seed (JSON)\n"
        "  gpu                  Sakura GPU scene; see gpu options below\n"
        "  gpu-info             list GPU devices for the selected API (JSON)\n"
        "  gpu-suite            all six GPU subtests with scores\n"
        "  gpu-test <n>         one GPU subtest (0 geometry .. 5 scene), JSON\n\n"
        "options:\n"
        "  --single-only | --multi-only\n"
        "  --cpu <id>           single-core CPU (default: strongest profiled core)\n"
        "  --cooldown <s>       rest between subtests, 0-10 (default 4, same as app)\n"
        "  --json <file>        write all raw results to a file\n"
        "  --result <file>      write a result file for the Telegram bot (run, gpu-suite, memory)\n"
        "  -q, --quiet\n\n"
        "gpu options:\n"
        "  --api <vulkan|opengl|gl3> graphics API (default vulkan; opengl = GL 4.3 / GLES 3.1;\n"
        "                       gl3 = GL 3.3 / GLES 3.0, five tests, separate score version)\n"
        "  --device <n>         GPU index from gpu-info (default: discrete GPU first)\n"
        "  --onscreen           present to a window (not comparable; default offscreen)\n"
        "  --res <WxH>          render resolution (default 1920x1080, used for scores)\n"
        "  --gpu-duration <s>   measurement time (default 15)\n"
        "  --dump <file.ppm>    save frame 300 as an image\n",
        ins_engine_version(), ins_platform(), INS_SCORE_VERSION);
}

int pick_single_core_cpu(bool quiet) {
    if (!quiet && ins_affinity_supported()) std::fprintf(stderr, "Profiling cores...\n");
    return insfe::pick_single_core_cpu();
}

void print_row(int id, double throughput, double score, const std::string& note) {
    std::printf("  %-52s %14.4g %-34s %8.1f%s%s\n", ins_workload_name(id), throughput,
                ins_workload_unit(id), score, note.empty() ? "" : "  ", note.c_str());
}

struct ConsoleSink : insfe::CpuRunSink {
    bool quiet = false;
    std::string rawDoc;
    insfe::ResultFile result;
    const char* lastPhase = "";
    void status(const std::string& text) override {
        if (!quiet) std::fprintf(stderr, "\r\033[K%s", text.c_str());
    }
    void progress(double) override {}
    void row(const char* phase, int w, double t, double s, bool ok, const std::string& note) override {
        result.add_cpu_row(phase, w, t, s, ok);
        if (!quiet) std::fprintf(stderr, "\r\033[K");
        if (std::strcmp(phase, lastPhase) != 0) {
            std::printf("%s\n", phase);
            lastPhase = phase;
        }
        print_row(w, t, s, note);
        std::fflush(stdout);
    }
    void score(const char* phase, double value) override { std::printf("  %s score: %.0f\n\n", phase, value); }
    void raw_append(const char* what, const std::string& json) {
        rawDoc += std::string(",\"") + what + "\":" + json;
    }
    void raw(const char* what, const std::string& json) override {
        static int multiIndex = 0;
        if (std::strcmp(what, "multi") == 0) raw_append(("multi" + std::to_string(multiIndex++)).c_str(), json);
        else raw_append(what, json);
    }
    bool cancelled() override { return false; }
};

int run_suite(const Options& o) {
    std::printf("Insomniac %s · %s · score generation %s\n", ins_engine_version(), ins_platform(), INS_SCORE_VERSION);
    std::printf("Placement: %s\n\n", ins_affinity_supported() ? "hard affinity" : "scheduler QoS (no affinity API)");
    insfe::CpuRunOptions ro;
    ro.multi = o.multi;
    ro.single = o.single;
    ro.cpu = o.cpu;
    ro.cooldownMs = o.cooldownMs;
    ro.warmupMs = o.warmupMs;
    ro.durationMs = o.durationMs;
    ConsoleSink sink;
    sink.quiet = o.quiet;
    const insfe::CpuRunResult r = insfe::run_cpu_benchmark(ro, sink);

    if (o.single) std::printf("Single-core %.0f", r.singleScore);
    if (o.single && o.multi) std::printf("   ·   ");
    if (o.multi) std::printf("Multi-core %.0f", r.multiScore);
    std::printf("   (Nokia 8 / Snapdragon 835 multi-core = 800)%s\n", r.valid ? "" : "  [RESULT INVALID]");
    if (o.resultPath) {
        sink.result.frontend = "cli";
        sink.result.set_cpu_scores(r.singleScore, r.multiScore, o.cooldownMs);
        if (sink.result.write(o.resultPath)) std::printf("Result file: %s\n", o.resultPath);
        else std::fprintf(stderr, "cannot write %s\n", o.resultPath);
    }

    if (o.jsonPath) {
        const std::string doc = "{\"engine\":\"" + std::string(ins_engine_version()) + "\",\"platform\":\"" +
            ins_platform() + "\",\"scoreVersion\":\"" INS_SCORE_VERSION "\",\"cpuInfo\":" +
            Json(ins_get_cpu_info()).text + sink.rawDoc + ",\"multiScore\":" + std::to_string(r.multiScore) +
            ",\"singleScore\":" + std::to_string(r.singleScore) + ",\"valid\":" + (r.valid ? "true" : "false") + "}";
        if (FILE* f = std::fopen(o.jsonPath, "wb")) {
            std::fwrite(doc.data(), 1, doc.size(), f);
            std::fclose(f);
        } else {
            std::fprintf(stderr, "cannot write %s\n", o.jsonPath);
            return 1;
        }
    }
    return r.valid ? 0 : 3;
}

int run_memory(const char* resultPath) {
    std::printf("%s\n", Json(ins_get_memory_info()).text.c_str());
    const int threads = insfe::cpu_count();
    insfe::ResultFile result;
    result.kind = "memory";
    result.frontend = "cli";
    result.mode = "multi";
    result.scoreVersion = "MEM-TB-6.3";
    std::vector<std::pair<std::string, double>> stream;
    double cachePeak = 0.0;
    std::vector<std::pair<long long, double>> latency;
    const int latencyCpu = insfe::pick_single_core_cpu();
    const auto plans = insfe::memory_plans(true, true, true);
    for (size_t i = 0; i < plans.size(); ++i) {
        const auto& plan = plans[i];
        if (i && insfe::memory_rest_between(plans[i - 1], plan)) sleep_ms(insfe::kMemoryRestMs);
        Json r = insfe::run_memory_plan(plan, threads, -1, latencyCpu);
        const bool isLatency = std::string(plan.category) == "LATENCY";
        const double value = isLatency ? r.num("latencyNs", 0.0) : r.num("throughputBytesPerSec", 0.0);
        if (r.flag("ok") && value > 0.0) {
            result.tests.push_back({isLatency ? "single" : "multi", static_cast<int>(result.tests.size()),
                                    std::string(plan.category) + " " + plan.kernelName, isLatency ? "ns" : "bytes/s", value, 0.0, true,
                                    ", \"category\": " + insfe::json_str(plan.category) + ", \"kernel\": " + insfe::json_str(plan.kernelName) +
                                    ", \"arrayBytes\": " + std::to_string(plan.arrayBytes) + ", \"workingSetBytes\": " +
                                    std::to_string(static_cast<long long>(r.num("totalWorkingSetBytes", 0.0))) + ", \"threads\": " +
                                    std::to_string(isLatency ? 1 : threads) + ", \"perThreadArrays\": " +
                                    (plan.perThreadArrays ? "true" : "false")});
            if (std::string(plan.category) == "STREAM") {
                std::string k = plan.kernelName;
                for (size_t i = 1; i < k.size(); ++i) k[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(k[i])));
                stream.push_back({"stream" + k, value});
            } else if (std::string(plan.category) == "CACHE") {
                cachePeak = std::max(cachePeak, value);
            } else {
                latency.push_back({plan.arrayBytes, value});
            }
        }
        if (!r.flag("ok"))
            std::printf("%-7s %-7s %10lld B  failed: %s\n", plan.category, plan.kernelName, plan.arrayBytes,
                        r.str("error").c_str());
        else if (std::string(plan.category) == "LATENCY")
            std::printf("%-7s %-7s %10lld B  %10.2f ns\n", plan.category, plan.kernelName, plan.arrayBytes,
                        r.num("latencyNs", 0.0));
        else
            std::printf("%-7s %-7s %10lld B/array  %10.2f GB/s\n", plan.category, plan.kernelName, plan.arrayBytes,
                        r.num("throughputBytesPerSec", 0.0) / 1e9);
    }
    if (resultPath) {
        result.scores = stream;
        if (cachePeak > 0.0) result.scores.push_back({"cachePeak", cachePeak});
        if (!latency.empty()) {
            std::sort(latency.begin(), latency.end());
            result.scores.push_back({"latencySmallestNs", latency.front().second});
            result.scores.push_back({"latencyLargestNs", latency.back().second});
        }
        result.settings = {{"threads", static_cast<double>(threads)}};
        if (result.write(resultPath)) std::printf("Result file: %s\n", resultPath);
        else std::fprintf(stderr, "cannot write %s\n", resultPath);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Options o;
    std::string command = "run";
    GpuOptions g;
    int workload = -1;
    std::string proofSeed;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* {
            if (i + 1 >= argc) { usage(); std::exit(2); }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "--version") { std::printf("%s\n", ins_engine_version()); return 0; }
        else if (a == "--single-only") o.multi = false;
        else if (a == "--multi-only") o.single = false;
        else if (a == "--cpu") o.cpu = std::atoi(next());
        else if (a == "--cooldown") o.cooldownMs = std::max(0, std::min(10, std::atoi(next()))) * 1000;
        else if (a == "--json") o.jsonPath = next();
        else if (a == "--result") o.resultPath = next();
        else if (a == "-q" || a == "--quiet") o.quiet = true;
        else if (a == "--quick") { o.warmupMs = 200; o.cooldownMs = 0; }  // smoke testing only
        else if (a == "--device") g.device = std::atoi(next());
        else if (a == "--api") {
            const std::string api = next();
            if (api == "opengl" || api == "gl") g.api = 1;
            else if (api == "gl3" || api == "opengl3" || api == "gles3") g.api = 2;
            else if (api == "vulkan" || api == "vk") g.api = 0;
            else { usage(); return 2; }
        }
        else if (a == "--onscreen") g.onscreen = true;
        else if (a == "--offscreen") g.onscreen = false;
        else if (a == "--res") { if (std::sscanf(next(), "%dx%d", &g.width, &g.height) != 2) { usage(); return 2; } }
        else if (a == "--gpu-duration") g.durationMs = std::atoi(next()) * 1000;
        else if (a == "--dump") g.dump = next();
        else if (a == "run" || a == "info" || a == "memory" || a == "gpu" || a == "gpu-info") command = a;
        else if (a == "workload") { command = a; workload = std::atoi(next()); }
        else if (a == "proof") { command = a; proofSeed = next(); }
        else if (a == "gpu-test") { command = a; workload = std::atoi(next()); }
        else if (a == "gpu-suite") command = a;
        else { usage(); return 2; }
    }
    if (command == "info") {
        Json cpu(ins_get_cpu_info()), mem(ins_get_memory_info());
        std::printf("{\"platform\":\"%s\",\"engine\":\"%s\",\"cpu\":%s,\"memory\":%s}\n",
                    ins_platform(), ins_engine_version(), cpu.text.c_str(), mem.text.c_str());
        return 0;
    }
    if (command == "memory") return run_memory(o.resultPath);
    if (command == "proof") {
        std::printf("%s\n", Json(ins_result_proof(proofSeed.c_str())).text.c_str());
        return 0;
    }
#ifdef INS_HAVE_GPU
    ins_gpu_set_api(g.api == 2 ? INS_GPU_API_GL3 : g.api == 1 ? INS_GPU_API_OPENGL : INS_GPU_API_VULKAN);
    if (command == "gpu-info") {
        Json r(ins_gpu_get_info());
        std::printf("%s\n", r.text.c_str());
        return r.flag("ok") ? 0 : 3;
    }
    if (command == "gpu-test") {
        Json r(ins_gpu_run_test(workload, g.device, workload == INS_GPU_TEST_COUNT - 1 ? 2000 : 1000,
                                g.durationMs == 15000 ? 3000 : g.durationMs));
        std::printf("%s\n", r.text.c_str());
        return r.flag("ok") ? 0 : 3;
    }
    if (command == "gpu-suite") {
        std::vector<double> scores;
        insfe::ResultFile result;
        result.kind = "gpu";
        result.frontend = "cli";
        result.scoreVersion = ins_gpu_score_version();
        result.api = ins_gpu_get_api() == INS_GPU_API_OPENGL ? "opengl" : ins_gpu_get_api() == INS_GPU_API_GL3 ? "opengl3" : "vulkan";
        for (int t = 0; t < INS_GPU_TEST_COUNT; ++t) {
            const bool scene = t == INS_GPU_TEST_COUNT - 1;
            if (t) sleep_ms(3000);  // same rests as the GUIs
            Json r(ins_gpu_run_test(t, g.device, scene ? 2000 : 1000, scene ? 10000 : 3000));
            if (!o.quiet) std::fprintf(stderr, "%s\n", r.text.c_str());
            if (r.flag("unsupported")) {  // not part of this API level's score
                std::printf("%-16s %12s %-15s not supported on %s\n", ins_gpu_test_name(t), "-", "", ins_gpu_api_name(ins_gpu_get_api()));
                continue;
            }
            const double tp = r.num("throughput", 0.0);
            const double score = r.flag("ok") ? ins_gpu_score(t, tp) : 0.0;
            scores.push_back(score);
            if (result.gpuName.empty()) result.gpuName = insfe::gpu_result_device(r).str("name");
            result.tests.push_back({"gpu", t, ins_gpu_test_name(t), ins_gpu_test_unit(t), tp, score, r.flag("ok")});
            std::printf("%-16s %12.4g %-15s score %6.0f%s\n", ins_gpu_test_name(t), tp, ins_gpu_test_unit(t), score,
                        r.flag("ok") ? "" : ("  FAILED: " + r.str("error")).c_str());
            std::fflush(stdout);
        }
        std::printf("GPU score %.0f (%s, %s)\n", insfe::geomean(scores), ins_gpu_score_version(),
                    ins_gpu_api_name(ins_gpu_get_api()));
        if (o.resultPath) {
            result.scores = {{"gpu", insfe::geomean(scores)}};
            if (result.write(o.resultPath)) std::printf("Result file: %s\n", o.resultPath);
            else std::fprintf(stderr, "cannot write %s\n", o.resultPath);
        }
        return 0;
    }
    if (command == "gpu") {
        std::printf("Sakura GPU scene · %s · %dx%d · %s\n", ins_gpu_api_name(ins_gpu_get_api()), g.width, g.height,
                    g.onscreen ? "onscreen (not comparable)" : "offscreen");
        Json r(ins_gpu_run_scene(g.device, g.width, g.height, 3000, g.durationMs, g.onscreen ? 1 : 0, nullptr, g.dump));
        const bool closedEarly = r.str("error") == "window_closed" && r.num("frames", 0) > 0;
        if (!r.flag("ok") && !closedEarly) {
            std::printf("failed: %s\n%s\n", r.str("error").c_str(), r.text.c_str());
            return 3;
        }
        if (closedEarly) std::printf("window closed early; partial result\n");
        const size_t dev = r.text.find("\"device\":");
        Json device = Json::of(dev == std::string::npos ? std::string() : r.text.substr(dev));
        std::printf("GPU: %s (%s)\n", device.str("name").c_str(), device.str("driverName").c_str());
        std::printf("%.1f fps · %.2f ms/frame · %.0f frames in %.1f s\n", r.num("fps"), r.num("frameTimeMs"),
                    r.num("frames"), r.num("seconds"));
        if (g.onscreen) std::printf("present mode: %s\n", r.str("presentMode").c_str());
        if (!o.quiet) std::printf("%s\n", r.text.c_str());
        return 0;
    }
#else
    if (command == "gpu" || command == "gpu-info" || command == "gpu-test" || command == "gpu-suite") {
        std::printf("this build has no GPU benchmark\n");
        return 2;
    }
#endif
    if (command == "workload") {
        Json r(ins_run_workload(workload, 0, o.warmupMs, o.durationMs, o.cpu >= 0 ? o.cpu : -1));
        std::printf("%s\n", r.text.c_str());
        return r.flag("ok") ? 0 : 3;
    }
    return run_suite(o);
}
