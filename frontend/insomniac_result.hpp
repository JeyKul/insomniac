// Result files for the desktop front ends (docs/RESULT_FORMAT.md): a readable
// JSON payload plus the engine proof for its exact text.
#pragma once
#include "insomniac/insomniac.h"
#include "insomniac_frontend.hpp"
#include "insomniac_sysinfo.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef RRF_SUBKEY_WOW6464KEY
#define RRF_SUBKEY_WOW6464KEY 0x00010000
#endif
#endif

namespace insfe {

// ---- SHA-256 (FIPS 180-4), only for the payload hash.
inline std::string sha256_hex(const std::string& data) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string msg = data;
    const uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
    msg.push_back(static_cast<char>(0x80));
    while (msg.size() % 64 != 56) msg.push_back('\0');
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<char>((bits >> (i * 8)) & 0xff));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (static_cast<uint32_t>(static_cast<unsigned char>(msg[off + i * 4])) << 24) |
                   (static_cast<uint32_t>(static_cast<unsigned char>(msg[off + i * 4 + 1])) << 16) |
                   (static_cast<uint32_t>(static_cast<unsigned char>(msg[off + i * 4 + 2])) << 8) |
                   static_cast<uint32_t>(static_cast<unsigned char>(msg[off + i * 4 + 3]));
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    char out[65];
    for (int i = 0; i < 8; ++i) std::snprintf(out + i * 8, 9, "%08x", h[i]);
    return std::string(out, 64);
}

inline std::string json_str(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out + "\"";
}

inline std::string json_num(double v) {
    if (!(v == v) || v > 1e300 || v < -1e300) return "0";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    return buf;
}

// ---- system description

inline std::string read_first_line(const char* path, const char* key) {
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind(key, 0) != 0) continue;
        std::string v = line.substr(std::string(key).size());
        while (!v.empty() && (v[0] == ' ' || v[0] == '\t' || v[0] == ':' || v[0] == '=')) v.erase(0, 1);
        if (!v.empty() && v.front() == '"') v.erase(0, 1);
        if (!v.empty() && v.back() == '"') v.pop_back();
        return v;
    }
    return "";
}

struct SystemDescription {
    std::string manufacturer, model, cpu, os;
    std::string id;  // anonymous device ID: hash of the OS machine ID, never the ID itself
    int cores = 0;
};

inline SystemDescription describe_system() {
    SystemDescription d;
    d.cores = static_cast<int>(Json(ins_get_cpu_info()).objects("id").size());
#if defined(_WIN32)
    char buf[256] = {};
    DWORD size = sizeof(buf);
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
        d.cpu = buf;
    auto reg = [](const char* key, const char* value) {
        char b[256] = {};
        DWORD s = sizeof(b);
        return RegGetValueA(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, b, &s) == ERROR_SUCCESS ? std::string(b)
                                                                                                         : std::string();
    };
    d.manufacturer = reg("HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemManufacturer");
    std::string machine;
    {
        char b[128] = {};
        DWORD s = sizeof(b);
        if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid",
                         RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, b, &s) == ERROR_SUCCESS)
            machine = b;
    }
    d.model = reg("HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemProductName");
    d.os = reg("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName");
    const std::string build = reg("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuild");
    if (!build.empty()) d.os += " (build " + build + ")";
#elif defined(__linux__)
    d.cpu = read_first_line("/proc/cpuinfo", "model name");
    if (d.cpu.empty()) d.cpu = read_first_line("/proc/cpuinfo", "Model");  // arm64 boards
    d.os = read_first_line("/etc/os-release", "PRETTY_NAME=");
    std::ifstream vendor("/sys/class/dmi/id/sys_vendor"), product("/sys/class/dmi/id/product_name");
    std::getline(vendor, d.manufacturer);
    std::getline(product, d.model);
    if (d.model.empty()) {  // ARM boards and phones: the device tree names the device
        std::ifstream dt("/sys/firmware/devicetree/base/model");
        std::getline(dt, d.model, '\0');
    }
    std::string machine;
    for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
        std::ifstream f(path);
        if (std::getline(f, machine) && !machine.empty()) break;
    }
#else
    std::string machine;
#endif
    // Lets the results site keep two people's identical PCs apart; stable until the OS is reinstalled.
    if (!machine.empty()) d.id = sha256_hex("insomniac-device/1|" + machine).substr(0, 16);
    for (char& c : d.cpu)
        if (c == '\t') c = ' ';
    while (!d.cpu.empty() && d.cpu.back() == ' ') d.cpu.pop_back();
    return d;
}

inline std::string random_uuid() {
    std::random_device rd;
    std::mt19937_64 gen((static_cast<uint64_t>(rd()) << 32) ^ rd() ^
                        static_cast<uint64_t>(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    const uint64_t a = gen(), b = gen();
    char out[40];
    std::snprintf(out, sizeof(out), "%08x-%04x-4%03x-%04x-%012llx", static_cast<unsigned>(a >> 32),
                  static_cast<unsigned>((a >> 16) & 0xffff), static_cast<unsigned>(a & 0x0fff),
                  static_cast<unsigned>(0x8000 | ((b >> 48) & 0x3fff)), static_cast<unsigned long long>(b & 0xffffffffffffULL));
    return out;
}

inline std::string utc_now_iso() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

// ---- the result

struct ResultTest {
    std::string phase;  // single, multi, gpu
    int id;
    std::string name, unit;
    double throughput, score;
    bool valid;
    std::string extra = "";  // memory: extra JSON members, starting with ", "
};

struct ResultFile {
    std::string kind;          // cpu, gpu, memory
    std::string mode = "standard";  // memory: multi / single
    std::string frontend;      // cli, gui
    std::string scoreVersion;
    std::string api;           // gpu only
    std::string gpuName;
    std::vector<std::pair<std::string, double>> scores;
    std::vector<ResultTest> tests;
    std::vector<std::pair<std::string, double>> settings;

    std::string payload_text() const {
        SystemDescription sys = describe_system();
        const SystemDetails details = collect_system_details();
        if (sys.cpu.empty()) sys.cpu = details.cpuName;  // ARM: no "model name" in /proc/cpuinfo
        std::ostringstream o;
        o << "{\n"
          << "    \"kind\": " << json_str(kind) << ",\n"
          << "    \"mode\": " << json_str(mode) << ",\n"
          << "    \"runId\": " << json_str(random_uuid()) << ",\n"
          << "    \"createdAt\": " << json_str(utc_now_iso()) << ",\n"
          << "    \"app\": {\n"
          << "      \"name\": \"Insomniac\",\n"
          << "      \"version\": " << json_str(ins_engine_version()) << ",\n"
          << "      \"engine\": " << json_str(ins_engine_version()) << ",\n"
          << "      \"platform\": " << json_str(ins_platform()) << ",\n"
          << "      \"frontend\": " << json_str(frontend) << "\n"
          << "    },\n"
          << "    \"device\": {\n"
          << "      \"id\": " << json_str(sys.id) << ",\n"
          << "      \"manufacturer\": " << json_str(sys.manufacturer) << ",\n"
          << "      \"model\": " << json_str(sys.model) << ",\n"
          << "      \"soc\": " << json_str(details.soc) << ",\n"
          << "      \"cpu\": " << json_str(sys.cpu) << ",\n"
          << "      \"cores\": " << sys.cores << ",\n"
          << "      \"os\": " << json_str(sys.os) << ",\n"
          << "      \"gpu\": " << json_str(gpuName) << "\n"
          << "    },\n"
          << "    \"system\": " << system_json(details, "    ") << ",\n"
          << "    \"scoreVersion\": " << json_str(scoreVersion) << ",\n";
        if (!api.empty()) o << "    \"api\": " << json_str(api) << ",\n";
        o << "    \"scores\": {";
        for (size_t i = 0; i < scores.size(); ++i)
            o << (i ? ", " : "") << json_str(scores[i].first) << ": " << json_num(scores[i].second);
        o << "},\n    \"tests\": [\n";
        for (size_t i = 0; i < tests.size(); ++i) {
            const ResultTest& t = tests[i];
            o << "      {\"phase\": " << json_str(t.phase) << ", \"id\": " << t.id << ", \"name\": " << json_str(t.name)
              << ", \"unit\": " << json_str(t.unit) << ", \"throughput\": " << json_num(t.throughput)
              << ", \"score\": " << json_num(t.score) << ", \"valid\": " << (t.valid ? "true" : "false") << t.extra << "}"
              << (i + 1 < tests.size() ? "," : "") << "\n";
        }
        o << "    ],\n    \"settings\": {";
        for (size_t i = 0; i < settings.size(); ++i)
            o << (i ? ", " : "") << json_str(settings[i].first) << ": " << json_num(settings[i].second);
        o << "}\n  }";
        return o.str();
    }

    // The complete file: payload text, then the engine proof for its hash.
    std::string file_text() const {
        const std::string payload = payload_text();
        const std::string seed = sha256_hex(payload);
        const Json proof(ins_result_proof(seed.c_str()));
        return "{\n  \"format\": \"insomniac-result/1\",\n  \"payload\": " + payload + ",\n  \"proof\": " + proof.text + "\n}\n";
    }

    // Feeding helpers for the CPU and GPU run sinks.
    void add_cpu_row(const char* phase, int workload, double throughput, double score, bool ok) {
        const bool single = std::string(phase).find("Single") != std::string::npos;
        tests.push_back({single ? "single" : "multi", workload, ins_workload_name(workload), ins_workload_unit(workload),
                         throughput, score, ok});
    }
    void set_cpu_scores(double single, double multi, int cooldownMs) {
        kind = "cpu";
        scoreVersion = INS_SCORE_VERSION;
        scores = {{"single", single}, {"multi", multi}};
        settings = {{"cooldownSeconds", cooldownMs / 1000.0}};
    }

    bool write(const std::string& path) const {
        std::ofstream out(path, std::ios::binary);
        if (!out) return false;
        out << file_text();
        return static_cast<bool>(out);
    }
};

// "2.74 G pixels/s", "59.8 MB/s": SI prefix for result lists and reports.
inline std::string format_throughput(double v, const std::string& unit) {
    static const char* prefixes[] = {"", "K", "M", "G", "T"};
    int p = 0;
    for (; v >= 1000.0 && p < 4; ++p) v /= 1000.0;
    const bool bytes = unit == "bytes/s";
    char buf[96];
    std::snprintf(buf, sizeof(buf), v >= 100 ? "%.0f %s%s%s" : v >= 10 ? "%.1f %s%s%s" : "%.2f %s%s%s", v, prefixes[p],
                  bytes || !p ? "" : " ", bytes ? "B/s" : unit.c_str());
    return buf;
}

// Memory result file of a full multi-core run (cache sweep, STREAM, latency):
// feed every plan's result, then take the file.
struct MemoryResultBuilder {
    ResultFile result;
    int threads;
    std::vector<std::pair<std::string, double>> stream;
    double cachePeak = 0.0;
    std::vector<std::pair<long long, double>> latency;

    MemoryResultBuilder(int threadCount, const char* frontendName) : threads(threadCount) {
        result.kind = "memory";
        result.frontend = frontendName;
        result.mode = "multi";
        result.scoreVersion = "MEM-TB-6.3";
    }
    void add(const MemoryPlan& plan, const Json& r) {
        const std::string category = plan.category;
        const bool isLatency = category == "LATENCY";
        const double value = isLatency ? r.num("latencyNs", 0.0) : r.num("throughputBytesPerSec", 0.0);
        if (!r.flag("ok") || value <= 0.0) return;
        result.tests.push_back({isLatency ? "single" : "multi", static_cast<int>(result.tests.size()),
                                category + " " + plan.kernelName, isLatency ? "ns" : "bytes/s", value, 0.0, true,
                                ", \"category\": " + json_str(plan.category) + ", \"kernel\": " + json_str(plan.kernelName) +
                                ", \"arrayBytes\": " + std::to_string(plan.arrayBytes) + ", \"workingSetBytes\": " +
                                std::to_string(static_cast<long long>(r.num("totalWorkingSetBytes", 0.0))) + ", \"threads\": " +
                                std::to_string(isLatency ? 1 : threads) + ", \"perThreadArrays\": " +
                                (plan.perThreadArrays ? "true" : "false")});
        if (category == "STREAM") {
            std::string k = plan.kernelName;
            for (size_t i = 1; i < k.size(); ++i) k[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(k[i])));
            stream.push_back({"stream" + k, value});
        } else if (category == "CACHE") {
            cachePeak = std::max(cachePeak, value);
        } else {
            latency.push_back({plan.arrayBytes, value});
        }
    }
    const ResultFile& finish() {
        result.scores = stream;
        if (cachePeak > 0.0) result.scores.push_back({"cachePeak", cachePeak});
        if (!latency.empty()) {
            std::sort(latency.begin(), latency.end());
            result.scores.push_back({"latencySmallestNs", latency.front().second});
            result.scores.push_back({"latencyLargestNs", latency.back().second});
        }
        result.settings = {{"threads", static_cast<double>(threads)}};
        return result;
    }
};

inline std::string result_file_name(const std::string& kind) {
    std::string t = utc_now_iso();
    for (char& c : t)
        if (c == ':') c = '-';
    return "insomniac-" + kind + "-" + t + ".insomniac.json";
}

} // namespace insfe
