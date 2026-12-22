// Insomniac for Linux: one small window drawn with Dear ImGui on GLFW +
// OpenGL 3. Both are compiled in; X11 and libGL are loaded at runtime, so the
// binary links only glibc. The benchmark runs in a child process (this binary
// started with --worker, same line protocol as the Windows GUI) so a crash in
// the engine or a GPU driver can never take the window down: the GUI reports
// the crash and points at the run log, which the worker flushes every step.
#include <GLFW/glfw3.h>

#include "imgui.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_opengl3.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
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

std::string home_dir() {
    const char* h = std::getenv("HOME");
    return h && *h ? h : "/tmp";
}

void make_dirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); ++i)
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
}

std::string logs_dir() {
    const char* state = std::getenv("XDG_STATE_HOME");
    const std::string dir = (state && *state ? std::string(state) : home_dir() + "/.local/state") + "/insomniac/logs";
    make_dirs(dir);
    return dir;
}

// Result file of the last complete run, written by the worker and copied
// next to the report by "Save results".
std::string pending_result_path() { return logs_dir() + "/last-result.insomniac.json"; }

std::string timestamp_for_file() {
    const std::time_t now = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", std::localtime(&now));
    return buf;
}

std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), f, v);
    return buf;
}

std::vector<std::string> split_tabs(const std::string& s) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (;;) {
        const size_t tab = s.find('\t', start);
        parts.push_back(s.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
        if (tab == std::string::npos) break;
        start = tab + 1;
    }
    return parts;
}

// ---------------------------------------------------------------- worker process
//
// Protocol on stdout, one UTF-8 line per event, tab-separated:
//   STATUS <text> | PROGRESS <0..1000> | ROW <phase> <name> <throughput> <score> <note>
//   SCORE <phase> <value> | LOG <path> | DONE <valid 0/1>
//   GPUDEV <api> <index> <label> <default 0/1>   (--worker gpu-info only)

int g_logFd = -1;
std::mutex g_ioMutex;
std::string g_step = "starting";  // last step, reported if the worker crashes
char g_crashStep[256] = "starting";

void write_all(int fd, const std::string& s) {
    size_t off = 0;
    while (fd >= 0 && off < s.size()) {
        const ssize_t n = write(fd, s.data() + off, s.size() - off);
        if (n <= 0 && errno != EINTR) return;
        if (n > 0) off += static_cast<size_t>(n);
    }
}

void log_line(const std::string& text) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm t;
    localtime_r(&ts.tv_sec, &t);
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d.%03ld ", t.tm_hour, t.tm_min, t.tm_sec, ts.tv_nsec / 1000000);
    write_all(g_logFd, stamp + text + "\n");
    if (g_logFd >= 0) fdatasync(g_logFd);  // survive a crash
}

void emit(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_ioMutex);
    write_all(STDOUT_FILENO, line + "\n");
}

void write_result(const insfe::ResultFile& result) {
    if (result.write(pending_result_path())) emit("RESULT\t" + result.kind + (result.mode == "standard" ? "" : "-" + result.mode));
}

void set_step(const std::string& step) {
    g_step = step;
    std::snprintf(g_crashStep, sizeof(g_crashStep), "%s", step.c_str());
}

void worker_crash_handler(int sig) {
    // Only async-signal-safe calls: format by hand, write, exit.
    char buf[384];
    const int n = std::snprintf(buf, sizeof(buf), "CRASH: signal %d during: %s\n", sig, g_crashStep);
    if (g_logFd >= 0 && n > 0) {
        (void)!write(g_logFd, buf, static_cast<size_t>(n));
        fdatasync(g_logFd);
    }
    const int m = std::snprintf(buf, sizeof(buf), "STATUS\tCrashed during: %s\n", g_crashStep);
    if (m > 0) (void)!write(STDOUT_FILENO, buf, static_cast<size_t>(m));
    _exit(128 + sig);
}

std::string first_line_with(const char* path, const char* prefix) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
        if (line.compare(0, std::strlen(prefix), prefix) == 0) return line;
    return "";
}

std::vector<std::string> system_info_lines() {
    std::vector<std::string> lines;
    struct utsname u;
    if (uname(&u) == 0) lines.push_back(std::string("os: ") + u.sysname + " " + u.release + " " + u.machine);
    std::ifstream osr("/etc/os-release");
    for (std::string l; std::getline(osr, l);)
        if (l.compare(0, 12, "PRETTY_NAME=") == 0) lines.push_back("distro: " + l.substr(12));
    const std::string model = first_line_with("/proc/cpuinfo", "model name");
    if (!model.empty()) lines.push_back("cpu " + model);
    const std::string mem = first_line_with("/proc/meminfo", "MemTotal");
    if (!mem.empty()) lines.push_back("ram " + mem);
    lines.push_back(std::string("engine: ") + ins_engine_version() + ", score generation " + INS_SCORE_NAME +
                    ", placement " + (ins_affinity_supported() ? "hard affinity" : "scheduler QoS"));
    return lines;
}

struct WorkerSink : insfe::CpuRunSink {
    insfe::ResultFile result;
    void status(const std::string& text) override {
        set_step(text);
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
    bool cancelled() override { return false; }  // the GUI cancels by killing this process
};

int run_worker(int argc, char** argv) {
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) signal(sig, worker_crash_handler);
    const std::string kind = argc > 2 ? argv[2] : "";
    auto arg = [&](int i) { return i < argc ? std::atoi(argv[i]) : 0; };

#ifdef INS_HAVE_GPU
    if (kind == "gpu-info") {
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

    const std::string logPath = logs_dir() + "/run-" + timestamp_for_file() + ".log";
    g_logFd = open(logPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    emit("LOG\t" + logPath);
    log_line(std::string("Insomniac ") + ins_engine_version() + " (" + ins_platform() + "), score " + INS_SCORE_NAME);
    for (const std::string& line : system_info_lines()) log_line(line);
    log_line("cpu: " + insfe::Json(ins_get_cpu_info()).text);
    log_line("memory: " + insfe::Json(ins_get_memory_info()).text);

    if (kind == "cpu") {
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
    if (kind == "memory") {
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
            set_step("memory " + label);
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
    if (kind == "gpu") {
        // --worker gpu <api 0 Vulkan, 1 OpenGL, 2 OpenGL 3.3> <device -1=default> <onscreen 0/1>:
        // 0 runs the scored suite, 1 one flight through the Sakura scene in a window.
        ins_gpu_set_api(arg(3) == 2 ? INS_GPU_API_GL3 : arg(3) == 1 ? INS_GPU_API_OPENGL : INS_GPU_API_VULKAN);
        const int device = argc > 4 ? arg(4) : -1;
        const bool onscreen = arg(5) == 1;
        log_line("gpu: " + insfe::Json(ins_gpu_get_info()).text);
        log_line(std::string("run: gpu, ") + ins_gpu_api_name(ins_gpu_get_api()) + ", device " + std::to_string(device) +
                 (onscreen ? ", watch" : ", suite"));
        if (onscreen) {
            set_step("GPU watch");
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
                set_step(text);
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
    if (kind == "crashtest") {
        // Verifies crash logging end to end; never offered in the UI.
        set_step("crash test");
        log_line("step: crash test");
        raise(SIGSEGV);
    }
    return 2;
}

// ---------------------------------------------------------------- GUI

struct Row {
    std::string phase, test, throughput, score, note;
};

struct Event {
    bool exited;
    std::string line;  // worker stdout line
    int status;        // waitpid status when exited
};

struct Gui {
    GLFWwindow* window = nullptr;
    std::vector<Row> rows;
    std::string status = "Ready";
    int progress = 0;
    std::string scoreSingle = "-", scoreMulti = "-", scoreGpu = "-";
    std::string logPath, crashMessage, notice;
    std::string resultKind;  // set when the worker wrote a result file for the bot
    std::string savedResult;  // its copy from "Save results"

    pid_t child = -1;
    bool gotDone = false;
    bool cancelRequested = false;
    bool gpuProbe = false;

    std::mutex eventMutex;
    std::deque<Event> events;

    std::vector<int> cpuIds;
    std::vector<std::string> cpuLabels;
    struct GpuEntry { int api; int index; std::string label; };
    std::vector<GpuEntry> gpus;

    int cpuMode = 0, cpuPick = 0, cooldown = 4;
    int memRun = 0, memScope = 0, memCpu = 0;
    int gpuPick = 0;
} g;

void push_event(Event e) {
    {
        std::lock_guard<std::mutex> lock(g.eventMutex);
        g.events.push_back(std::move(e));
    }
    glfwPostEmptyEvent();
}

void reader_thread(int fd, pid_t pid) {
    std::string pending;
    char buf[4096];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        pending.append(buf, static_cast<size_t>(n));
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            push_event({false, pending.substr(0, nl), 0});
            pending.erase(0, nl + 1);
        }
    }
    close(fd);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    push_event({true, "", status});
}

void start_worker(const std::vector<std::string>& args) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return;
    std::vector<std::string> all = {"insomniac-gui", "--worker"};
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(&a[0]);
    argv.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        g.status = "Could not start the benchmark worker process";
        return;
    }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        execv("/proc/self/exe", argv.data());
        _exit(127);
    }
    close(fds[1]);
    g.child = pid;
    g.gotDone = false;
    g.cancelRequested = false;
    g.logPath.clear();
    g.progress = 0;
    std::thread(reader_thread, fds[0], pid).detach();
}

void clear_results() {
    g.rows.clear();
    g.resultKind.clear();
    g.savedResult.clear();
    unlink(pending_result_path().c_str());
    g.scoreSingle = g.scoreMulti = g.scoreGpu = "-";
    g.notice.clear();
}

void on_worker_line(const std::string& line) {
    const auto p = split_tabs(line);
    if (p.empty()) return;
    if (g.gpuProbe) {
        if (p[0] == "GPUDEV" && p.size() > 4) {
            g.gpus.push_back({std::atoi(p[1].c_str()), std::atoi(p[2].c_str()), p[3]});
            if (p[4] == "1") g.gpuPick = static_cast<int>(g.gpus.size()) - 1;
        }
        return;
    }
    if (p[0] == "STATUS" && p.size() > 1) g.status = p[1];
    else if (p[0] == "PROGRESS" && p.size() > 1) g.progress = std::atoi(p[1].c_str());
    else if (p[0] == "ROW" && p.size() > 5) g.rows.push_back({p[1], p[2], p[3], p[4], p[5]});
    else if (p[0] == "SCORE" && p.size() > 2) {
        (p[1] == "Single-core" ? g.scoreSingle : p[1] == "GPU" ? g.scoreGpu : g.scoreMulti) = p[2];
    } else if (p[0] == "LOG" && p.size() > 1) g.logPath = p[1];
    else if (p[0] == "RESULT" && p.size() > 1) g.resultKind = p[1];
    else if (p[0] == "DONE" && p.size() > 1) {
        g.gotDone = true;
        g.status = p[1] == "1" ? "Done" : "Done · some results were invalid (see list)";
        g.progress = 1000;
    }
}

void on_worker_exit(int status) {
    g.child = -1;
    if (g.gpuProbe) {
        g.gpuProbe = false;
        g.status = "Ready";
        return;
    }
    if (g.cancelRequested) {
        g.status = "Cancelled";
        return;
    }
    if (!g.gotDone) {
        char what[64];
        if (WIFSIGNALED(status)) std::snprintf(what, sizeof(what), "signal %d", WTERMSIG(status));
        else std::snprintf(what, sizeof(what), "exit code %d", WEXITSTATUS(status));
        g.status = "Benchmark crashed · log saved";
        g.crashMessage = std::string("The benchmark stopped unexpectedly (") + what + ").\n\nThe run log was saved to:\n" +
                         g.logPath + "\n\nPlease send that file along with a bug report.";
    }
}

void drain_events() {
    std::deque<Event> batch;
    {
        std::lock_guard<std::mutex> lock(g.eventMutex);
        batch.swap(g.events);
    }
    for (const Event& e : batch) {
        if (e.exited) on_worker_exit(e.status);
        else on_worker_line(e.line);
    }
}

void cancel_worker() {
    if (g.child > 0) {
        g.cancelRequested = true;
        kill(g.child, SIGKILL);
    }
}

void fill_cpu_lists() {
    insfe::Json info(ins_get_cpu_info());
    const auto cpus = info.objects("id");
    int maxClass = 0, minClass = 1 << 30;
    for (const auto& c : cpus) {
        const int ec = static_cast<int>(c.num("efficiencyClass", 0));
        maxClass = std::max(maxClass, ec);
        minClass = std::min(minClass, ec);
    }
    for (const auto& c : cpus) {
        const int id = static_cast<int>(c.num("id"));
        const int ec = static_cast<int>(c.num("efficiencyClass", 0));
        std::string label = "CPU " + std::to_string(id);
        if (maxClass != minClass) label += ec == maxClass ? " · performance core" : " · efficiency core";
        g.cpuIds.push_back(id);
        g.cpuLabels.push_back(label);
    }
}

std::string pad(std::string text, size_t width) {
    size_t chars = 0;  // UTF-8 aware: "·" is one column
    for (unsigned char c : text) chars += (c & 0xC0) != 0x80;
    if (chars < width) text.append(width - chars, ' ');
    return text;
}

// A readable report, plus the result file for @ins0_mniacbot after a complete run.
void save_results() {
    const std::string stamp = timestamp_for_file();
    const std::string path = home_dir() + "/insomniac-results-" + stamp + ".txt";
    std::ofstream f(path);
    f << "Insomniac " << ins_engine_version() << " · Linux · score generation " << INS_SCORE_NAME << "\n\n";
    if (g.scoreSingle != "-") f << "Single-core  " << g.scoreSingle << "\n";
    if (g.scoreMulti != "-") f << "Multi-core   " << g.scoreMulti << "\n";
    if (g.scoreGpu != "-") f << "GPU          " << g.scoreGpu << "\n";
    std::string phase;
    for (const Row& r : g.rows) {
        if (r.phase != phase) f << "\n" << (phase = r.phase) << "\n";
        f << "  " << pad(r.test, 58) << pad(r.throughput, 22) << pad(r.score, 7) << r.note << "\n";
    }
    if (!f) {
        g.notice = "Could not write " + path;
        return;
    }
    g.notice = "Saved " + path;
    if (!g.resultKind.empty()) {
        const std::string result = home_dir() + "/insomniac-" + g.resultKind + "-" + stamp + ".insomniac.json";
        std::ifstream in(pending_result_path(), std::ios::binary);
        std::ofstream out(result, std::ios::binary);
        if (in && (out << in.rdbuf())) {
            g.savedResult = result;
            g.notice += "\nResult file for @ins0_mniacbot: " + result;
        }
    }
}

void xdg_open(const std::string& what) {
    if (fork() == 0) {
        setsid();
        execlp("xdg-open", "xdg-open", what.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
}

// Telegram cannot take a file from a link: save it, open the bot chat and
// the folder, and the file goes in by drag and drop.
void send_to_telegram() {
    if (g.savedResult.empty()) save_results();
    if (g.savedResult.empty()) return;
    xdg_open("tg://resolve?domain=ins0_mniacbot");
    xdg_open(home_dir());
    g.notice = "Drop " + g.savedResult + " into the @ins0_mniacbot chat.";
}

void open_logs() { xdg_open(logs_dir()); }

bool combo(const char* id, int* current, const std::vector<std::string>& items, float width) {
    ImGui::SetNextItemWidth(width);
    bool changed = false;
    const char* preview = *current >= 0 && *current < static_cast<int>(items.size()) ? items[*current].c_str() : "";
    if (ImGui::BeginCombo(id, preview)) {
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            const bool selected = i == *current;
            if (ImGui::Selectable(items[i].c_str(), selected)) {
                *current = i;
                changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

void label(const char* text, float column) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(column);
}

void draw_ui(float scale) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("Insomniac", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    const bool busy = g.child > 0;
    const float col = 130 * scale, wide = 260 * scale, button = 190 * scale;
    const float right = ImGui::GetContentRegionAvail().x - button;

    ImGui::BeginDisabled(busy);
    ImGui::SeparatorText("CPU benchmark");
    label("Run", col);
    combo("##cpumode", &g.cpuMode, {"Single Core + Multi Core", "Multi Core only"}, wide);
    ImGui::SameLine(right);
    if (ImGui::Button("Run CPU benchmark", ImVec2(button, 0))) {
        clear_results();
        const int cpu = g.cpuPick <= 0 ? -2 : g.cpuIds[static_cast<size_t>(g.cpuPick - 1)];
        start_worker({"cpu", std::to_string(g.cpuMode), std::to_string(cpu), std::to_string(g.cooldown)});
    }
    label("Single-core CPU", col);
    std::vector<std::string> picks = {"Auto · strongest core"};
    picks.insert(picks.end(), g.cpuLabels.begin(), g.cpuLabels.end());
    combo("##cpupick", &g.cpuPick, picks, wide);
    label("Cooldown", col);
    ImGui::SetNextItemWidth(wide);
    ImGui::SliderInt("##cooldown", &g.cooldown, 0, 10, "%d s between subtests");

    ImGui::SeparatorText("Memory benchmark");
    label("Run", col);
    combo("##memrun", &g.memRun, {"Full (cache sweep + streaming)", "Cache sweep only", "Large-array streaming only"}, wide);
    ImGui::SameLine(right);
    if (ImGui::Button("Run memory benchmark", ImVec2(button, 0))) {
        clear_results();
        const int cpu = g.cpuIds.empty() ? 0 : g.cpuIds[static_cast<size_t>(std::max(0, g.memCpu))];
        start_worker({"memory", std::to_string(g.memRun), std::to_string(g.memScope), std::to_string(cpu)});
    }
    label("Execution", col);
    combo("##memscope", &g.memScope, {"All accessible CPUs · multi-core", "One selected CPU · single-core"}, wide);
    if (g.memScope == 1) {
        ImGui::SameLine();
        combo("##memcpu", &g.memCpu, g.cpuLabels, 200 * scale);
    }

    ImGui::SeparatorText("GPU benchmark (Vulkan or OpenGL · Sakura scene)");
#ifdef INS_HAVE_GPU
    std::vector<std::string> gpuLabels;
    for (const auto& d : g.gpus) gpuLabels.push_back(d.label);
    if (gpuLabels.empty()) gpuLabels.push_back(g.gpuProbe ? "Looking for GPUs..." : "No Vulkan or OpenGL GPU found");
    label("GPU", col);
    combo("##gpu", &g.gpuPick, gpuLabels, wide + 80 * scale);
    ImGui::SameLine(right);
    ImGui::BeginDisabled(g.gpus.empty());
    const bool runGpu = ImGui::Button("Run GPU benchmark", ImVec2(button, 0));
    ImGui::TextDisabled("Scored: six subtests, about a minute. Watch: the scene in a window.");
    ImGui::SameLine(right);
    const bool watchGpu = ImGui::Button("Watch", ImVec2(button, 0));
    ImGui::EndDisabled();
    if ((runGpu || watchGpu) && g.gpuPick >= 0 && g.gpuPick < static_cast<int>(g.gpus.size())) {
        clear_results();
        const auto& choice = g.gpus[static_cast<size_t>(g.gpuPick)];
        start_worker({"gpu", std::to_string(choice.api), std::to_string(choice.index), watchGpu ? "1" : "0"});
    }
#else
    ImGui::TextDisabled("Not included in this build.");
#endif
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::BeginDisabled(!busy);
    if (ImGui::Button("Cancel", ImVec2(100 * scale, 0))) cancel_worker();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || g.rows.empty());
    if (ImGui::Button("Save results")) save_results();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || g.resultKind.empty());
    if (ImGui::Button("Send to Telegram")) send_to_telegram();
    if (g.resultKind.empty() && !busy && !g.rows.empty())
        ImGui::SetItemTooltip("Only complete runs: Single + Multi Core, the full memory run on all CPUs, or the GPU suite.");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Open log folder")) open_logs();
    ImGui::SameLine();
    ImGui::ProgressBar(g.progress / 1000.0f, ImVec2(-1, 0), "");

    ImGui::TextUnformatted(g.status.c_str());
    if (!g.notice.empty()) ImGui::TextDisabled("%s", g.notice.c_str());

    ImGui::Spacing();
    ImGui::SetWindowFontScale(1.5f);
    const float third = ImGui::GetContentRegionAvail().x / 3;
    ImGui::Text("Single-core: %s", g.scoreSingle.c_str());
    ImGui::SameLine(third);
    ImGui::Text("Multi-core: %s", g.scoreMulti.c_str());
    ImGui::SameLine(2 * third);
    ImGui::Text("GPU: %s", g.scoreGpu.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Spacing();

    if (ImGui::BeginTable("results", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                            ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Phase", ImGuiTableColumnFlags_WidthFixed, 95 * scale);
        ImGui::TableSetupColumn("Test", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Throughput", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Score", ImGuiTableColumnFlags_WidthFixed, 60 * scale);
        ImGui::TableSetupColumn("Note", ImGuiTableColumnFlags_WidthStretch, 1.6f);
        ImGui::TableHeadersRow();
        for (const Row& r : g.rows) {
            ImGui::TableNextRow();
            const std::string* cells[] = {&r.phase, &r.test, &r.throughput, &r.score, &r.note};
            for (int c = 0; c < 5; ++c) {
                ImGui::TableSetColumnIndex(c);
                ImGui::TextUnformatted(cells[c]->c_str());
            }
        }
        static size_t lastRows = 0;
        if (g.rows.size() != lastRows) {
            lastRows = g.rows.size();
            ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndTable();
    }

    if (!g.crashMessage.empty()) ImGui::OpenPopup("Benchmark crashed");
    if (ImGui::BeginPopupModal("Benchmark crashed", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(g.crashMessage.c_str());
        if (ImGui::Button("OK", ImVec2(120 * scale, 0))) {
            g.crashMessage.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::End();
}

// A system UI font when one is installed (Latin-1 plus a few punctuation
// marks); ImGui's built-in font otherwise.
void load_font(float scale) {
    ImGuiIO& io = ImGui::GetIO();
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2013, 0x2026, 0};
    const char* candidates[] = {
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    };
    for (const char* path : candidates)
        if (access(path, R_OK) == 0 && io.Fonts->AddFontFromFileTTF(path, 16.0f * scale, nullptr, ranges)) return;
    ImFontConfig cfg;
    cfg.SizePixels = 13.0f * scale;
    io.Fonts->AddFontDefault(&cfg);
}

int run_gui() {
    signal(SIGPIPE, SIG_IGN);
    // X11 (Xwayland on Wayland desktops): the only windowing backend built in.
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
    if (!glfwInit()) {
        std::fprintf(stderr, "insomniac-gui: no X11 display (the command-line 'insomniac' works without one)\n");
        return 1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    const std::string title = std::string("Insomniac ") + ins_engine_version();
    float scale = 1.0f;
    if (GLFWmonitor* m = glfwGetPrimaryMonitor()) {
        float sx = 1, sy = 1;
        glfwGetMonitorContentScale(m, &sx, &sy);
        scale = std::max(1.0f, sy);
    }
    g.window = glfwCreateWindow(static_cast<int>(720 * scale), static_cast<int>(760 * scale), title.c_str(), nullptr, nullptr);
    if (!g.window) {
        std::fprintf(stderr, "insomniac-gui: could not create an OpenGL 3.0 window\n");
        glfwTerminate();
        return 1;
    }
    glfwSetWindowSizeLimits(g.window, static_cast<int>(600 * scale), static_cast<int>(600 * scale), GLFW_DONT_CARE, GLFW_DONT_CARE);
    glfwMakeContextCurrent(g.window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.FrameRounding = 4;
    style.GrabRounding = 4;
    style.ScaleAllSizes(scale);
    load_font(scale);
    ImGui_ImplGlfw_InitForOpenGL(g.window, true);
    ImGui_ImplOpenGL3_Init("#version 130");
    // libGL is never linked: the three calls made here come from the context.
    using ViewportFn = void (*)(int, int, int, int);
    using ClearColorFn = void (*)(float, float, float, float);
    using ClearFn = void (*)(unsigned);
    const auto glViewport = reinterpret_cast<ViewportFn>(glfwGetProcAddress("glViewport"));
    const auto glClearColor = reinterpret_cast<ClearColorFn>(glfwGetProcAddress("glClearColor"));
    const auto glClear = reinterpret_cast<ClearFn>(glfwGetProcAddress("glClear"));
    constexpr unsigned kColorBufferBit = 0x00004000;  // GL_COLOR_BUFFER_BIT

    fill_cpu_lists();
#ifdef INS_HAVE_GPU
    g.gpuProbe = true;
    g.status = "Looking for GPUs (Vulkan, OpenGL)...";
    start_worker({"gpu-info"});
#endif

    while (!glfwWindowShouldClose(g.window)) {
        // Idle redraws are cheap and rare: the window must not steal CPU time
        // from a running benchmark.
        glfwWaitEventsTimeout(g.child > 0 ? 0.25 : 1.0);
        drain_events();
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        draw_ui(scale);
        ImGui::Render();
        int w, h;
        glfwGetFramebufferSize(g.window, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.06f, 0.06f, 0.07f, 1.0f);
        glClear(kColorBufferBit);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(g.window);
    }
    cancel_worker();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(g.window);
    glfwTerminate();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--worker") == 0) return run_worker(argc, argv);
    return run_gui();
}
