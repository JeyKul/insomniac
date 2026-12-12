// Host-only hotplug simulator for tests. LD_PRELOAD this to make chosen CPUs
// behave like offline cores: sched_setaffinity() masks containing only
// "offline" CPUs fail with EINVAL, exactly as Linux does for unplugged cores.
//   FAKE_OFFLINE_CPUS=2,3        CPUs to treat as offline
//   FAKE_ONLINE_AFTER_MS=1500    bring them online this long after the first
//                                rejected request (omit or -1: stay offline)
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static cpu_set_t offline;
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

int sched_setaffinity(pid_t pid, size_t size, const cpu_set_t *mask) {
    static int (*real)(pid_t, size_t, const cpu_set_t *);
    if (!real) real = (int (*)(pid_t, size_t, const cpu_set_t *))dlsym(RTLD_NEXT, "sched_setaffinity");
    pthread_once(&once, init);

    long long first = __atomic_load_n(&firstRejectNs, __ATOMIC_ACQUIRE);
    int stillOffline = onlineAfterMs < 0 || first == 0 ||
                       now_ns() - first < (long long)onlineAfterMs * 1000000LL;
    if (stillOffline) {
        cpu_set_t usable;
        CPU_ZERO(&usable);
        int any = 0;
        for (int cpu = 0; cpu < CPU_SETSIZE && (size_t)cpu / 8 < size; ++cpu)
            if (CPU_ISSET_S(cpu, size, mask) && !CPU_ISSET(cpu, &offline)) { CPU_SET(cpu, &usable); any = 1; }
        if (!any) {
            long long zero = 0;
            __atomic_compare_exchange_n(&firstRejectNs, &zero, now_ns(), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            errno = EINVAL;
            return -1;
        }
        return real(pid, sizeof usable, &usable);
    }
    return real(pid, size, mask);
}
