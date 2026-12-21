// Host-only hotplug simulator for tests. LD_PRELOAD this to make chosen CPUs
// behave like offline cores: sched_setaffinity() masks containing only
// "offline" CPUs fail with EINVAL, exactly as Linux does for unplugged cores.
//   FAKE_OFFLINE_CPUS=2,3        CPUs to treat as offline
//   FAKE_ONLINE_AFTER_MS=1500    bring them online this long after the first
//                                rejected request (omit or -1: stay offline)
//   FAKE_RESTRICTED_CPUS=1       CPUs that stay online but are refused, like
//                                CPUs outside the app's cpuset
// Offline CPUs are also hidden from /sys/devices/system/cpu/online and
// cpuN/online, which the engine reads to tell offline from restricted CPUs.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static cpu_set_t offline;
static cpu_set_t restricted;
static int onlineAfterMs = -1;
static long long firstRejectNs;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void init(void) {
    CPU_ZERO(&offline);
    CPU_ZERO(&restricted);
    const char *blocked = getenv("FAKE_RESTRICTED_CPUS");
    if (blocked) {
        char *copy = strdup(blocked), *save = NULL;
        for (char *t = strtok_r(copy, ",", &save); t; t = strtok_r(NULL, ",", &save))
            CPU_SET(atoi(t), &restricted);
        free(copy);
    }
    const char *list = getenv("FAKE_OFFLINE_CPUS");
    if (list) {
        char *copy = strdup(list), *save = NULL;
        for (char *t = strtok_r(copy, ",", &save); t; t = strtok_r(NULL, ",", &save))
            CPU_SET(atoi(t), &offline);
        free(copy);
    }
    const char *after = getenv("FAKE_ONLINE_AFTER_MS");
    if (after) onlineAfterMs = atoi(after);
}

static int still_offline(void) {
    const long long first = __atomic_load_n(&firstRejectNs, __ATOMIC_ACQUIRE);
    return onlineAfterMs < 0 || first == 0 || now_ns() - first < (long long)onlineAfterMs * 1000000LL;
}

int sched_setaffinity(pid_t pid, size_t size, const cpu_set_t *mask) {
    static int (*real)(pid_t, size_t, const cpu_set_t *);
    if (!real) real = (int (*)(pid_t, size_t, const cpu_set_t *))dlsym(RTLD_NEXT, "sched_setaffinity");
    pthread_once(&once, init);

    const int stillOffline = still_offline();
    cpu_set_t usable;
    CPU_ZERO(&usable);
    int any = 0, touchedOffline = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE && (size_t)cpu / 8 < size; ++cpu) {
        if (!CPU_ISSET_S(cpu, size, mask)) continue;
        if (CPU_ISSET(cpu, &restricted)) continue;
        if (stillOffline && CPU_ISSET(cpu, &offline)) { touchedOffline = 1; continue; }
        CPU_SET(cpu, &usable);
        any = 1;
    }
    if (!any) {
        if (touchedOffline) {
            long long zero = 0;
            __atomic_compare_exchange_n(&firstRejectNs, &zero, now_ns(), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        }
        errno = EINVAL;
        return -1;
    }
    return real(pid, sizeof usable, &usable);
}

// ---- sysfs online state ----
// Returns a read-only fd with the faked file contents, or -1 to use the real file.
static int fake_fd(const char *text) {
    const int fd = memfd_create("fake_sysfs", 0);
    if (fd < 0) return -1;
    if (write(fd, text, strlen(text)) < 0 || lseek(fd, 0, SEEK_SET) < 0) { close(fd); return -1; }
    return fd;
}

static int fake_sysfs(const char *path) {
    pthread_once(&once, init);
    if (!path || !still_offline()) return -1;
    if (strcmp(path, "/sys/devices/system/cpu/online") == 0) {
        const int n = (int)sysconf(_SC_NPROCESSORS_CONF);
        char buf[4096] = "";
        size_t len = 0;
        for (int cpu = 0; cpu < n && cpu < CPU_SETSIZE; ++cpu) {
            if (CPU_ISSET(cpu, &offline)) continue;
            len += (size_t)snprintf(buf + len, sizeof buf - len, len ? ",%d" : "%d", cpu);
        }
        snprintf(buf + len, sizeof buf - len, "\n");
        return fake_fd(buf);
    }
    int cpu = -1;
    char tail[16];
    if (sscanf(path, "/sys/devices/system/cpu/cpu%d/%15s", &cpu, tail) == 2 &&
        strcmp(tail, "online") == 0 && cpu >= 0 && cpu < CPU_SETSIZE && CPU_ISSET(cpu, &offline))
        return fake_fd("0\n");
    return -1;
}

#define FAKE_OPEN(name, ...)                                                      \
    static int (*real)(__VA_ARGS__);                                              \
    if (!real) real = (int (*)(__VA_ARGS__))dlsym(RTLD_NEXT, name);               \
    const int fake = fake_sysfs(path);

int open(const char *path, int flags, ...) {
    FAKE_OPEN("open", const char *, int, ...)
    va_list ap;
    va_start(ap, flags);
    const mode_t mode = va_arg(ap, mode_t);
    va_end(ap);
    return fake >= 0 ? fake : real(path, flags, mode);
}

int open64(const char *path, int flags, ...) {
    FAKE_OPEN("open64", const char *, int, ...)
    va_list ap;
    va_start(ap, flags);
    const mode_t mode = va_arg(ap, mode_t);
    va_end(ap);
    return fake >= 0 ? fake : real(path, flags, mode);
}

int openat(int dir, const char *path, int flags, ...) {
    FAKE_OPEN("openat", int, const char *, int, ...)
    va_list ap;
    va_start(ap, flags);
    const mode_t mode = va_arg(ap, mode_t);
    va_end(ap);
    return fake >= 0 ? fake : real(dir, path, flags, mode);
}

FILE *fopen(const char *path, const char *mode) {
    static FILE *(*real)(const char *, const char *);
    if (!real) real = (FILE * (*)(const char *, const char *)) dlsym(RTLD_NEXT, "fopen");
    const int fake = fake_sysfs(path);
    return fake >= 0 ? fdopen(fake, "r") : real(path, mode);
}

FILE *fopen64(const char *path, const char *mode) {
    static FILE *(*real)(const char *, const char *);
    if (!real) real = (FILE * (*)(const char *, const char *)) dlsym(RTLD_NEXT, "fopen64");
    const int fake = fake_sysfs(path);
    return fake >= 0 ? fdopen(fake, "r") : real(path, mode);
}
