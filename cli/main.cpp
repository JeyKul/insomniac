// Insomniac desktop CLI (Linux, macOS, Windows). Runs the same benchmark
// sequence and defaults as the Android app: multi-core suite, cooldown, then
// the single-core suite on the strongest core, scored against the Nokia 8.
#include "insomniac/insomniac.h"
#include "insomniac_frontend.hpp"

#include <algorithm>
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

struct Options {
    bool single = true;
    bool multi = true;
    int cpu = -2;  // -2 = auto
    int cooldownMs = 4000;
    int warmupMs = 2000;
    int durationMs = 2000;
    const char* jsonPath = nullptr;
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
        "  workload <id>        one workload, raw JSON (use --cpu for single-core)\n\n"
        "options:\n"
        "  --single-only | --multi-only\n"
        "  --cpu <id>           single-core CPU (default: strongest profiled core)\n"
        "  --cooldown <s>       rest between subtests, 0-10 (default 4, same as app)\n"
        "  --json <file>        write all raw results to a file\n"
        "  -q, --quiet\n",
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
    const char* lastPhase = "";
    void status(const std::string& text) override {
        if (!quiet) std::fprintf(stderr, "\r\033[K%s", text.c_str());
    }
    void progress(double) override {}
    void row(const char* phase, int w, double t, double s, bool, const std::string& note) override {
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

int run_memory() {
    std::printf("%s\n", Json(ins_get_memory_info()).text.c_str());
    const int threads = insfe::cpu_count();
    const int latencyCpu = insfe::pick_single_core_cpu();
    const auto plans = insfe::memory_plans(true, true, true);
    for (size_t i = 0; i < plans.size(); ++i) {
        const auto& plan = plans[i];
        if (i && insfe::memory_rest_between(plans[i - 1], plan)) sleep_ms(insfe::kMemoryRestMs);
        Json r = insfe::run_memory_plan(plan, threads, -1, latencyCpu);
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
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Options o;
    std::string command = "run";
    int workload = -1;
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
        else if (a == "-q" || a == "--quiet") o.quiet = true;
        else if (a == "--quick") { o.warmupMs = 200; o.cooldownMs = 0; }  // smoke testing only
        else if (a == "run" || a == "info" || a == "memory") command = a;
        else if (a == "workload") { command = a; workload = std::atoi(next()); }
        else { usage(); return 2; }
    }
    if (command == "info") {
        Json cpu(ins_get_cpu_info()), mem(ins_get_memory_info());
        std::printf("{\"platform\":\"%s\",\"engine\":\"%s\",\"cpu\":%s,\"memory\":%s}\n",
                    ins_platform(), ins_engine_version(), cpu.text.c_str(), mem.text.c_str());
        return 0;
    }
    if (command == "memory") return run_memory();
    if (command == "workload") {
        Json r(ins_run_workload(workload, 0, o.warmupMs, o.durationMs, o.cpu >= 0 ? o.cpu : -1));
        std::printf("%s\n", r.text.c_str());
        return r.flag("ok") ? 0 : 3;
    }
    return run_suite(o);
}
