// Insomniac for Windows: a plain Win32 GUI (user32/gdi32/comctl32/comdlg32/
// shell32 only, Windows 7+). The benchmark itself runs in a child process
// (this exe started with --worker) so a crash in the engine can never take the
// window down: the GUI reports the crash and points at the run log, which the
// worker appends and flushes after every step.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "insomniac/insomniac.h"
#include "insomniac_frontend.hpp"
#include "insomniac_result.hpp"
#ifdef INS_HAVE_GPU
#include "insomniac_gpu_frontend.hpp"
#endif

namespace {

// ---------------------------------------------------------------- helpers

std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring app_data_dir() {
    wchar_t buf[MAX_PATH] = {};
    std::wstring dir;
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH)) dir = buf;
    else if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH)) dir = buf;
    else dir = L".";
    dir += L"\\Insomniac";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring logs_dir() {
    std::wstring dir = app_data_dir() + L"\\logs";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring settings_path() { return app_data_dir() + L"\\settings.ini"; }

int read_setting(const wchar_t* key, int fallback) {
    return static_cast<int>(GetPrivateProfileIntW(L"insomniac", key, fallback, settings_path().c_str()));
}

void write_setting(const wchar_t* key, int value) {
    WritePrivateProfileStringW(L"insomniac", key, std::to_wstring(value).c_str(), settings_path().c_str());
}

std::wstring exe_path() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return buf;
}

std::wstring timestamp_for_file() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t buf[64];
    swprintf(buf, 64, L"%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return buf;
}

std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), f, v);
    return buf;
}

// ---------------------------------------------------------------- worker process
//
// Protocol on stdout, one UTF-8 line per event, tab-separated:
//   STATUS <text> | PROGRESS <0..1000> | ROW <phase> <name> <throughput> <score> <note>
//   SCORE <phase> <value> | LOG <path> | DONE <valid 0/1> | CANCELLED
//   GPUDEV <api> <index> <label> <default 0/1>   (--worker gpu-info only)

HANDLE g_out = INVALID_HANDLE_VALUE;
HANDLE g_log = INVALID_HANDLE_VALUE;
std::mutex g_ioMutex;
std::string g_step = "starting";  // last step, reported if the worker crashes

void write_handle(HANDLE h, const std::string& s) {
    if (h == INVALID_HANDLE_VALUE || h == nullptr) return;
    DWORD written = 0;
    WriteFile(h, s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
}

void log_line(const std::string& text) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    write_handle(g_log, stamp + text + "\r\n");
    if (g_log != INVALID_HANDLE_VALUE) FlushFileBuffers(g_log);  // survive a crash
}

void emit(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_ioMutex);
    write_handle(g_out, line + "\n");
}

// Result file of the last complete run, written by the worker and saved next
// to the report by "Save results".
std::wstring pending_result_path() { return app_data_dir() + L"\\last-result.insomniac.json"; }

bool write_text_file(const std::wstring& path, const std::string& text) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    write_handle(f, text);
    CloseHandle(f);
    return true;
}

void write_result(const insfe::ResultFile& result) {
    if (write_text_file(pending_result_path(), result.file_text()))
        emit("RESULT\t" + result.kind + (result.mode == "standard" ? "" : "-" + result.mode));
}

LONG WINAPI worker_crash_filter(EXCEPTION_POINTERS* info) {
    char buf[256];
    const EXCEPTION_RECORD* rec = info ? info->ExceptionRecord : nullptr;
    std::snprintf(buf, sizeof(buf), "CRASH: exception 0x%08lX at %p during: ",
                  rec ? static_cast<unsigned long>(rec->ExceptionCode) : 0UL, rec ? rec->ExceptionAddress : nullptr);
    log_line(buf + g_step);
    emit(std::string("STATUS\tCrashed during: ") + g_step);
    return EXCEPTION_EXECUTE_HANDLER;  // exit; the GUI sees the non-zero exit code
}

std::wstring reg_string(HKEY root, const wchar_t* path, const wchar_t* name) {
    HKEY key;
    if (RegOpenKeyExW(root, path, 0, KEY_READ, &key) != ERROR_SUCCESS) return L"";
    wchar_t buf[256] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
    const bool ok = RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) == ERROR_SUCCESS &&
                    type == REG_SZ;
    RegCloseKey(key);
    std::wstring value = ok ? buf : L"";
    while (!value.empty() && value.back() == L' ') value.pop_back();
    while (!value.empty() && value.front() == L' ') value.erase(0, 1);
    return value;
}

// One-time system description at the top of every run log.
std::vector<std::string> system_info_lines() {
    std::vector<std::string> lines;
    // RtlGetVersion reports the real version (GetVersionEx lies without a manifest entry).
    struct OsVersion {
        ULONG size, major, minor, build, platform;
        WCHAR csd[128];
    } ver{sizeof(OsVersion), 0, 0, 0, 0, {}};
    using RtlGetVersionFn = LONG(WINAPI*)(OsVersion*);
    if (auto fn = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))))
        fn(&ver);
    const wchar_t* cv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::wstring product = reg_string(HKEY_LOCAL_MACHINE, cv, L"ProductName");
    const std::wstring display = reg_string(HKEY_LOCAL_MACHINE, cv, L"DisplayVersion");
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%lu.%lu build %lu", ver.major, ver.minor, ver.build);
    lines.push_back("os: " + narrow(product) + (display.empty() ? "" : " " + narrow(display)) + " (" + buf + ")" +
                    (ver.csd[0] ? " " + narrow(ver.csd) : ""));

    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    const char* arch = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x64"
                     : si.wProcessorArchitecture == 12 /* ARM64 */ ? "ARM64"
                     : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? "x86" : "other";
    BOOL wow = FALSE;
    using IsWow64Fn = BOOL(WINAPI*)(HANDLE, BOOL*);
    if (auto fn = reinterpret_cast<IsWow64Fn>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process"))))
        fn(GetCurrentProcess(), &wow);
    lines.push_back(std::string("os architecture: ") + arch + (wow ? " (running emulated/WOW64)" : ""));

    const wchar_t* cpuKey = L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    lines.push_back("cpu: " + narrow(reg_string(HKEY_LOCAL_MACHINE, cpuKey, L"ProcessorNameString")) + " | " +
                    narrow(reg_string(HKEY_LOCAL_MACHINE, cpuKey, L"Identifier")) + " | " +
                    narrow(reg_string(HKEY_LOCAL_MACHINE, cpuKey, L"VendorIdentifier")));
    lines.push_back("logical processors: " + std::to_string(insfe::cpu_count()));

    const wchar_t* bios = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
    lines.push_back("machine: " + narrow(reg_string(HKEY_LOCAL_MACHINE, bios, L"SystemManufacturer")) + " " +
                    narrow(reg_string(HKEY_LOCAL_MACHINE, bios, L"SystemProductName")) + " | board " +
                    narrow(reg_string(HKEY_LOCAL_MACHINE, bios, L"BaseBoardProduct")) + " | BIOS " +
                    narrow(reg_string(HKEY_LOCAL_MACHINE, bios, L"BIOSVersion")));

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        std::snprintf(buf, sizeof(buf), "ram: %.1f GiB total, %.1f GiB free (%lu%% load)",
                      mem.ullTotalPhys / 1073741824.0, mem.ullAvailPhys / 1073741824.0,
                      static_cast<unsigned long>(mem.dwMemoryLoad));
        lines.push_back(buf);
    }

    SYSTEM_POWER_STATUS power{};
    if (GetSystemPowerStatus(&power)) {
        const char* ac = power.ACLineStatus == 1 ? "AC power" : power.ACLineStatus == 0 ? "on battery" : "power unknown";
        std::string battery = power.BatteryFlag == 128 ? "no battery"
                            : power.BatteryLifePercent <= 100 ? "battery " + std::to_string(power.BatteryLifePercent) + "%"
                            : "battery unknown";
        lines.push_back(std::string("power: ") + ac + ", " + battery);
    }
    lines.push_back(std::string("engine: ") + ins_engine_version() + ", score generation " + INS_SCORE_NAME +
                    ", placement " + (ins_affinity_supported() ? "hard affinity" : "scheduler QoS"));
    return lines;
}

struct WorkerSink : insfe::CpuRunSink {
    insfe::ResultFile result;
    void status(const std::string& text) override {
        g_step = text;
        log_line("step: " + text);
        emit("STATUS\t" + text);
    }
    void progress(double f) override { emit("PROGRESS\t" + std::to_string(static_cast<int>(f * 1000.0))); }
    void row(const char* phase, int w, double t, double s, bool ok, const std::string& note) override {
        const std::string name = ins_workload_name(w);
        log_line(std::string("result: ") + phase + " | " + name + " | " + fmt("%.6g", t) + " " +
                 ins_workload_unit(w) + " | score " + fmt("%.1f", s) + (ok ? "" : " | " + note));
        result.add_cpu_row(phase, w, t, s, ok);
        emit(std::string("ROW\t") + phase + "\t" + name + "\t" + insfe::format_throughput(t, ins_workload_unit(w)) + "\t" +
             (ok ? fmt("%.0f", s) : "-") + "\t" + note);
    }
    void score(const char* phase, double value) override {
        log_line(std::string("score: ") + phase + " " + fmt("%.1f", value));
        emit(std::string("SCORE\t") + phase + "\t" + fmt("%.0f", value));
    }
    void raw(const char* what, const std::string& json) override { log_line(std::string("raw ") + what + ": " + json); }
    bool cancelled() override { return false; }  // the GUI cancels by ending this process
};

int run_worker(int argc, wchar_t** argv) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    SetUnhandledExceptionFilter(worker_crash_filter);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);  // no WER dialog; the GUI reports it
#ifdef INS_HAVE_GPU
    if (argc > 2 && std::wcscmp(argv[2], L"gpu-info") == 0) {
        // Startup probe for the device list: no run log. Loading the Vulkan
        // and OpenGL drivers happens here so a broken driver cannot take the GUI down.
        const auto choices = insfe::gpu_choices();
        for (const auto& c : choices)
            emit("GPUDEV\t" + std::to_string(c.api) + "\t" + std::to_string(c.device) + "\t" + c.label + "\t" +
                 (c.isDefault ? "1" : "0"));
        emit(std::string("DONE\t") + (choices.empty() ? "0" : "1"));
        return 0;
    }
#endif

    const std::wstring logPath = logs_dir() + L"\\run-" + timestamp_for_file() + L".log";
    g_log = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    emit("LOG\t" + narrow(logPath));

    auto arg = [&](int i) { return i < argc ? _wtoi(argv[i]) : 0; };
    const std::wstring kind = argc > 2 ? argv[2] : L"";
    log_line(std::string("Insomniac ") + ins_engine_version() + " (" + ins_platform() + "), score " + INS_SCORE_NAME);
    for (const std::string& line : system_info_lines()) log_line(line);
    log_line("cpu: " + insfe::Json(ins_get_cpu_info()).text);
    log_line("memory: " + insfe::Json(ins_get_memory_info()).text);

    if (kind == L"cpu") {
        // --worker cpu <mode 0=single+multi 1=multi only> <cpu -2=auto> <cooldown s>
        insfe::CpuRunOptions o;
        o.single = arg(3) == 0;
        o.multi = true;
        o.cpu = arg(4);
        o.cooldownMs = std::max(0, std::min(10, arg(5))) * 1000;
        log_line("run: cpu benchmark, mode " + std::to_string(arg(3)) + ", cpu " + std::to_string(o.cpu) +
                 ", cooldown " + std::to_string(o.cooldownMs) + " ms");
        WorkerSink sink;
        const insfe::CpuRunResult r = insfe::run_cpu_benchmark(o, sink);
        log_line(std::string("done: valid=") + (r.valid ? "yes" : "no"));
        if (r.valid && o.single && o.multi) {  // result files need the complete run
            sink.result.frontend = "gui";
            sink.result.set_cpu_scores(r.singleScore, r.multiScore, o.cooldownMs);
            write_result(sink.result);
        }
        emit(std::string("DONE\t") + (r.valid ? "1" : "0"));
        return 0;
    }
    if (kind == L"memory") {
        // --worker memory <0 full,1 cache,2 stream> <scope 0 all,1 one CPU> <cpu>
        const int run = arg(3);
        const bool oneCpu = arg(4) == 1;
        const int cpu = oneCpu ? arg(5) : -1;
        const auto plans = insfe::memory_plans(run != 2, run != 1, run == 0);
        const int threads = oneCpu ? 1 : insfe::cpu_count();
        const int latencyCpu = run != 0 ? -1 : (oneCpu ? cpu : insfe::pick_single_core_cpu());
        log_line("run: memory benchmark, plans " + std::to_string(plans.size()) + ", cpu " + std::to_string(cpu));
        bool valid = true;
        insfe::MemoryResultBuilder result(threads, "gui");
        for (size_t i = 0; i < plans.size(); ++i) {
            const auto& p = plans[i];
            if (i && insfe::memory_rest_between(plans[i - 1], p)) insfe::sleep_ms(insfe::kMemoryRestMs);
            const bool latency = std::string(p.category) == "LATENCY";
            const std::string label = std::string(p.category) + " " + p.kernelName + " · " +
                                      fmt("%.0f KiB", static_cast<double>(p.arrayBytes) / 1024.0) +
                                      (latency ? "" : " per array");
            g_step = "memory " + label;
            emit("STATUS\tMemory · " + label);
            emit("PROGRESS\t" + std::to_string(static_cast<int>(1000 * i / plans.size())));
            insfe::Json r = insfe::run_memory_plan(p, threads, cpu, latencyCpu);
            log_line("raw memory: " + r.text);
            result.add(p, r);
            const bool ok = r.flag("ok");
            if (!ok) valid = false;
            const std::string value = latency ? fmt("%.2f ns", r.num("latencyNs", 0.0))
                                              : fmt("%.2f GB/s", r.num("throughputBytesPerSec", 0.0) / 1e9);
            emit(std::string("ROW\tMemory\t") + label + "\t" + value + "\t-\t" +
                 (ok ? "" : "invalid: " + r.str("error")));
        }
        if (valid && run == 0 && !oneCpu) write_result(result.finish());  // full multi-core run only
        emit(std::string("DONE\t") + (valid ? "1" : "0"));
        return 0;
    }
#ifdef INS_HAVE_GPU
    if (kind == L"gpu") {
        // --worker gpu <api 0 Vulkan, 1 OpenGL, 2 OpenGL 3.3> <device -1=default> <onscreen 0/1>:
        // 0 runs the scored suite, 1 one flight through the Sakura scene in a window.
        ins_gpu_set_api(arg(3) == 2 ? INS_GPU_API_GL3 : arg(3) == 1 ? INS_GPU_API_OPENGL : INS_GPU_API_VULKAN);
        const int device = argc > 4 ? arg(4) : -1;
        const bool onscreen = arg(5) == 1;
        log_line("gpu: " + insfe::Json(ins_gpu_get_info()).text);
        log_line(std::string("run: gpu, ") + ins_gpu_api_name(ins_gpu_get_api()) + ", device " + std::to_string(device) +
                 (onscreen ? ", watch" : ", suite"));
        if (onscreen) {
            g_step = "GPU watch";
            emit("STATUS\tWatching the Sakura scene");
            const insfe::Json r = insfe::run_gpu_scene(device, true, [](double f) {
                emit("PROGRESS\t" + std::to_string(static_cast<int>(f * 1000.0)));
            });
            log_line("raw gpu: " + r.text);
            const bool ok = r.flag("ok") || (r.str("error") == "window_closed" && r.num("frames", 0) > 0);
            emit(std::string("ROW\tGPU\tSakura · window\t") + (ok ? fmt("%.1f fps", r.num("fps", 0.0)) : "-") +
                 "\t-\t" + (ok ? "not comparable" : "failed: " + r.str("error")));
            emit(std::string("DONE\t") + (ok ? "1" : "0"));
            return 0;
        }
        struct GpuSink : insfe::GpuSuiteSink {
            insfe::ResultFile result;
            void status(const std::string& text) override {
                g_step = text;
                log_line("step: " + text);
                emit("STATUS\t" + text);
            }
            void progress(double f) override { emit("PROGRESS\t" + std::to_string(static_cast<int>(f * 1000.0))); }
            void row(int t, double tp, double s, bool ok, const std::string& note) override {
                const std::string value = insfe::format_gpu_throughput(tp, ins_gpu_test_unit(t));
                if (note.compare(0, 13, "not supported") != 0)
                    result.tests.push_back({"gpu", t, ins_gpu_test_name(t), ins_gpu_test_unit(t), tp, s, ok});
                log_line(std::string("result: GPU | ") + ins_gpu_test_name(t) + " | " + fmt("%.6g ", tp) +
                         ins_gpu_test_unit(t) + " | score " + fmt("%.1f", s) + (ok ? "" : " | " + note));
                emit(std::string("ROW\tGPU\t") + ins_gpu_test_name(t) + "\t" + (ok ? value : "-") + "\t" +
                     (ok && s > 0 ? fmt("%.0f", s) : "-") + "\t" + note);
            }
            void score(double value) override {
                log_line("score: GPU " + fmt("%.1f", value));
                emit("SCORE\tGPU\t" + (value > 0 ? fmt("%.0f", value) : std::string("uncalibrated")));
            }
            void raw(const std::string& json) override { log_line("raw gpu: " + json); }
            bool cancelled() override { return false; }  // the GUI cancels by ending this process
        } sink;
        const insfe::GpuSuiteResult r = insfe::run_gpu_suite(device, sink);
        log_line(std::string("done: valid=") + (r.valid ? "yes" : "no") + ", device " + r.device);
        if (r.valid && r.score > 0) {
            sink.result.kind = "gpu";
            sink.result.frontend = "gui";
            sink.result.scoreVersion = ins_gpu_score_version();
            sink.result.api = ins_gpu_get_api() == INS_GPU_API_OPENGL ? "opengl" : ins_gpu_get_api() == INS_GPU_API_GL3 ? "opengl3" : "vulkan";
            sink.result.gpuName = r.device;
            sink.result.scores = {{"gpu", r.score}};
            write_result(sink.result);
        }
        emit(std::string("DONE\t") + (r.valid ? "1" : "0"));
        return 0;
    }
#endif
    if (kind == L"crashtest") {
        // Verifies crash logging end to end; never offered in the UI.
        g_step = "crash test";
        log_line("step: crash test");
        RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    }
    return 2;
}

// ---------------------------------------------------------------- GUI

enum : int {
    IDC_CPU_MODE = 100, IDC_CPU_PICK, IDC_COOLDOWN, IDC_COOLDOWN_LABEL,
    IDC_MEM_RUN, IDC_MEM_SCOPE, IDC_MEM_CPU,
    IDC_RUN_CPU, IDC_RUN_MEM, IDC_CANCEL, IDC_SAVE, IDC_LOGS, IDC_TELEGRAM,
    IDC_PROGRESS, IDC_STATUS, IDC_SCORE_SINGLE, IDC_SCORE_MULTI, IDC_LIST,
    IDC_GPU_DEVICE, IDC_RUN_GPU, IDC_WATCH_GPU, IDC_SCORE_GPU,
};

constexpr UINT WM_WORKER_LINE = WM_APP + 1;   // lParam: std::string* (owned by receiver)
constexpr UINT WM_WORKER_EXIT = WM_APP + 2;   // wParam: exit code

HINSTANCE g_inst;
HWND g_wnd, g_list, g_progress, g_status, g_scoreSingle, g_scoreMulti, g_scoreGpu, g_cooldownLabel;
HFONT g_font, g_bigFont;
int g_dpi = 96;
HANDLE g_child = nullptr;
std::string g_resultKind;     // set when the worker wrote a result file for the bot
std::wstring g_savedResult;   // its copy from "Save results"
std::atomic<bool> g_running{false};
std::atomic<bool> g_cancelRequested{false};
std::string g_logPath;
bool g_gotDone = false;
std::vector<int> g_cpuIds;
std::vector<std::pair<int, int>> g_gpuIds;  // combo row -> (API, device index)
bool g_gpuProbe = false;      // the running worker is the startup device probe

int px(int v) { return MulDiv(v, g_dpi, 96); }

HWND control(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
    HWND h_ = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), g_wnd,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
    SendMessageW(h_, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    return h_;
}

void combo_add(int id, const std::wstring& text) {
    SendDlgItemMessageW(g_wnd, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
}
int combo_get(int id) { return static_cast<int>(SendDlgItemMessageW(g_wnd, id, CB_GETCURSEL, 0, 0)); }
void combo_set(int id, int index) { SendDlgItemMessageW(g_wnd, id, CB_SETCURSEL, index, 0); }

void set_running(bool running) {
    g_running = running;
    for (int id : {IDC_RUN_CPU, IDC_RUN_MEM, IDC_CPU_MODE, IDC_CPU_PICK, IDC_COOLDOWN, IDC_MEM_RUN, IDC_MEM_SCOPE, IDC_MEM_CPU})
        EnableWindow(GetDlgItem(g_wnd, id), !running);
    for (int id : {IDC_GPU_DEVICE, IDC_RUN_GPU, IDC_WATCH_GPU})
        EnableWindow(GetDlgItem(g_wnd, id), !running && !g_gpuIds.empty());
    EnableWindow(GetDlgItem(g_wnd, IDC_CANCEL), running);
    EnableWindow(GetDlgItem(g_wnd, IDC_TELEGRAM), !running && !g_resultKind.empty());
}

void list_add(const std::wstring& a, const std::wstring& b, const std::wstring& c, const std::wstring& d,
              const std::wstring& e) {
    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iItem = ListView_GetItemCount(g_list);
    item.pszText = const_cast<wchar_t*>(a.c_str());
    const int row = ListView_InsertItem(g_list, &item);
    const std::wstring* cols[] = {&b, &c, &d, &e};
    for (int i = 0; i < 4; ++i) ListView_SetItemText(g_list, row, i + 1, const_cast<wchar_t*>(cols[i]->c_str()));
    ListView_EnsureVisible(g_list, row, FALSE);
}

std::vector<std::wstring> split_tabs(const std::wstring& s) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (;;) {
        const size_t tab = s.find(L'\t', start);
        parts.push_back(s.substr(start, tab == std::wstring::npos ? std::wstring::npos : tab - start));
        if (tab == std::wstring::npos) break;
        start = tab + 1;
    }
    return parts;
}

// Reads worker stdout and forwards complete lines to the window.
void reader_thread(HANDLE pipe, HANDLE process) {
    std::string pending;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(pipe, buf, sizeof(buf), &got, nullptr) && got > 0) {
        pending.append(buf, got);
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            PostMessageW(g_wnd, WM_WORKER_LINE, 0, reinterpret_cast<LPARAM>(new std::string(pending.substr(0, nl))));
            pending.erase(0, nl + 1);
        }
    }
    CloseHandle(pipe);
    WaitForSingleObject(process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process, &code);
    PostMessageW(g_wnd, WM_WORKER_EXIT, code, 0);
}

void start_worker(const std::wstring& args) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 0)) return;
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writeEnd;
    si.hStdError = writeEnd;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe_path() + L"\" --worker " + args;
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(readEnd);
        CloseHandle(writeEnd);
        MessageBoxW(g_wnd, L"Could not start the benchmark worker process.", L"Insomniac", MB_ICONERROR);
        return;
    }
    CloseHandle(writeEnd);
    CloseHandle(pi.hThread);
    g_child = pi.hProcess;
    g_gotDone = false;
    g_cancelRequested = false;
    g_logPath.clear();
    set_running(true);
    SendMessageW(g_progress, PBM_SETPOS, 0, 0);
    std::thread(reader_thread, readEnd, pi.hProcess).detach();
}

void on_worker_line(const std::string& line) {
    const auto p = split_tabs(widen(line));
    if (p.empty()) return;
    if (g_gpuProbe) {
        if (p[0] == L"GPUDEV" && p.size() > 4) {
            g_gpuIds.push_back({_wtoi(p[1].c_str()), _wtoi(p[2].c_str())});
            combo_add(IDC_GPU_DEVICE, p[3]);
            if (p[4] == L"1") combo_set(IDC_GPU_DEVICE, static_cast<int>(g_gpuIds.size()) - 1);
        }
        return;
    }
    if (p[0] == L"STATUS" && p.size() > 1) SetWindowTextW(g_status, p[1].c_str());
    else if (p[0] == L"PROGRESS" && p.size() > 1) SendMessageW(g_progress, PBM_SETPOS, _wtoi(p[1].c_str()), 0);
    else if (p[0] == L"ROW" && p.size() > 5) list_add(p[1], p[2], p[3], p[4], p[5]);
    else if (p[0] == L"SCORE" && p.size() > 2) {
        const std::wstring text = p[1] + L": " + p[2];
        SetWindowTextW(p[1] == L"Single-core" ? g_scoreSingle : p[1] == L"GPU" ? g_scoreGpu : g_scoreMulti, text.c_str());
    } else if (p[0] == L"LOG" && p.size() > 1) g_logPath = narrow(p[1]);
    else if (p[0] == L"RESULT" && p.size() > 1) g_resultKind = narrow(p[1]);
    else if (p[0] == L"DONE" && p.size() > 1) {
        g_gotDone = true;
        SetWindowTextW(g_status, p[1] == L"1" ? L"Done" : L"Done · some results were invalid (see list)");
        SendMessageW(g_progress, PBM_SETPOS, 1000, 0);
    }
}

void on_worker_exit(DWORD code) {
    if (g_child) {
        CloseHandle(g_child);
        g_child = nullptr;
    }
    if (g_gpuProbe) {
        g_gpuProbe = false;
        if (g_gpuIds.empty()) combo_add(IDC_GPU_DEVICE, L"No Vulkan or OpenGL GPU found");
        if (combo_get(IDC_GPU_DEVICE) < 0) combo_set(IDC_GPU_DEVICE, 0);
        set_running(false);
        SetWindowTextW(g_status, L"Ready");
        return;
    }
    set_running(false);
    if (g_cancelRequested) {
        SetWindowTextW(g_status, L"Cancelled");
        return;
    }
    if (!g_gotDone) {
        wchar_t msg[1024];
        swprintf(msg, 1024,
                 L"The benchmark stopped unexpectedly (exit code 0x%08lX).\n\nThe run log was saved to:\n%ls\n\n"
                 L"Please send that file along with a bug report.",
                 static_cast<unsigned long>(code), widen(g_logPath).c_str());
        SetWindowTextW(g_status, L"Benchmark crashed · log saved");
        MessageBoxW(g_wnd, msg, L"Insomniac", MB_ICONERROR);
    }
}

void fill_cpu_combos() {
    insfe::Json info(ins_get_cpu_info());
    const auto cpus = info.objects("id");
    int maxClass = 0, minClass = 1 << 30;
    for (const auto& c : cpus) {
        const int ec = static_cast<int>(c.num("efficiencyClass", 0));
        maxClass = std::max(maxClass, ec);
        minClass = std::min(minClass, ec);
    }
    combo_add(IDC_CPU_PICK, L"Auto · strongest core");
    for (const auto& c : cpus) {
        const int id = static_cast<int>(c.num("id"));
        const int ec = static_cast<int>(c.num("efficiencyClass", 0));
        std::wstring label = L"CPU " + std::to_wstring(id);
        if (maxClass != minClass) label += ec == maxClass ? L" · performance core" : L" · efficiency core";
        combo_add(IDC_CPU_PICK, label);
        combo_add(IDC_MEM_CPU, label);
        g_cpuIds.push_back(id);
    }
    combo_set(IDC_CPU_PICK, 0);
    combo_set(IDC_MEM_CPU, 0);
}

void update_cooldown_label() {
    const int s = static_cast<int>(SendDlgItemMessageW(g_wnd, IDC_COOLDOWN, TBM_GETPOS, 0, 0));
    const std::wstring text = L"Cooldown between CPU subtests: " + std::to_wstring(s) + L" s";
    SetWindowTextW(g_cooldownLabel, text.c_str());
}

std::wstring pad(std::wstring text, size_t width) {
    if (text.size() < width) text.append(width - text.size(), L' ');
    return text;
}

// A readable report; after a complete run also the result file for
// @ins0_mniacbot next to it (same name, .insomniac.json). Returns true when saved.
bool save_results() {
    std::wstring text = L"Insomniac " + widen(ins_engine_version()) + L" · Windows · score generation " +
                        widen(INS_SCORE_NAME) + L"\r\n\r\n";
    wchar_t buf[256];
    for (HWND h : {g_scoreSingle, g_scoreMulti, g_scoreGpu}) {
        GetWindowTextW(h, buf, 256);
        if (!std::wcsstr(buf, L"–")) text += std::wstring(buf) + L"\r\n";
    }
    std::wstring phase;
    const int rows = ListView_GetItemCount(g_list);
    for (int r = 0; r < rows; ++r) {
        wchar_t cell[5][512] = {};
        for (int c = 0; c < 5; ++c) ListView_GetItemText(g_list, r, c, cell[c], 512);
        if (phase != cell[0]) text += L"\r\n" + (phase = cell[0]) + L"\r\n";
        text += L"  " + pad(cell[1], 58) + pad(cell[2], 22) + pad(cell[3], 7) + cell[4] + L"\r\n";
    }
    wchar_t file[MAX_PATH] = L"insomniac-results.txt";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_wnd;
    ofn.lpstrFilter = L"Text files (*.txt)\0*.txt\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"txt";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return false;
    if (!write_text_file(file, "\xEF\xBB\xBF" + narrow(text))) {
        MessageBoxW(g_wnd, L"Could not write the file.", L"Insomniac", MB_ICONERROR);
        return false;
    }
    if (!g_resultKind.empty()) {
        std::wstring result = file;
        const size_t dot = result.find_last_of(L'.');
        if (dot != std::wstring::npos && result.find_last_of(L"\\/") < dot) result.resize(dot);
        result += L".insomniac.json";
        if (CopyFileW(pending_result_path().c_str(), result.c_str(), FALSE)) g_savedResult = result;
    }
    return true;
}

// Telegram cannot take a file from a link: save it, open the bot chat and
// show the file in Explorer, and it goes in by drag and drop.
void send_to_telegram() {
    if (g_savedResult.empty() && !save_results()) return;
    if (g_savedResult.empty()) return;
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g_wnd, L"open", L"tg://resolve?domain=ins0_mniacbot", nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ShellExecuteW(g_wnd, L"open", L"https://t.me/ins0_mniacbot", nullptr, nullptr, SW_SHOWNORMAL);
    const std::wstring args = L"/select,\"" + g_savedResult + L"\"";
    ShellExecuteW(g_wnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    SetWindowTextW(g_status, L"Drop the .insomniac.json file into the @ins0_mniacbot chat");
}

void create_controls() {
    int y = 10;
    control(L"BUTTON", L"CPU benchmark", BS_GROUPBOX, 10, y, 560, 112, 0);
    control(L"STATIC", L"Run", 0, 22, y + 24, 90, 20, 0);
    control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 120, y + 20, 220, 200, IDC_CPU_MODE);
    combo_add(IDC_CPU_MODE, L"Single Core + Multi Core");
    combo_add(IDC_CPU_MODE, L"Multi Core only");
    combo_set(IDC_CPU_MODE, std::max(0, std::min(1, read_setting(L"cpu_mode", 0))));
    control(L"STATIC", L"Single-core CPU", 0, 22, y + 54, 95, 20, 0);
    control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 120, y + 50, 220, 300, IDC_CPU_PICK);
    g_cooldownLabel = control(L"STATIC", L"", 0, 22, y + 84, 230, 20, IDC_COOLDOWN_LABEL);
    control(TRACKBAR_CLASSW, L"", TBS_AUTOTICKS | WS_TABSTOP, 250, y + 80, 160, 28, IDC_COOLDOWN);
    SendDlgItemMessageW(g_wnd, IDC_COOLDOWN, TBM_SETRANGE, TRUE, MAKELPARAM(0, 10));
    SendDlgItemMessageW(g_wnd, IDC_COOLDOWN, TBM_SETPOS, TRUE, std::max(0, std::min(10, read_setting(L"cpu_cooldown_seconds", 4))));
    control(L"BUTTON", L"Run CPU benchmark", BS_DEFPUSHBUTTON | WS_TABSTOP, 420, y + 20, 140, 30, IDC_RUN_CPU);

    y += 122;
    control(L"BUTTON", L"Memory benchmark", BS_GROUPBOX, 10, y, 560, 82, 0);
    control(L"STATIC", L"Run", 0, 22, y + 24, 90, 20, 0);
    control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 120, y + 20, 220, 200, IDC_MEM_RUN);
    combo_add(IDC_MEM_RUN, L"Full (cache sweep + streaming)");
    combo_add(IDC_MEM_RUN, L"Cache sweep only");
    combo_add(IDC_MEM_RUN, L"Large-array streaming only");
    combo_set(IDC_MEM_RUN, 0);
    control(L"STATIC", L"Execution", 0, 22, y + 54, 90, 20, 0);
    control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 120, y + 50, 220, 200, IDC_MEM_SCOPE);
    combo_add(IDC_MEM_SCOPE, L"All accessible CPUs · multi-core");
    combo_add(IDC_MEM_SCOPE, L"One selected CPU · single-core");
    combo_set(IDC_MEM_SCOPE, 0);
    control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 350, y + 50, 210, 300, IDC_MEM_CPU);
    control(L"BUTTON", L"Run memory benchmark", WS_TABSTOP, 420, y + 14, 140, 30, IDC_RUN_MEM);

    y += 92;
    control(L"BUTTON", L"GPU benchmark (Vulkan or OpenGL · Sakura scene)", BS_GROUPBOX, 10, y, 560, 82, 0);
    control(L"STATIC", L"GPU", 0, 22, y + 24, 90, 20, 0);
    control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 120, y + 20, 290, 200, IDC_GPU_DEVICE);
    control(L"STATIC", L"Scored: six subtests, about a minute. Watch: the scene in a window.", 0, 22, y + 54, 390, 20, 0);
    control(L"BUTTON", L"Run GPU benchmark", WS_TABSTOP, 420, y + 14, 140, 30, IDC_RUN_GPU);
    control(L"BUTTON", L"Watch", WS_TABSTOP, 420, y + 46, 140, 28, IDC_WATCH_GPU);

    y += 92;
    control(L"BUTTON", L"Cancel", WS_TABSTOP, 10, y, 90, 28, IDC_CANCEL);
    control(L"BUTTON", L"Save results…", WS_TABSTOP, 106, y, 110, 28, IDC_SAVE);
    control(L"BUTTON", L"Open log folder", WS_TABSTOP, 222, y, 120, 28, IDC_LOGS);
    control(L"BUTTON", L"Send to Telegram", WS_TABSTOP | WS_DISABLED, 348, y, 120, 28, IDC_TELEGRAM);
    g_progress = control(PROGRESS_CLASSW, L"", 0, 474, y + 4, 96, 20, IDC_PROGRESS);
    SendMessageW(g_progress, PBM_SETRANGE32, 0, 1000);

    y += 36;
    g_status = control(L"STATIC", L"Ready", SS_LEFTNOWORDWRAP, 10, y, 560, 20, IDC_STATUS);
    y += 24;
    g_scoreSingle = control(L"STATIC", L"Single-core: –", 0, 10, y, 180, 30, IDC_SCORE_SINGLE);
    g_scoreMulti = control(L"STATIC", L"Multi-core: –", 0, 196, y, 180, 30, IDC_SCORE_MULTI);
    g_scoreGpu = control(L"STATIC", L"GPU: –", 0, 382, y, 188, 30, IDC_SCORE_GPU);
    for (HWND h : {g_scoreSingle, g_scoreMulti, g_scoreGpu})
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_bigFont), TRUE);

    y += 36;
    g_list = control(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, 10, y, 560, 260, IDC_LIST);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    const wchar_t* headers[] = {L"Phase", L"Test", L"Throughput", L"Score", L"Note"};
    const int widths[] = {80, 230, 170, 55, 160};
    for (int i = 0; i < 5; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = const_cast<wchar_t*>(headers[i]);
        col.cx = px(widths[i]);
        ListView_InsertColumn(g_list, i, &col);
    }

    fill_cpu_combos();
    update_cooldown_label();
    set_running(false);
#ifdef INS_HAVE_GPU
    g_gpuProbe = true;
    start_worker(L"gpu-info");
    SetWindowTextW(g_status, L"Looking for GPUs (Vulkan, OpenGL)…");
#else
    combo_add(IDC_GPU_DEVICE, L"Not included in this build");
    combo_set(IDC_GPU_DEVICE, 0);
#endif
}

void layout(int width, int height) {
    if (!g_list) return;
    RECT r;
    GetWindowRect(g_list, &r);
    POINT tl{r.left, r.top};
    ScreenToClient(g_wnd, &tl);
    MoveWindow(g_list, px(10), tl.y, std::max(px(200), width - px(20)), std::max(px(80), height - static_cast<int>(tl.y) - px(10)), TRUE);
}

void clear_results() {
    ListView_DeleteAllItems(g_list);
    g_resultKind.clear();
    g_savedResult.clear();
    DeleteFileW(pending_result_path().c_str());
    SetWindowTextW(g_scoreSingle, L"Single-core: –");
    SetWindowTextW(g_scoreMulti, L"Multi-core: –");
    SetWindowTextW(g_scoreGpu, L"GPU: –");
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_wnd = hwnd;
        create_controls();
        return 0;
    case WM_SIZE:
        layout(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
        mm->ptMinTrackSize.x = px(600);
        mm->ptMinTrackSize.y = px(610);
        return 0;
    }
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lp) == GetDlgItem(hwnd, IDC_COOLDOWN)) update_cooldown_label();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_RUN_CPU: {
            const int mode = combo_get(IDC_CPU_MODE);
            const int pick = combo_get(IDC_CPU_PICK);
            const int cpu = pick <= 0 ? -2 : g_cpuIds[static_cast<size_t>(pick - 1)];
            const int cooldown = static_cast<int>(SendDlgItemMessageW(hwnd, IDC_COOLDOWN, TBM_GETPOS, 0, 0));
            write_setting(L"cpu_mode", mode);
            write_setting(L"cpu_cooldown_seconds", cooldown);
            clear_results();
            start_worker(L"cpu " + std::to_wstring(mode) + L" " + std::to_wstring(cpu) + L" " + std::to_wstring(cooldown));
            return 0;
        }
        case IDC_RUN_MEM: {
            const int run = combo_get(IDC_MEM_RUN);
            const int scope = combo_get(IDC_MEM_SCOPE);
            const int pick = std::max(0, combo_get(IDC_MEM_CPU));
            const int cpu = g_cpuIds.empty() ? 0 : g_cpuIds[static_cast<size_t>(pick)];
            clear_results();
            start_worker(L"memory " + std::to_wstring(run) + L" " + std::to_wstring(scope) + L" " + std::to_wstring(cpu));
            return 0;
        }
        case IDC_RUN_GPU:
        case IDC_WATCH_GPU: {
            const int pick = combo_get(IDC_GPU_DEVICE);
            if (pick < 0 || pick >= static_cast<int>(g_gpuIds.size())) return 0;
            clear_results();
            const auto& choice = g_gpuIds[static_cast<size_t>(pick)];
            start_worker(L"gpu " + std::to_wstring(choice.first) + L" " + std::to_wstring(choice.second) +
                         (LOWORD(wp) == IDC_WATCH_GPU ? L" 1" : L" 0"));
            return 0;
        }
        case IDC_CANCEL:
            if (g_child) {
                g_cancelRequested = true;
                TerminateProcess(g_child, 1);
            }
            return 0;
        case IDC_SAVE:
            save_results();
            return 0;
        case IDC_TELEGRAM:
            send_to_telegram();
            return 0;
        case IDC_LOGS:
            ShellExecuteW(hwnd, L"open", logs_dir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        break;
    case WM_WORKER_LINE: {
        std::unique_ptr<std::string> line(reinterpret_cast<std::string*>(lp));
        on_worker_line(*line);
        return 0;
    }
    case WM_WORKER_EXIT:
        on_worker_exit(static_cast<DWORD>(wp));
        return 0;
    case WM_CLOSE:
        if (g_child) {
            if (MessageBoxW(hwnd, L"A benchmark is running. Stop it and quit?", L"Insomniac", MB_YESNO | MB_ICONQUESTION) != IDYES)
                return 0;
            g_cancelRequested = true;
            TerminateProcess(g_child, 1);
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Last line of defense for the GUI process itself: log and tell the user.
LONG WINAPI gui_crash_filter(EXCEPTION_POINTERS* info) {
    const std::wstring path = logs_dir() + L"\\gui-crash-" + timestamp_for_file() + L".log";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    char buf[256];
    const EXCEPTION_RECORD* rec = info ? info->ExceptionRecord : nullptr;
    std::snprintf(buf, sizeof(buf), "Insomniac GUI crash: exception 0x%08lX at %p\r\n",
                  rec ? static_cast<unsigned long>(rec->ExceptionCode) : 0UL, rec ? rec->ExceptionAddress : nullptr);
    write_handle(f, buf);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    const std::wstring msg = L"Insomniac hit an internal error and has to close.\n\nDetails were saved to:\n" + path;
    MessageBoxW(nullptr, msg.c_str(), L"Insomniac", MB_ICONERROR);
    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1 && std::wcscmp(argv[1], L"--worker") == 0) return run_worker(argc, argv);

    SetUnhandledExceptionFilter(gui_crash_filter);
    g_inst = inst;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES | ICC_PROGRESS_CLASS | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);

    HDC screen = GetDC(nullptr);
    g_dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(nullptr, screen);

    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW big = ncm.lfMessageFont;
    big.lfHeight = -MulDiv(16, g_dpi, 72);
    big.lfWeight = FW_BOLD;
    g_bigFont = CreateFontIndirectW(&big);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = L"InsomniacMain";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    const std::wstring title = L"Insomniac " + widen(ins_engine_version());
    RECT r{0, 0, px(580), px(730)};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return static_cast<int>(msg.wParam);
}
