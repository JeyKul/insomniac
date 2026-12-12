// Insomniac desktop CLI (Linux, macOS, Windows). Runs the same benchmark
// sequence and defaults as the Android app: multi-core suite, cooldown, then
// the single-core suite on the strongest core, scored against the Nokia 8.
#include "insomniac/insomniac.h"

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

struct Json {
    explicit Json(char* raw) : text(raw ? raw : "") { ins_free(raw); }
    std::string text;

    double num(const char* key, double fallback = NAN, size_t from = 0) const {
        const std::string marker = std::string("\"") + key + "\":";
        const size_t at = text.find(marker, from);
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
};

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

double geomean(const std::vector<double>& v) {
    if (v.empty()) return 0.0;
    double sum = 0.0;
    for (double x : v) {
        if (!(x > 0.0)) return 0.0;
        sum += std::log(x);
    }
    return std::exp(sum / static_cast<double>(v.size()));
}

void sleep_ms(int ms) {
    if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Same rule as the app: profile every core, pick the highest geometric mean of
// the three frozen classifier kernels. Where pinning is unsupported (Apple),
// return -1 and let QoS place the thread on a performance core.
int pick_single_core_cpu(bool quiet) {
    if (!ins_affinity_supported()) return -1;
    if (!quiet) std::fprintf(stderr, "Profiling cores...\n");
    Json prof(ins_profile_all_possible_cores(60, 160, 3, 2500));
    int best = -1;
    double bestIndex = 0.0;
    size_t pos = 0;
    while ((pos = prof.text.find("{\"id\":", pos)) != std::string::npos) {
        const int id = std::atoi(prof.text.c_str() + pos + 6);
        const size_t end = prof.text.find('}', pos);
        const std::string item = prof.text.substr(pos, end - pos);
        Json one(nullptr);
        one.text = item;
        if (item.find("\"ok\":true") != std::string::npos) {
            const double index = geomean({one.num("throughputCompiler"), one.num("throughputAes"),
                                          one.num("throughputSgemm")});
            if (index > bestIndex) {
                bestIndex = index;
                best = id;
            }
        }
        pos = end;
    }
    return best >= 0 ? best : 0;
}

void print_row(int id, double throughput, double score, const std::string& note) {
    std::printf("  %-52s %14.4g %-34s %8.1f%s%s\n", ins_workload_name(id), throughput,
                ins_workload_unit(id), score, note.empty() ? "" : "  ", note.c_str());
}

int run_suite(const Options& o) {
    std::string raw = "{\"engine\":\"" + std::string(ins_engine_version()) + "\",\"platform\":\"" +
                      ins_platform() + "\",\"scoreVersion\":\"" INS_SCORE_VERSION "\"";
    Json cpuInfo(ins_get_cpu_info());
    raw += ",\"cpuInfo\":" + cpuInfo.text;
    std::printf("Insomniac %s · %s · score generation %s\n", ins_engine_version(), ins_platform(), INS_SCORE_VERSION);
    std::printf("Placement: %s\n\n", ins_affinity_supported() ? "hard affinity" : "scheduler QoS (no affinity API)");

    double multiScore = 0.0, singleScore = 0.0;
    bool allValid = true;

    if (o.multi) {
        std::printf("Multi-core\n");
        std::vector<double> scores;
        raw += ",\"multi\":[";
        for (int w = 0; w < INS_WORKLOAD_COUNT; ++w) {
            if (w) sleep_ms(o.cooldownMs);
            Json r(ins_run_workload(w, 0, o.warmupMs, o.durationMs, -1));
            if (r.str("error") == "cpu_went_offline_during_run") {
                sleep_ms(1000);
                r = Json(ins_run_workload(w, 0, o.warmupMs, o.durationMs, -1));
            }
            raw += (w ? "," : "") + r.text;
            const bool ok = r.flag("ok");
            const double t = r.num("throughput", 0.0);
            const double s = ok ? ins_score(w, t) : 0.0;
            if (!ok) allValid = false;
            scores.push_back(s);
            std::string note;
            if (!ok) note = "INVALID " + r.str("error");
            else if (r.flag("degraded")) note = "(some CPUs offline)";
            print_row(w, t, s, note);
            std::fflush(stdout);
        }
        raw += "]";
        multiScore = geomean(scores);
        std::printf("  Multi-core score: %.0f\n\n", multiScore);
    }

    if (o.single) {
        if (o.multi) sleep_ms(o.cooldownMs);
        const int cpu = o.cpu >= -1 ? o.cpu : pick_single_core_cpu(o.quiet);
        if (cpu >= 0) std::printf("Single-core (CPU %d)\n", cpu);
        else std::printf("Single-core (scheduler-placed, user-interactive QoS)\n");
        ins_begin_single_core_suite();
        Json r(ins_run_single_core_suite(cpu, o.warmupMs, o.durationMs, o.cooldownMs));
        raw += ",\"single\":" + r.text;
        std::vector<double> scores;
        size_t pos = 0;
        for (int w = 0; w < INS_WORKLOAD_COUNT; ++w) {
            pos = r.text.find("{\"workloadId\":" + std::to_string(w) + ",", pos);
            if (pos == std::string::npos) break;
            const size_t end = r.text.find('}', pos);
            Json lane(nullptr);
            lane.text = r.text.substr(pos, end - pos);
            const bool ok = lane.flag("ok");
            const double t = lane.num("throughput", 0.0);
            const double s = ok ? ins_score(w, t) : 0.0;
            if (!ok) allValid = false;
            scores.push_back(s);
            print_row(w, t, s, ok ? "" : "INVALID " + lane.str("error"));
        }
        if (scores.size() != INS_WORKLOAD_COUNT) {
            allValid = false;
            std::printf("  single-core suite failed: %s\n", r.str("error").c_str());
        }
        singleScore = geomean(scores);
        std::printf("  Single-core score: %.0f\n\n", singleScore);
    }

    raw += ",\"multiScore\":" + std::to_string(multiScore) + ",\"singleScore\":" + std::to_string(singleScore) +
           ",\"valid\":" + (allValid ? "true" : "false") + "}";
    if (o.single) std::printf("Single-core %.0f", singleScore);
    if (o.single && o.multi) std::printf("   ·   ");
    if (o.multi) std::printf("Multi-core %.0f", multiScore);
    std::printf("   (Nokia 8 / Snapdragon 835 multi-core = 800)%s\n", allValid ? "" : "  [RESULT INVALID]");

    if (o.jsonPath) {
        if (FILE* f = std::fopen(o.jsonPath, "wb")) {
            std::fwrite(raw.data(), 1, raw.size(), f);
            std::fclose(f);
        } else {
            std::fprintf(stderr, "cannot write %s\n", o.jsonPath);
            return 1;
        }
    }
    return allValid ? 0 : 3;
}

int run_memory() {
    Json info(ins_get_memory_info());
    std::printf("%s\n", info.text.c_str());
    const long long arr = static_cast<long long>(info.num("recommendedArrayBytes", 33554432.0));
    const long long sizes[] = {16384, 65536, 262144, 1048576, 4194304};
    const char* names[] = {"COPY", "SCALE", "ADD", "TRIAD"};
    Json cpus(ins_get_cpu_info());
    int threads = 0;
    for (size_t p = 0; (p = cpus.text.find("{\"id\":", p)) != std::string::npos; ++p) ++threads;
    for (long long bytes : sizes) {
        Json r(ins_run_memory_workload(3, threads, 800, -1, bytes));
        std::printf("Cache sweep TRIAD %8lld B/array  %10.2f GB/s\n", bytes, r.num("throughputBytesPerSec", 0.0) / 1e9);
        sleep_ms(1000);
    }
    for (int k = 0; k < 4; ++k) {
        Json r(ins_run_memory_workload(k, threads, 1500, -1, arr));
        std::printf("STREAM %-5s %lld B/array  %10.2f GB/s\n", names[k], arr, r.num("throughputBytesPerSec", 0.0) / 1e9);
        sleep_ms(1000);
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
