// Historical: the old-vs-new equivalence harness upstream used to validate
// the 0.9.3b workload changes against 0.9.0. It targets the monolithic
// app/src/main/cpp/benchmark_engine.cpp of those releases (see the
// upstream-0.9.7 branch history), not the shared engine in core/.
// Host-only test, not part of the app.
// Build (Linux, from the project root; JINC = JDK include directory):
//   Z=app/src/main/cpp/third_party/zlib
//   for f in adler32 compress crc32 deflate inffast inflate inftrees trees uncompr zutil; do
//     clang -O3 -DZ_PREFIX -w -c $Z/$f.c -o /tmp/z_$f.o; done
//   clang++ -std=c++17 -O3 -maes -msse4.1 -c app/src/main/cpp/aes_x86.cpp -o /tmp/aes_x86.o
//   clang++ -std=c++17 -O2 -DZ_PREFIX -DINSOMNIAC_HAVE_AES_HW=1 -I$Z -Iapp/src/main/cpp
//     -I$JINC -I$JINC/linux -DNEW_ENGINE
//     -DENGINE_PATH='"app/src/main/cpp/benchmark_engine.cpp"' tests/equivalence_vs_090.cpp
//     /tmp/aes_x86.o /tmp/z_*.o -lpthread
// Build once against the 0.9.0 engine (no -DNEW_ENGINE, link the system -lz) and
// once against this engine, then compare the printed route/compression/AES lines.
// Old-vs-new equivalence harness. Compiled twice: against the 0.9.0 engine and
// against the 0.9.3b engine (ENGINE_PATH), printing deterministic results.
#include <jni.h>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>
#include <algorithm>
#include <sched.h>
#include <unistd.h>
#include <cstdio>
#include <string>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <set>
#include <dirent.h>
#include <sys/mman.h>
#include <iomanip>
#include <limits>
#include <cctype>
#include <array>
#include <optional>
#include <queue>
#include <functional>
#include <time.h>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <unordered_map>
#include <deque>
#include <utility>
#include <tuple>
#include <bitset>
#include <list>
#include <mutex>
#include <condition_variable>
#include <zlib.h>
#if defined(__x86_64__)
#include <cpuid.h>
#endif
#if defined(__aarch64__) || defined(__arm__)
#include <arm_neon.h>
#endif
#include <sys/auxv.h>
#define private public
#include ENGINE_PATH
#undef private

static uint64_t fnv(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

int main() {
    // Route planner: results of repeated solves for several seeds.
    for (uint64_t seed : {1ULL, 2ULL, 17ULL, 123ULL, 99991ULL}) {
        CpuSuiteWorkload w(1, seed);
        std::printf("route seed=%llu", (unsigned long long)seed);
        for (int k = 0; k < 4; ++k) std::printf(" %llu", (unsigned long long)w.solveMinCostFlow());
        std::printf("\n");
    }
    // Compression input and compress2 digest (library-dependent output).
    {
        CpuSuiteWorkload w(9, 26);
        uLongf n = (uLongf)w.compressionOutput_.size();
        int rc = compress2(w.compressionOutput_.data(), &n, w.compressionInput_.data(),
                           (uLong)w.compressionInput_.size(), Z_BEST_COMPRESSION);
        std::printf("compress input=%llx rc=%d size=%lu digest=%llx zlib=%s\n",
                    (unsigned long long)fnv(w.compressionInput_.data(), w.compressionInput_.size()),
                    rc, (unsigned long)n, (unsigned long long)fnv(w.compressionOutput_.data(), n), zlibVersion());
    }
    // AES-256 CTR software reference (the 0.9.0 inner loop, pass 0, first 64 KiB).
    {
        CpuSuiteWorkload w(2, 33);
        const uint64_t seed = 33;
        std::vector<uint8_t> ref(65536);
        std::array<uint8_t, 16> counter{}, stream{};
        for (size_t block = 0; block < 65536 / 16; ++block) {
            uint64_t value = block + seed + 0;
            for (int i = 15; i >= 8; --i) { counter[i] = (uint8_t)value; value >>= 8U; }
            for (int i = 0; i < 8; ++i) counter[i] = (uint8_t)(seed >> ((i % 8) * 8));
            aes256_encrypt_block(counter.data(), stream.data(), w.aesRoundKeys_.data());
            for (size_t j = 0; j < 16; ++j) ref[block * 16 + j] = w.aesPlain_[block * 16 + j] ^ stream[j];
        }
        std::printf("aes ref digest=%llx\n", (unsigned long long)fnv(ref.data(), ref.size()));
#ifdef NEW_ENGINE
        std::vector<uint8_t> sw(65536), hw(65536);
        aes256_ctr_xor_software(w.aesRoundKeys_.data(), seed, seed, w.aesPlain_.data(), sw.data(), 4096);
        aes256_ctr_xor(detect_aes_implementation(), w.aesRoundKeys_.data(), seed, seed, w.aesPlain_.data(), hw.data(), 4096);
        std::printf("aes new-sw %s, new-hw(%s) %s\n", sw == ref ? "MATCH" : "MISMATCH",
                    aes_implementation_name(detect_aes_implementation()), hw == ref ? "MATCH" : "MISMATCH");
        // Odd block counts (tail handling) and a counter that wraps 2^64.
        bool ok = true;
        for (size_t blocks : {1, 2, 3, 5, 7, 8, 9, 15, 16, 17, 31, 33, 100}) {
            for (uint64_t base : {0ULL, 0xFFFFFFFFFFFFFFF0ULL, 0x0123456789ABCDEFULL}) {
                std::vector<uint8_t> a(blocks * 16), b(blocks * 16);
                aes256_ctr_xor_software(w.aesRoundKeys_.data(), 0xA5A5ULL, base, w.aesPlain_.data(), a.data(), blocks);
                aes256_ctr_xor(detect_aes_implementation(), w.aesRoundKeys_.data(), 0xA5A5ULL, base, w.aesPlain_.data(), b.data(), blocks);
                if (a != b) { ok = false; std::printf("  mismatch blocks=%zu base=%llx\n", blocks, (unsigned long long)base); }
            }
        }
        std::printf("aes tail/wrap sweep %s\n", ok ? "MATCH" : "MISMATCH");
        // FIPS-197 C.3 through the CTR path: nonce/counter chosen so the
        // counter block equals the FIPS plaintext; zero input -> keystream.
        const uint8_t key[32] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31};
        const uint8_t expect[16] = {0x8e,0xa2,0xb7,0xca,0x51,0x67,0x45,0xbf,0xea,0xfc,0x49,0x90,0x4b,0x49,0x60,0x89};
        uint8_t rk[240]; aes256_expand_key(key, rk);
        uint8_t zero[16] = {0}, out[16];
        aes256_ctr_xor(detect_aes_implementation(), rk, 0x7766554433221100ULL, 0x8899aabbccddeeffULL, zero, out, 1);
        std::printf("aes FIPS-197 via CTR (%s) %s\n", aes_implementation_name(detect_aes_implementation()),
                    std::memcmp(out, expect, 16) == 0 ? "PASS" : "FAIL");
        // Stream deflate (deflateReset) vs one-shot compress2, same library.
        {
            CpuSuiteWorkload c(9, 26);
            uLongf n = (uLongf)c.compressionOutput_.size();
            std::vector<uint8_t> one(n);
            compress2(one.data(), &n, c.compressionInput_.data(), (uLong)c.compressionInput_.size(), Z_BEST_COMPRESSION);
            const auto end = Clock::now() + std::chrono::milliseconds(300);
            const uint64_t units = c.runHighRatioCompression(end);
            const bool same = c.deflater_.total_out == n && std::memcmp(one.data(), c.compressionOutput_.data(), n) == 0;
            std::printf("deflateReset stream vs compress2: %s (iterations=%llu size=%lu)\n", same ? "IDENTICAL" : "DIFFERENT",
                        (unsigned long long)(units / c.compressionInput_.size()), (unsigned long)n);
        }
#endif
    }
    return 0;
}
