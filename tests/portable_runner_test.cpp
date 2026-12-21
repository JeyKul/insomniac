// Exercises runner_portable.inc (the Windows/macOS/iOS code path) on a Linux host.
#include "insomniac/insomniac.h"
#include <cstdio>
#include <cstring>
#include <string>

static std::string take(char* raw) {
    std::string s = raw ? raw : "";
    ins_free(raw);
    return s;
}

static int check(const char* name, const std::string& json, const char* needle) {
    const bool ok = json.find(needle) != std::string::npos;
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) std::printf("  %s\n", json.c_str());
    return ok ? 0 : 1;
}

int main() {
    int failures = 0;
    failures += check("cpu info", take(ins_get_cpu_info()), "\"cpus\":[{\"id\":0");
    failures += check("memory info", take(ins_get_memory_info()), "\"recommendedArrayBytes\":");
    failures += check("multi-core workload", take(ins_run_workload(2, 0, 100, 2000, -1)), "\"ok\":true");
    failures += check("single-core workload", take(ins_run_workload(9, 1, 100, 2000, 0)), "\"ok\":true");
    ins_begin_single_core_suite();
    const std::string suite = take(ins_run_single_core_suite(0, 20, 100, 0));
    failures += check("single-core suite", suite, "\"cancelled\":false,\"ok\":true");
    failures += check("suite progress complete", std::to_string(ins_get_single_core_suite_progress()), "10000");
    failures += check("memory workload", take(ins_run_memory_workload(3, 2, 250, -1, 65536, 0)), "\"ok\":true");
    failures += check("cache sweep (per-thread arrays)", take(ins_run_memory_workload(3, 2, 250, -1, 4096, 1)),
                      "\"perThreadArrays\":true");
    failures += check("latency point", take(ins_run_latency_point(0, 1 << 20)), "\"latencyNs\":");
    failures += check("AES implementation reported", take(ins_run_workload(2, 1, 0, 2000, 0)), "\"aesImplementation\":");
    failures += check("invalid workload", take(ins_run_workload(42, 1, 0, 2000, -1)), "invalid_workload_id");
    return failures ? 1 : 0;
}
