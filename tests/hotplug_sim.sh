#!/bin/sh
# Host-only CPU hotplug regression test (Linux). Simulates offline cores by
# making sched_setaffinity() reject them with EINVAL via LD_PRELOAD.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-$(mktemp -d)}
JNI=${JNI_INCLUDE:-/usr/lib/jvm/default/include}
NCPU=$(nproc)
[ "$NCPU" -ge 4 ] || { echo "SKIP: need >= 4 CPUs"; exit 0; }
A=$((NCPU - 2)); B=$((NCPU - 1))

# CTest passes prebuilt binaries; standalone use builds them.
if [ -z "${PROBE:-}" ]; then
    cc -O2 -fPIC -shared -o "$OUT/fake_hotplug.so" "$ROOT/tools/fake_hotplug.c" -ldl
    (cd "$OUT" && cc -O2 -c -w -DHAVE_UNISTD_H "$ROOT"/third_party/zlib/*.c)
    c++ -std=c++17 -O2 -I"$JNI" -I"$JNI/linux" -I"$ROOT/core/include" -I"$ROOT/third_party/zlib" \
        "$ROOT/tools/hotplug_probe.cpp" "$OUT"/*.o -o "$OUT/probe" -pthread
    PROBE="$OUT/probe"; FAKE_HOTPLUG="$OUT/fake_hotplug.so"
fi

run() { env FAKE_OFFLINE_CPUS="$A,$B" LD_PRELOAD="$FAKE_HOTPLUG" "$@"; }
check() { # name json python-expr
    if printf '%s' "$2" | python3 -I -c "import json,sys; d=json.load(sys.stdin); sys.exit(0 if ($3) else 1)"; then
        echo "PASS $1"
    else
        echo "FAIL $1: $2"; exit 1
    fi
}

check "multi: cores never online -> degraded run on remaining cores" \
    "$(run "$PROBE" multi 2)" \
    "d['ok'] and d['degraded'] and d['unavailableCpus']==[$A,$B] and d['threadsUsed']==$NCPU-2"
check "multi: cores online after 3s -> full run" \
    "$(FAKE_ONLINE_AFTER_MS=3000 run "$PROBE" multi 2)" \
    "d['ok'] and not d['degraded'] and d['threadsUsed']==$NCPU"
check "single suite: target online after 1s -> pinned with wake load" \
    "$(FAKE_ONLINE_AFTER_MS=1000 run "$PROBE" suite $A)" \
    "d['ok'] and d['wakeLoadUsed'] and d['pinWaitMs']>=900"
check "single: target never online -> clean failure" \
    "$(run "$PROBE" single 2 $A)" \
    "(not d['ok']) and d['error']=='exclusive_affinity_not_obtained' and d['pinErrno']==22"
