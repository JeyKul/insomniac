// System details for result files (the "system" object, docs/RESULT_FORMAT.md):
// CPU name and identifier, topology by cluster, clocks, caches, RAM, board,
// firmware and instruction sets, read without root from /proc and /sys on
// Linux and from the registry and the Win32 API on Windows.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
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
#if defined(_M_X64) || defined(__x86_64__)
#include <intrin.h>
#endif
#else
#include <sys/utsname.h>
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#endif

namespace insfe {

struct CpuCluster {
    std::string name;            // "Cortex-X2", "P-core", or the CPU name
    std::vector<int> cpus;       // logical CPU ids
    int cores = 0;               // physical cores (threads / SMT)
    long long minKHz = 0, maxKHz = 0, baseKHz = 0;
    int capacity = 0;            // scheduler capacity (1024 = strongest), 0 when unknown
    std::string identifier;      // ARM: implementer/part/variant/revision
    std::vector<std::pair<std::string, long long>> caches;  // "L1d", bytes (per core or per cluster)
};

struct SystemDetails {
    std::string cpuName, architecture, vendor, identifier;
    std::string soc;             // "Samsung Exynos EXYNOS2200 rev 12" (Linux soc0), "" on PCs
    std::string board, firmware, kernel;
    int packages = 0, cores = 0, threads = 0;
    long long ramBytes = 0;
    std::vector<CpuCluster> clusters;
    std::vector<std::pair<std::string, long long>> sharedCaches;  // last-level caches shared by all
    std::string features;        // instruction set extensions, space separated
};

namespace sysinfo_detail {

inline std::string esc(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') o += '\\', o += static_cast<char>(c);
        else if (c == '\n') o += "\\n";
        else if (c >= 0x20) o += static_cast<char>(c);
    }
    return o + "\"";
}

inline std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n' || s.back() == '\t' || s.back() == '\0')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

// ARM core names by implementer and part number (MIDR_EL1).
inline std::string arm_core_name(int implementer, int part) {
    static const std::map<std::pair<int, int>, const char*> names = {
        {{0x41, 0xd03}, "Cortex-A53"}, {{0x41, 0xd04}, "Cortex-A35"}, {{0x41, 0xd05}, "Cortex-A55"},
        {{0x41, 0xd07}, "Cortex-A57"}, {{0x41, 0xd08}, "Cortex-A72"}, {{0x41, 0xd09}, "Cortex-A73"},
        {{0x41, 0xd0a}, "Cortex-A75"}, {{0x41, 0xd0b}, "Cortex-A76"}, {{0x41, 0xd0c}, "Neoverse-N1"},
        {{0x41, 0xd0d}, "Cortex-A77"}, {{0x41, 0xd0e}, "Cortex-A76AE"}, {{0x41, 0xd40}, "Neoverse-V1"},
        {{0x41, 0xd41}, "Cortex-A78"}, {{0x41, 0xd44}, "Cortex-X1"}, {{0x41, 0xd46}, "Cortex-A510"},
        {{0x41, 0xd47}, "Cortex-A710"}, {{0x41, 0xd48}, "Cortex-X2"}, {{0x41, 0xd49}, "Neoverse-N2"},
        {{0x41, 0xd4b}, "Cortex-A78C"}, {{0x41, 0xd4c}, "Cortex-X1C"}, {{0x41, 0xd4d}, "Cortex-A715"},
        {{0x41, 0xd4e}, "Cortex-X3"}, {{0x41, 0xd4f}, "Neoverse-V2"}, {{0x41, 0xd80}, "Cortex-A520"},
        {{0x41, 0xd81}, "Cortex-A720"}, {{0x41, 0xd82}, "Cortex-X4"}, {{0x41, 0xd85}, "Cortex-X925"},
        {{0x41, 0xd87}, "Cortex-A725"}, {{0x41, 0xd88}, "Cortex-A520AE"},
        {{0x51, 0x800}, "Kryo 2xx Gold"}, {{0x51, 0x801}, "Kryo 2xx Silver"}, {{0x51, 0x802}, "Kryo 3xx Gold"},
        {{0x51, 0x803}, "Kryo 3xx Silver"}, {{0x51, 0x804}, "Kryo 4xx Gold"}, {{0x51, 0x805}, "Kryo 4xx Silver"},
        {{0x51, 0x201}, "Kryo"}, {{0x51, 0x205}, "Kryo"}, {{0x51, 0x211}, "Kryo"}, {{0x51, 0x001}, "Oryon"},
        {{0x53, 0x001}, "Exynos M1"}, {{0x53, 0x002}, "Exynos M3"}, {{0x53, 0x003}, "Exynos M4"},
        {{0x53, 0x004}, "Exynos M5"},
        {{0x61, 0x022}, "Apple M1 Icestorm"}, {{0x61, 0x023}, "Apple M1 Firestorm"},
    };
    const auto it = names.find({implementer, part});
    if (it != names.end()) return it->second;
    char b[48];
    std::snprintf(b, sizeof(b), "ARM core 0x%02x:0x%03x", implementer, part);
    return b;
}

inline const char* arm_implementer_name(int implementer) {
    switch (implementer) {
    case 0x41: return "ARM";
    case 0x42: return "Broadcom";
    case 0x48: return "HiSilicon";
    case 0x4e: return "NVIDIA";
    case 0x51: return "Qualcomm";
    case 0x53: return "Samsung";
    case 0x61: return "Apple";
    case 0x6d: return "Microsoft";
    case 0xc0: return "Ampere";
    default: return "";
    }
}

// "3× Cortex-A510 + 3× Cortex-A710 + Cortex-X2": strongest last, like vendor sheets show it reversed.
inline std::string clusters_name(const std::vector<CpuCluster>& clusters) {
    std::vector<std::pair<std::string, size_t>> merged;  // two A720 clusters at different clocks: 5× A720
    for (auto it = clusters.rbegin(); it != clusters.rend(); ++it) {
        auto m = std::find_if(merged.begin(), merged.end(), [&](const auto& x) { return x.first == it->name; });
        if (m == merged.end()) merged.push_back({it->name, it->cpus.size()});
        else m->second += it->cpus.size();
    }
    std::string out;
    for (const auto& [name, count] : merged) {
        if (!out.empty()) out += " + ";
        if (count > 1) out += std::to_string(count) + "\xC3\x97 ";
        out += name;
    }
    return out;
}

#if !defined(_WIN32)
inline std::string read_file(const std::string& path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return trim(ss.str());
}

inline long long read_ll(const std::string& path) {
    const std::string s = read_file(path);
    return s.empty() ? 0 : std::atoll(s.c_str());
}

inline long long cache_bytes(const std::string& size) {  // "48K", "2048K", "30720K", "8M"
    if (size.empty()) return 0;
    long long v = std::atoll(size.c_str());
    if (size.back() == 'K') v *= 1024;
    else if (size.back() == 'M') v *= 1024 * 1024;
    return v;
}

// Caches of one CPU: L1d/L1i private, L2/L3 by level; shared_with tells who else uses them.
inline std::vector<std::pair<std::string, long long>> cpu_caches(int cpu, std::vector<std::pair<std::string, std::string>>* shared) {
    std::vector<std::pair<std::string, long long>> out;
    for (int i = 0; i < 8; ++i) {
        const std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cache/index" + std::to_string(i) + "/";
        const std::string level = read_file(base + "level");
        if (level.empty()) break;
        const std::string type = read_file(base + "type");
        const std::string name = "L" + level + (type == "Data" ? "d" : type == "Instruction" ? "i" : "");
        const long long bytes = cache_bytes(read_file(base + "size"));
        if (bytes <= 0) continue;  // many phones list the levels without sizes
        out.push_back({name, bytes});
        if (shared) shared->push_back({name, read_file(base + "shared_cpu_list")});
    }
    return out;
}
#endif

} // namespace sysinfo_detail

inline SystemDetails collect_system_details() {
    using namespace sysinfo_detail;
    SystemDetails s;
#if defined(_WIN32)
    auto reg = [](const char* key, const char* value) {
        char b[512] = {};
        DWORD size = sizeof(b);
        return RegGetValueA(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, b, &size) == ERROR_SUCCESS
                   ? trim(b) : std::string();
    };
    const char* cpuKey = "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    s.cpuName = reg(cpuKey, "ProcessorNameString");
    s.identifier = reg(cpuKey, "Identifier");
    s.vendor = reg(cpuKey, "VendorIdentifier");
    DWORD mhz = 0, size = sizeof(mhz);
    RegGetValueA(HKEY_LOCAL_MACHINE, cpuKey, "~MHz", RRF_RT_REG_DWORD, nullptr, &mhz, &size);
    const std::string boardMaker = reg("HARDWARE\\DESCRIPTION\\System\\BIOS", "BaseBoardManufacturer");
    const std::string boardName = reg("HARDWARE\\DESCRIPTION\\System\\BIOS", "BaseBoardProduct");
    s.board = trim(boardMaker + " " + boardName);
    s.firmware = trim(reg("HARDWARE\\DESCRIPTION\\System\\BIOS", "BIOSVendor") + " " +
                      reg("HARDWARE\\DESCRIPTION\\System\\BIOS", "BIOSVersion"));
    s.kernel = "Windows NT " + reg("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuild");
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    s.architecture = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x86_64"
                     : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "ARMv8"
                     : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? "x86" : "unknown";
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) s.ramBytes = static_cast<long long>(ms.ullTotalPhys);

    // Cores by efficiency class (hybrid CPUs: P/E cores), caches from the same call.
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    std::vector<char> buf(len);
    std::map<int, CpuCluster> byClass;
    std::set<int> packages;
    if (len && GetLogicalProcessorInformationEx(RelationAll, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len)) {
        for (DWORD off = 0; off < len;) {
            auto* info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
            if (info->Relationship == RelationProcessorCore) {
                CpuCluster& c = byClass[info->Processor.EfficiencyClass];
                c.cores++;
                for (WORD g = 0; g < info->Processor.GroupCount; ++g) {
                    const KAFFINITY mask = info->Processor.GroupMask[g].Mask;
                    for (int b = 0; b < static_cast<int>(sizeof(KAFFINITY) * 8); ++b)
                        if (mask & (static_cast<KAFFINITY>(1) << b)) c.cpus.push_back(info->Processor.GroupMask[g].Group * 64 + b);
                }
            } else if (info->Relationship == RelationProcessorPackage) {
                packages.insert(static_cast<int>(packages.size()));
            } else if (info->Relationship == RelationCache) {
                const CACHE_RELATIONSHIP& cr = info->Cache;
                const std::string name = "L" + std::to_string(cr.Level) +
                                         (cr.Type == CacheData ? "d" : cr.Type == CacheInstruction ? "i" : "");
                if (cr.Level >= 3) {
                    bool have = false;
                    for (const auto& c : s.sharedCaches) have |= c.first == name;
                    if (!have) s.sharedCaches.push_back({name, static_cast<long long>(cr.CacheSize)});
                }
            }
            off += info->Size;
        }
    }
    s.packages = static_cast<int>(packages.size());
    const bool hybrid = byClass.size() > 1;
    for (auto it = byClass.rbegin(); it != byClass.rend(); ++it) {
        CpuCluster c = it->second;
        c.name = hybrid ? (it == byClass.rbegin() ? "P-core" : "E-core") : (s.cpuName.empty() ? "core" : s.cpuName);
        c.baseKHz = it == byClass.rbegin() ? static_cast<long long>(mhz) * 1000 : 0;
        s.cores += c.cores;
        s.threads += static_cast<int>(c.cpus.size());
        s.clusters.insert(s.clusters.begin(), c);  // weakest first, like Linux
    }
#if defined(_M_X64) || defined(__x86_64__)
    int r[4];
    __cpuid(r, 1);
    const int ecx1 = r[2], edx1 = r[3];
    __cpuidex(r, 7, 0);
    const int ebx7 = r[1], ecx7 = r[2];
    std::vector<std::pair<bool, const char*>> f = {
        {(edx1 >> 26) & 1, "sse2"}, {(ecx1 >> 20) & 1, "sse4_2"}, {(ecx1 >> 28) & 1, "avx"}, {(ecx1 >> 12) & 1, "fma"},
        {(ebx7 >> 5) & 1, "avx2"}, {(ebx7 >> 8) & 1, "bmi2"}, {(ebx7 >> 16) & 1, "avx512f"}, {(ebx7 >> 30) & 1, "avx512bw"},
        {(ecx7 >> 11) & 1, "avx512_vnni"}, {(ecx1 >> 25) & 1, "aes"}, {(ecx7 >> 9) & 1, "vaes"}, {(ebx7 >> 29) & 1, "sha_ni"},
    };
    for (const auto& [on, name] : f)
        if (on) s.features += (s.features.empty() ? "" : " ") + std::string(name);
#elif defined(_M_ARM64) || defined(__aarch64__)
    std::vector<std::pair<DWORD, const char*>> f = {
        {PF_ARM_NEON_INSTRUCTIONS_AVAILABLE, "asimd"}, {PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE, "aes sha2"},
        {PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE, "crc32"}, {PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE, "atomics"},
    };
    for (const auto& [pf, name] : f)
        if (IsProcessorFeaturePresent(pf)) s.features += (s.features.empty() ? "" : " ") + std::string(name);
#endif
#else
    // ---- Linux: /proc/cpuinfo per processor, sysfs topology, clocks and caches.
    struct Proc { int id = -1, implementer = -1, part = -1, variant = -1, revision = -1, arch = -1; std::string model, features; };
    std::vector<Proc> procs;
    std::string family, modelNo, stepping, vendor, modelName, hardware;
    {
        std::ifstream f("/proc/cpuinfo");
        std::string line;
        while (std::getline(f, line)) {
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            const std::string key = trim(line.substr(0, colon)), value = trim(line.substr(colon + 1));
            if (key == "processor") { procs.push_back({}); procs.back().id = std::atoi(value.c_str()); continue; }
            if (key == "Hardware") hardware = value;  // older ARM kernels
            if (procs.empty()) continue;
            Proc& p = procs.back();
            if (key == "CPU implementer") p.implementer = static_cast<int>(std::strtol(value.c_str(), nullptr, 0));
            else if (key == "CPU part") p.part = static_cast<int>(std::strtol(value.c_str(), nullptr, 0));
            else if (key == "CPU variant") p.variant = static_cast<int>(std::strtol(value.c_str(), nullptr, 0));
            else if (key == "CPU revision") p.revision = std::atoi(value.c_str());
            else if (key == "CPU architecture") p.arch = std::atoi(value.c_str());
            else if (key == "model name") { p.model = value; modelName = value; }
            else if (key == "flags" || key == "Features") p.features = value;
            else if (key == "cpu family") family = value;
            else if (key == "model") modelNo = value;
            else if (key == "stepping") stepping = value;
            else if (key == "vendor_id") vendor = value;
        }
    }
    struct utsname u{};
    if (uname(&u) == 0) {
        s.kernel = std::string(u.sysname) + " " + u.release;
        s.architecture = u.machine;
    }
    const bool arm = !procs.empty() && procs[0].implementer >= 0;
    if (arm) s.architecture = "ARMv" + std::to_string(procs[0].arch > 0 ? procs[0].arch : 8);
    s.ramBytes = 0;
    {
        std::ifstream f("/proc/meminfo");
        std::string key;
        long long kb = 0;
        if (f >> key >> kb && key == "MemTotal:") s.ramBytes = kb * 1024;
    }
    // Board: DMI on PCs, the device tree model on ARM boards and phones.
    const std::string boardMaker = read_file("/sys/class/dmi/id/board_vendor"), boardName = read_file("/sys/class/dmi/id/board_name");
    s.board = trim(boardMaker + " " + boardName);
    if (s.board.empty()) s.board = read_file("/sys/firmware/devicetree/base/model");
    if (s.board.empty()) s.board = hardware;
    s.firmware = trim(read_file("/sys/class/dmi/id/bios_vendor") + " " + read_file("/sys/class/dmi/id/bios_version"));
    {
        // Exynos: soc_id "EXYNOS2200" (machine is the board name); Qualcomm: soc_id is a
        // number and machine the platform ("PINEAPPLE" = SM8650). Never the soc0 serial.
        const std::string family = read_file("/sys/devices/soc0/family"), id = read_file("/sys/devices/soc0/soc_id"),
                          machine = read_file("/sys/devices/soc0/machine"), rev = read_file("/sys/devices/soc0/revision");
        const bool numeric = !id.empty() && id.find_first_not_of("0123456789") == std::string::npos;
        std::string name = numeric ? machine + " (" + id + ")" : id;
        if (numeric && machine.empty()) name = id;
        for (const std::string& part : {family, name, rev.empty() ? std::string() : "rev " + rev})
            if (!part.empty()) s.soc += (s.soc.empty() ? "" : " ") + part;
        if (family.empty() && id.empty()) s.soc.clear();
    }

    // Topology: physical cores, packages.
    // A physical core = one SMT sibling list (core_id restarts per cluster on ARM).
    auto core_key = [](int cpu) {
        const std::string t = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/topology/";
        std::string k = read_file(t + "thread_siblings_list");
        return k.empty() ? std::to_string(cpu) : k;
    };
    std::set<std::string> coreKeys;
    std::set<long long> packageIds;
    for (const Proc& p : procs) {
        packageIds.insert(read_ll("/sys/devices/system/cpu/cpu" + std::to_string(p.id) + "/topology/physical_package_id"));
        coreKeys.insert(core_key(p.id));
    }
    s.threads = static_cast<int>(procs.size());
    s.cores = coreKeys.empty() ? s.threads : static_cast<int>(coreKeys.size());
    s.packages = packageIds.empty() ? 1 : static_cast<int>(packageIds.size());

    // Clusters: same core type and same top clock. Intel hybrid: P/E core lists.
    const std::string pcores = read_file("/sys/devices/cpu_core/cpus"), ecores = read_file("/sys/devices/cpu_atom/cpus");
    auto in_list = [](const std::string& list, int cpu) {  // "0-15,18"
        std::stringstream ss(list);
        std::string part;
        while (std::getline(ss, part, ',')) {
            const size_t dash = part.find('-');
            const int a = std::atoi(part.c_str()), b = dash == std::string::npos ? a : std::atoi(part.c_str() + dash + 1);
            if (cpu >= a && cpu <= b) return true;
        }
        return false;
    };
    std::map<std::pair<std::string, long long>, CpuCluster> groups;
    std::map<std::pair<std::string, long long>, std::set<std::string>> groupCores;
    for (const Proc& p : procs) {
        const std::string c = "/sys/devices/system/cpu/cpu" + std::to_string(p.id) + "/";
        const long long maxKHz = read_ll(c + "cpufreq/cpuinfo_max_freq");
        std::string type;
        if (arm) type = arm_core_name(p.implementer, p.part);
        else if (!pcores.empty() && in_list(pcores, p.id)) type = "P-core";
        else if (!ecores.empty() && in_list(ecores, p.id)) type = "E-core";
        else type = p.model.empty() ? "core" : p.model;
        // ARM: one cluster per core type and top clock; x86: per core type (favoured
        // cores boosting 100 MHz higher are not a cluster of their own).
        const auto key = std::make_pair(type, arm ? maxKHz : 0);
        CpuCluster& g = groups[key];
        if (g.cpus.empty()) {
            g.name = type;
            g.maxKHz = maxKHz;
            g.minKHz = read_ll(c + "cpufreq/cpuinfo_min_freq");
            g.baseKHz = read_ll(c + "cpufreq/base_frequency");
            g.capacity = static_cast<int>(read_ll(c + "cpu_capacity"));
            if (arm) {
                char b[96];
                std::snprintf(b, sizeof(b), "implementer 0x%02x architecture %d variant 0x%x part 0x%03x revision %d",
                              p.implementer, p.arch, p.variant, p.part, p.revision);
                g.identifier = b;
            }
            std::vector<std::pair<std::string, std::string>> shared;
            for (const auto& cache : cpu_caches(p.id, &shared)) {
                if (cache.first.rfind("L3", 0) == 0 || cache.first.rfind("L4", 0) == 0) {
                    bool have = false;
                    for (const auto& sc : s.sharedCaches) have |= sc.first == cache.first;
                    if (!have) s.sharedCaches.push_back(cache);
                } else {
                    g.caches.push_back(cache);
                }
            }
        }
        g.cpus.push_back(p.id);
        g.maxKHz = std::max(g.maxKHz, maxKHz);
        groupCores[key].insert(core_key(p.id));
    }
    for (auto& [key, g] : groups) {
        g.cores = static_cast<int>(groupCores[key].size());
        s.clusters.push_back(g);
    }
    // Weakest first, by capacity (ARM) or clock.
    std::sort(s.clusters.begin(), s.clusters.end(), [](const CpuCluster& a, const CpuCluster& b) {
        return a.capacity != b.capacity ? a.capacity < b.capacity : a.maxKHz < b.maxKHz;
    });

    if (arm) {
        const Proc& p = procs.back();
        s.vendor = arm_implementer_name(p.implementer);
        char b[96];
        std::snprintf(b, sizeof(b), "ARM implementer 0x%02x architecture %d variant 0x%x part 0x%03x revision %d",
                      p.implementer, p.arch, p.variant, p.part, p.revision);
        s.identifier = b;
        s.cpuName = !modelName.empty() ? modelName : clusters_name(s.clusters);
        s.features = procs[0].features;
    } else {
        s.vendor = vendor;
        s.cpuName = modelName;
        s.identifier = (vendor == "GenuineIntel" ? "Intel" : vendor == "AuthenticAMD" ? "AMD" : vendor) + " Family " +
                       family + " Model " + modelNo + " Stepping " + stepping;
        // The instruction set extensions that matter for benchmarks, not all 150 flags.
        static const char* wanted[] = {"sse4_2", "avx", "fma", "avx2", "bmi2", "avx512f", "avx512bw", "avx512_vnni",
                                       "avx_vnni", "avx512_bf16", "amx_tile", "aes", "vaes", "sha_ni", "gfni"};
        std::set<std::string> flags;
        std::stringstream ss(procs.empty() ? "" : procs[0].features);
        for (std::string w; ss >> w;) flags.insert(w);
        for (const char* w : wanted)
            if (flags.count(w)) s.features += (s.features.empty() ? "" : " ") + std::string(w);
    }
#endif
    return s;
}

// The "system" object of the payload, indented for the payload layout.
inline std::string system_json(const SystemDetails& s, const std::string& pad) {
    using sysinfo_detail::esc;
    auto caches = [](const std::vector<std::pair<std::string, long long>>& list) {
        std::string o = "{";
        for (size_t i = 0; i < list.size(); ++i) o += (i ? ", " : "") + esc(list[i].first) + ": " + std::to_string(list[i].second);
        return o + "}";
    };
    std::ostringstream o;
    o << "{\n"
      << pad << "  \"cpuName\": " << esc(s.cpuName) << ",\n"
      << pad << "  \"architecture\": " << esc(s.architecture) << ",\n"
      << pad << "  \"vendor\": " << esc(s.vendor) << ",\n"
      << pad << "  \"identifier\": " << esc(s.identifier) << ",\n"
      << pad << "  \"soc\": " << esc(s.soc) << ",\n"
      << pad << "  \"packages\": " << s.packages << ", \"cores\": " << s.cores << ", \"threads\": " << s.threads << ",\n"
      << pad << "  \"clusters\": [\n";
    for (size_t i = 0; i < s.clusters.size(); ++i) {
        const CpuCluster& c = s.clusters[i];
        o << pad << "    {\"name\": " << esc(c.name) << ", \"cpus\": [";
        for (size_t j = 0; j < c.cpus.size(); ++j) o << (j ? ", " : "") << c.cpus[j];
        o << "], \"cores\": " << c.cores << ", \"minKHz\": " << c.minKHz << ", \"maxKHz\": " << c.maxKHz
          << ", \"baseKHz\": " << c.baseKHz << ", \"capacity\": " << c.capacity << ", \"identifier\": " << esc(c.identifier)
          << ", \"caches\": " << caches(c.caches) << "}" << (i + 1 < s.clusters.size() ? "," : "") << "\n";
    }
    o << pad << "  ],\n"
      << pad << "  \"sharedCaches\": " << caches(s.sharedCaches) << ",\n"
      << pad << "  \"ramBytes\": " << s.ramBytes << ",\n"
      << pad << "  \"board\": " << esc(s.board) << ",\n"
      << pad << "  \"firmware\": " << esc(s.firmware) << ",\n"
      << pad << "  \"kernel\": " << esc(s.kernel) << ",\n"
      << pad << "  \"features\": " << esc(s.features) << "\n"
      << pad << "}";
    return o.str();
}

} // namespace insfe
