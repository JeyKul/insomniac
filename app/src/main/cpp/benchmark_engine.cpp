#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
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
#include <zlib.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#define TB_HAS_NEON 1
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#define TB_HAS_NEON 1
#else
#define TB_HAS_NEON 0
#endif

namespace {
using Clock = std::chrono::steady_clock;
constexpr int kCpuSuiteWorkloadCount = 10;
std::atomic<uint64_t> g_sink{0};
std::atomic<bool> g_cancelSingleCoreSuite{false};
// Suite progress is expressed in permille-workload units: 0..10000 for ten lanes.
std::atomic<int> g_singleCoreSuiteProgressPermille{0};

bool pin_thread(int cpu) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return sched_setaffinity(0, sizeof(cpu_set_t), &set) == 0;
}

bool thread_is_pinned_exclusively_to(int cpu) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) return false;
    cpu_set_t effective;
    CPU_ZERO(&effective);
    if (sched_getaffinity(0, sizeof(cpu_set_t), &effective) != 0) return false;
    return CPU_COUNT(&effective) == 1 && CPU_ISSET(cpu, &effective);
}

std::vector<int> discover_online_cpus();

// Hotplug governors (Qualcomm core_ctl/thermal hotplug, mpdecision, vendor
// perf HALs) take cores fully offline when idle or warm. Linux rejects an
// affinity mask containing only offline CPUs with EINVAL, and an app cannot
// online a core itself; it can only create demand and wait. This spins one
// unpinned helper per online CPU so the governor sees sustained load. It is
// only ever active while waiting for a pin, never during warm-up or
// measurement.
class HotplugWakeLoad {
public:
    ~HotplugWakeLoad() { stop(); }

    void start(const cpu_set_t* restoreMask) {
        if (!helpers_.empty()) return;
        stop_.store(false, std::memory_order_release);
        const size_t count = std::max<size_t>(1, discover_online_cpus().size());
        cpu_set_t mask{};
        const bool haveMask = restoreMask != nullptr;
        if (haveMask) mask = *restoreMask;
        for (size_t i = 0; i < count; ++i) {
            helpers_.emplace_back([this, mask, haveMask]() {
                // Threads inherit the creator's mask; widen back to the
                // original set so helpers are free to land on any online CPU.
                if (haveMask) (void)sched_setaffinity(0, sizeof(mask), &mask);
                uint64_t x = 0x9E3779B97F4A7C15ULL;
                while (!stop_.load(std::memory_order_acquire)) {
                    for (int i = 0; i < 20000; ++i) x = x * 6364136223846793005ULL + 1442695040888963407ULL;
                }
                g_sink.fetch_add(x, std::memory_order_relaxed);
            });
        }
    }

    void stop() {
        stop_.store(true, std::memory_order_release);
        for (auto& helper : helpers_) helper.join();
        helpers_.clear();
    }

    bool used() const { return used_; }
    void markUsed() { used_ = true; }

private:
    std::vector<std::thread> helpers_;
    std::atomic<bool> stop_{false};
    bool used_ = false;
};

struct ExclusivePinResult {
    bool pinned = false;
    bool cancelled = false;
    bool wakeLoadUsed = false;
    int attempts = 0;
    int lastErrno = 0;
    int cpuAfterPin = -1;
    int maskCountAfterPin = -1;
    int waitedMs = 0;
};

// How long a single-core run waits for its target CPU to accept an exclusive
// affinity mask. Long enough for load-driven hotplug to online a core.
constexpr int kExclusivePinWindowMs = 4000;

// Pin the calling thread exclusively to `cpu`, confirming the scheduler has
// actually migrated it. If the CPU is offline (EINVAL), drive wake load and
// keep retrying until `windowMs` elapses. Benchmark work never runs here.
ExclusivePinResult pin_exclusive_with_wakeup(int cpu, int windowMs,
                                             const std::atomic<bool>* cancel) {
    ExclusivePinResult result;
    if (cpu < 0 || cpu >= CPU_SETSIZE) return result;
    cpu_set_t original{};
    const bool originalKnown = sched_getaffinity(0, sizeof(original), &original) == 0;
    cpu_set_t requested{};
    CPU_ZERO(&requested);
    CPU_SET(cpu, &requested);

    HotplugWakeLoad wake;
    const auto start = Clock::now();
    const auto deadline = start + std::chrono::milliseconds(std::max(0, windowMs));
    do {
        if (cancel && cancel->load(std::memory_order_acquire)) {
            result.cancelled = true;
            break;
        }
        ++result.attempts;
        errno = 0;
        if (sched_setaffinity(0, sizeof(requested), &requested) != 0) {
            result.lastErrno = errno;
            if (result.lastErrno == EINVAL && !result.wakeLoadUsed) {
                wake.start(originalKnown ? &original : nullptr);
                result.wakeLoadUsed = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        // A successful sched_setaffinity call can precede the actual
        // migration. Wait to be observed on the requested CPU.
        for (int check = 0; check < 50; ++check) {
            cpu_set_t effective{};
            if (sched_getaffinity(0, sizeof(effective), &effective) == 0) {
                result.maskCountAfterPin = CPU_COUNT(&effective);
                result.cpuAfterPin = sched_getcpu();
                if (result.maskCountAfterPin == 1 && CPU_ISSET(cpu, &effective) &&
                    result.cpuAfterPin == cpu) {
                    result.pinned = true;
                    result.lastErrno = 0;
                    break;
                }
            }
            sched_yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (!result.pinned) std::this_thread::sleep_for(std::chrono::milliseconds(25));
    } while (!result.pinned && Clock::now() < deadline);

    // Stop helpers before returning so they never overlap warm-up/measurement.
    wake.stop();
    result.waitedMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - start).count());
    if (!result.pinned && originalKnown)
        (void)sched_setaffinity(0, sizeof(original), &original);
    return result;
}

// Frozen core-classifier kernels. These are deliberately kept separate from
// the user-visible CPU benchmark suite so future suite changes cannot alter
// LITTLE / BIG / PRIME classification. Do not bind these internal IDs to UI IDs.

struct CompilerToken {
    enum Kind : uint8_t { IDENT, NUMBER, SYMBOL } kind = SYMBOL;
    uint32_t symbol = 0;
    uint64_t number = 0;
    char op = 0;
};

struct CompilerRpn {
    bool constant = false;
    uint64_t value = 0;
    uint32_t symbol = 0;
    char op = 0;
};

uint32_t hash_bytes(const char* data, size_t length) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; ++i) {
        hash ^= static_cast<uint8_t>(data[i]);
        hash *= 16777619u;
    }
    return hash;
}

std::string make_compiler_corpus(uint64_t seed) {
    std::ostringstream source;
    for (int function = 0; function < 18; ++function) {
        source << "fn transform_" << function << "(x) {\n";
        for (int statement = 0; statement < 36; ++statement) {
            const int previous = std::max(0, statement - 1);
            const int a = 3 + static_cast<int>((seed + function * 13 + statement * 7) % 29);
            const int b = 5 + static_cast<int>((seed + function * 5 + statement * 11) % 41);
            const int c = 7 + static_cast<int>((seed + function * 17 + statement * 3) % 53);
            const int d = 2 + static_cast<int>((seed + function + statement * 2) % 7);
            source << "let v" << statement << " = ((";
            if (statement == 0) source << "x + " << a;
            else source << "v" << previous << " + x * " << a;
            source << ") * (" << b << " + " << c << ") - ("
                   << a << " * " << c << ")) / " << d << ";\n";
        }
        source << "return v35;\n}\n";
    }
    return source.str();
}

bool tokenize_compiler_source(const std::string& source, std::vector<CompilerToken>& tokens) {
    tokens.clear();
    tokens.reserve(source.size() / 3);
    size_t i = 0;
    while (i < source.size()) {
        const unsigned char ch = static_cast<unsigned char>(source[i]);
        if (std::isspace(ch)) { ++i; continue; }
        if (std::isalpha(ch) || ch == '_') {
            const size_t start = i++;
            while (i < source.size()) {
                const unsigned char c = static_cast<unsigned char>(source[i]);
                if (!std::isalnum(c) && c != '_') break;
                ++i;
            }
            CompilerToken token;
            token.kind = CompilerToken::IDENT;
            token.symbol = hash_bytes(source.data() + start, i - start);
            tokens.push_back(token);
            continue;
        }
        if (std::isdigit(ch)) {
            const size_t start = i;
            while (i < source.size() && std::isdigit(static_cast<unsigned char>(source[i]))) ++i;
            CompilerToken token;
            token.kind = CompilerToken::NUMBER;
            token.number = std::strtoull(source.c_str() + start, nullptr, 10);
            tokens.push_back(token);
            continue;
        }
        CompilerToken token;
        token.kind = CompilerToken::SYMBOL;
        token.op = static_cast<char>(ch);
        tokens.push_back(token);
        ++i;
    }
    return !tokens.empty();
}

int compiler_precedence(char op) {
    switch (op) {
        case '*': case '/': return 2;
        case '+': case '-': return 1;
        default: return 0;
    }
}

uint64_t compiler_eval(char op, uint64_t lhs, uint64_t rhs) {
    switch (op) {
        case '+': return lhs + rhs;
        case '-': return lhs - rhs;
        case '*': return lhs * rhs;
        case '/': return rhs == 0 ? lhs : lhs / rhs;
        default: return lhs ^ rhs;
    }
}

uint64_t compile_and_optimize_source(const std::string& source) {
    std::vector<CompilerToken> tokens;
    if (!tokenize_compiler_source(source, tokens)) return 0;
    std::vector<CompilerRpn> output;
    std::vector<char> operators;
    std::vector<CompilerRpn> values;
    output.reserve(256);
    operators.reserve(64);
    values.reserve(64);

    uint64_t irHash = 1469598103934665603ULL;
    uint64_t emittedInstructions = 0;
    const uint32_t letHash = hash_bytes("let", 3);
    const uint32_t returnHash = hash_bytes("return", 6);

    for (size_t i = 0; i < tokens.size(); ++i) {
        const CompilerToken& token = tokens[i];
        if (token.kind != CompilerToken::IDENT ||
            (token.symbol != letHash && token.symbol != returnHash)) continue;

        if (token.symbol == letHash) {
            // Skip the declared variable and '='; declarations are part of the
            // front-end workload, while the expression is lowered to IR.
            if (i + 2 >= tokens.size() || tokens[i + 1].kind != CompilerToken::IDENT || tokens[i + 2].op != '=')
                return 0;
            i += 3;
        } else {
            ++i;
        }

        output.clear();
        operators.clear();
        bool expectOperand = true;
        for (; i < tokens.size() && tokens[i].op != ';'; ++i) {
            const CompilerToken& item = tokens[i];
            if (item.kind == CompilerToken::NUMBER) {
                output.push_back(CompilerRpn{true, item.number, 0, 0});
                expectOperand = false;
            } else if (item.kind == CompilerToken::IDENT) {
                output.push_back(CompilerRpn{false, 0, item.symbol, 0});
                expectOperand = false;
            } else if (item.op == '(') {
                operators.push_back('(');
                expectOperand = true;
            } else if (item.op == ')') {
                while (!operators.empty() && operators.back() != '(') {
                    output.push_back(CompilerRpn{false, 0, 0, operators.back()});
                    operators.pop_back();
                }
                if (operators.empty()) return 0;
                operators.pop_back();
                expectOperand = false;
            } else if (item.op == '+' || item.op == '-' || item.op == '*' || item.op == '/') {
                if (expectOperand) return 0;
                while (!operators.empty() && operators.back() != '(' &&
                       compiler_precedence(operators.back()) >= compiler_precedence(item.op)) {
                    output.push_back(CompilerRpn{false, 0, 0, operators.back()});
                    operators.pop_back();
                }
                operators.push_back(item.op);
                expectOperand = true;
            } else {
                return 0;
            }
        }
        if (i >= tokens.size() || expectOperand) return 0;
        while (!operators.empty()) {
            if (operators.back() == '(') return 0;
            output.push_back(CompilerRpn{false, 0, 0, operators.back()});
            operators.pop_back();
        }

        values.clear();
        for (const CompilerRpn& node : output) {
            if (node.op == 0) {
                values.push_back(node);
                continue;
            }
            if (values.size() < 2) return 0;
            const CompilerRpn rhs = values.back(); values.pop_back();
            const CompilerRpn lhs = values.back(); values.pop_back();
            CompilerRpn folded;
            if (lhs.constant && rhs.constant && !(node.op == '/' && rhs.value == 0)) {
                folded.constant = true;
                folded.value = compiler_eval(node.op, lhs.value, rhs.value);
            } else {
                folded.constant = false;
                folded.symbol = static_cast<uint32_t>(lhs.symbol * 33u + rhs.symbol * 17u + static_cast<uint8_t>(node.op));
                ++emittedInstructions;
            }
            values.push_back(folded);
            irHash ^= static_cast<uint64_t>(folded.symbol) ^ static_cast<uint64_t>(folded.value);
            irHash *= 1099511628211ULL;
        }
        if (values.size() != 1) return 0;
        irHash ^= static_cast<uint64_t>(values.back().value) ^ values.back().symbol;
        irHash *= 1099511628211ULL;
    }

    // A compact final optimization/validation pass over the pseudo-IR: remove
    // identities and hash the surviving instruction stream.
    irHash ^= emittedInstructions + tokens.size();
    irHash *= 1099511628211ULL;
    return irHash;
}

static constexpr uint8_t kAesSbox[256] = {
0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

uint8_t aes_xtime(uint8_t value) {
    return static_cast<uint8_t>((value << 1U) ^ ((value & 0x80U) ? 0x1bU : 0U));
}

void aes128_expand_key(const uint8_t key[16], uint8_t roundKeys[176]) {
    std::memcpy(roundKeys, key, 16);
    uint8_t rcon = 1;
    for (int generated = 16; generated < 176; generated += 4) {
        uint8_t t[4];
        std::memcpy(t, roundKeys + generated - 4, 4);
        if ((generated % 16) == 0) {
            const uint8_t first = t[0];
            t[0] = kAesSbox[t[1]] ^ rcon;
            t[1] = kAesSbox[t[2]];
            t[2] = kAesSbox[t[3]];
            t[3] = kAesSbox[first];
            rcon = aes_xtime(rcon);
        }
        for (int j = 0; j < 4; ++j)
            roundKeys[generated + j] = roundKeys[generated - 16 + j] ^ t[j];
    }
}

void aes128_encrypt_block(const uint8_t input[16], uint8_t output[16], const uint8_t roundKeys[176]) {
    uint8_t state[16];
    for (int i = 0; i < 16; ++i) state[i] = input[i] ^ roundKeys[i];
    for (int round = 1; round <= 10; ++round) {
        for (int i = 0; i < 16; ++i) state[i] = kAesSbox[state[i]];
        uint8_t shifted[16];
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                shifted[col * 4 + row] = state[((col + row) & 3) * 4 + row];
        std::memcpy(state, shifted, 16);
        if (round != 10) {
            for (int col = 0; col < 4; ++col) {
                const int p = col * 4;
                const uint8_t a = state[p], b = state[p + 1], c = state[p + 2], d = state[p + 3];
                const uint8_t total = a ^ b ^ c ^ d;
                state[p]     ^= total ^ aes_xtime(a ^ b);
                state[p + 1] ^= total ^ aes_xtime(b ^ c);
                state[p + 2] ^= total ^ aes_xtime(c ^ d);
                state[p + 3] ^= total ^ aes_xtime(d ^ a);
            }
        }
        const int keyOffset = round * 16;
        for (int i = 0; i < 16; ++i) state[i] ^= roundKeys[keyOffset + i];
    }
    std::memcpy(output, state, 16);
}


class CoreProfileWorkload {
public:
    CoreProfileWorkload(int id, uint64_t seed) : id_(id), seed_(seed) {
        switch (id_) {
            case 0:
                compilerSource_ = make_compiler_corpus(seed_);
                break;
            case 1:
                prepareCompression();
                break;
            case 2:
                prepareAes();
                break;
            case 3:
                prepareSgemm();
                break;
            case 4:
                prepareHdr();
                break;
            default:
                break;
        }
    }

    uint64_t runUntil(Clock::time_point end) {
        switch (id_) {
            case 0: return runCompiler(end);
            case 1: return runCompression(end);
            case 2: return runAes(end);
            case 3: return runSgemm(end);
            case 4: return runHdr(end);
            default: return 0;
        }
    }

private:
    static constexpr size_t kDatasetBytes = 256U * 1024U;
    int id_;
    uint64_t seed_;
    std::string compilerSource_;
    std::vector<uint8_t> input_;
    std::vector<uint8_t> decoded_;
    std::vector<uint8_t> compressed_;
    std::array<uint8_t, 176> roundKeys_{};
    std::vector<uint8_t> plain_;
    std::vector<uint8_t> cipher_;
    std::vector<float> matrixA_;
    std::vector<float> matrixB_;
    std::vector<float> matrixC_;
    std::array<std::vector<uint8_t>, 4> hdrImages_;
    std::vector<uint8_t> hdrOutput_;

    void prepareCompression() {
        input_.resize(kDatasetBytes);
        decoded_.resize(kDatasetBytes);
        compressed_.resize(static_cast<size_t>(compressBound(static_cast<uLong>(kDatasetBytes))));
        for (size_t i = 0; i < input_.size(); ++i) {
            const uint64_t mix = static_cast<uint64_t>(i) * 0x9E3779B185EBCA87ULL + seed_;
            input_[i] = (i % 97U < 71U)
                ? static_cast<uint8_t>('A' + ((i / 13U + seed_) % 23U))
                : static_cast<uint8_t>(mix >> 29U);
        }
    }

    void prepareAes() {
        std::array<uint8_t, 16> key{};
        for (size_t i = 0; i < key.size(); ++i)
            key[i] = static_cast<uint8_t>((seed_ >> ((i % 8U) * 8U)) + i * 19U);
        aes128_expand_key(key.data(), roundKeys_.data());
        plain_.resize(kDatasetBytes);
        cipher_.resize(kDatasetBytes);
        for (size_t i = 0; i < plain_.size(); ++i)
            plain_[i] = static_cast<uint8_t>((i * 131U + (i >> 4U) + seed_) & 0xffU);
    }

    void prepareSgemm() {
        constexpr int N = 160;
        const size_t count = static_cast<size_t>(N) * N;
        matrixA_.resize(count);
        matrixB_.resize(count);
        matrixC_.resize(count);
        for (size_t i = 0; i < count; ++i) {
            matrixA_[i] = static_cast<float>((i * 17U + seed_ * 3U) % 101U) * 0.0099f + 0.01f;
            matrixB_[i] = static_cast<float>((i * 29U + seed_ * 7U) % 97U) * 0.0102f + 0.02f;
        }
    }

    void prepareHdr() {
        constexpr int WIDTH = 320;
        constexpr int HEIGHT = 240;
        constexpr size_t PIXELS = static_cast<size_t>(WIDTH) * HEIGHT;
        constexpr size_t CHANNELS = 3;
        const size_t sampleCount = PIXELS * CHANNELS;
        for (size_t e = 0; e < hdrImages_.size(); ++e) {
            hdrImages_[e].resize(sampleCount);
            for (size_t i = 0; i < sampleCount; ++i) {
                const unsigned base = static_cast<unsigned>((i * 37U + (i / 17U) * 11U + seed_ * 3U) % 220U);
                const unsigned exposure = static_cast<unsigned>(e + 1U);
                hdrImages_[e][i] = static_cast<uint8_t>(std::min(255U, (base * exposure) / 2U + 7U));
            }
        }
        hdrOutput_.resize(sampleCount);
    }

    uint64_t runCompiler(Clock::time_point end) {
        uint64_t sourceBytes = 0;
        while (Clock::now() < end) {
            const uint64_t result = compile_and_optimize_source(compilerSource_);
            if (result == 0) break;
            g_sink.fetch_xor(result, std::memory_order_relaxed);
            sourceBytes += compilerSource_.size();
        }
        return sourceBytes;
    }

    uint64_t runCompression(Clock::time_point end) {
        uint64_t bytesProcessed = 0;
        while (Clock::now() < end) {
            uLongf compressedBytes = static_cast<uLongf>(compressed_.size());
            const int zipped = compress2(compressed_.data(), &compressedBytes,
                                         input_.data(), static_cast<uLong>(input_.size()), Z_BEST_SPEED);
            if (zipped != Z_OK) break;
            uLongf decodedBytes = static_cast<uLongf>(decoded_.size());
            const int unzipped = uncompress(decoded_.data(), &decodedBytes,
                                            compressed_.data(), compressedBytes);
            const size_t check = static_cast<size_t>(seed_ % decoded_.size());
            if (unzipped != Z_OK || decodedBytes != input_.size() || decoded_[check] != input_[check])
                break;
            g_sink.fetch_xor(static_cast<uint64_t>(compressedBytes) ^ decodedBytes, std::memory_order_relaxed);
            // Count source bytes once per complete encode/decode round trip.
            bytesProcessed += input_.size();
        }
        return bytesProcessed;
    }

    uint64_t runAes(Clock::time_point end) {
        uint64_t bytesEncrypted = 0;
        std::array<uint8_t, 16> counter{};
        std::array<uint8_t, 16> stream{};
        while (Clock::now() < end) {
            for (size_t block = 0; block < kDatasetBytes / 16U; ++block) {
                uint64_t value = static_cast<uint64_t>(block) + seed_ + bytesEncrypted / kDatasetBytes;
                for (int i = 15; i >= 8; --i) {
                    counter[static_cast<size_t>(i)] = static_cast<uint8_t>(value);
                    value >>= 8U;
                }
                for (int i = 0; i < 8; ++i)
                    counter[static_cast<size_t>(i)] = static_cast<uint8_t>(seed_ >> ((i % 8) * 8));
                aes128_encrypt_block(counter.data(), stream.data(), roundKeys_.data());
                const size_t offset = block * 16U;
                for (size_t j = 0; j < 16; ++j)
                    cipher_[offset + j] = plain_[offset + j] ^ stream[j];
            }
            uint64_t checksum = 1469598103934665603ULL;
            for (uint8_t valueByte : cipher_) {
                checksum ^= valueByte;
                checksum *= 1099511628211ULL;
            }
            g_sink.fetch_xor(checksum, std::memory_order_relaxed);
            bytesEncrypted += kDatasetBytes;
        }
        return bytesEncrypted;
    }

    uint64_t runSgemm(Clock::time_point end) {
        constexpr int N = 160;
        constexpr int BLOCK = 32;
        constexpr uint64_t kFlopsPerGemm = 2ULL * N * N * N;
        uint64_t flops = 0;
        while (Clock::now() < end) {
            std::fill(matrixC_.begin(), matrixC_.end(), 0.0f);
            for (int ii = 0; ii < N; ii += BLOCK) {
                for (int kk = 0; kk < N; kk += BLOCK) {
                    for (int jj = 0; jj < N; jj += BLOCK) {
                        for (int i = ii; i < ii + BLOCK; ++i) {
                            for (int k = kk; k < kk + BLOCK; ++k) {
                                const float aik = matrixA_[static_cast<size_t>(i) * N + k];
                                const size_t bRow = static_cast<size_t>(k) * N;
                                const size_t cRow = static_cast<size_t>(i) * N;
                                for (int j = jj; j < jj + BLOCK; ++j)
                                    matrixC_[cRow + j] += aik * matrixB_[bRow + j];
                            }
                        }
                    }
                }
            }
            double checksum = 0.0;
            for (float value : matrixC_) checksum += static_cast<double>(value);
            uint64_t checksumBits = 0;
            std::memcpy(&checksumBits, &checksum, sizeof(checksumBits));
            g_sink.fetch_xor(checksumBits, std::memory_order_relaxed);
            flops += kFlopsPerGemm;
        }
        return flops;
    }

    uint64_t runHdr(Clock::time_point end) {
        constexpr int WIDTH = 320;
        constexpr int HEIGHT = 240;
        constexpr size_t PIXELS = static_cast<size_t>(WIDTH) * HEIGHT;
        constexpr size_t CHANNELS = 3;
        const std::array<float, 4> exposureScale = {0.25f, 0.5f, 1.0f, 2.0f};
        uint64_t pixelsProcessed = 0;
        while (Clock::now() < end) {
            for (size_t pixel = 0; pixel < PIXELS; ++pixel) {
                for (size_t channel = 0; channel < CHANNELS; ++channel) {
                    const size_t offset = pixel * CHANNELS + channel;
                    float weighted = 0.0f;
                    float totalWeight = 0.0f;
                    for (size_t e = 0; e < hdrImages_.size(); ++e) {
                        const float encoded = static_cast<float>(hdrImages_[e][offset]) * (1.0f / 255.0f);
                        const float linear = std::pow(encoded, 2.2f) * exposureScale[e];
                        const float weight = std::max(0.01f, 1.0f - std::fabs(encoded * 2.0f - 1.0f));
                        weighted += linear * weight;
                        totalWeight += weight;
                    }
                    const float hdr = weighted / totalWeight;
                    const float mapped = hdr / (1.0f + hdr);
                    const float display = std::pow(std::max(0.0f, mapped), 1.0f / 2.2f);
                    hdrOutput_[offset] = static_cast<uint8_t>(std::min(255.0f, display * 255.0f + 0.5f));
                }
            }
            uint64_t checksum = 1469598103934665603ULL;
            for (uint8_t value : hdrOutput_) {
                checksum ^= value;
                checksum *= 1099511628211ULL;
            }
            g_sink.fetch_xor(checksum, std::memory_order_relaxed);
            pixelsProcessed += PIXELS;
        }
        return pixelsProcessed;
    }
};


// ThroughputBench 0.5.0 benchmark suite.
//
// Independently implemented workload kernels inspired by SPEC CPU2017
// application classes. They are NOT SPEC benchmark ports and do not produce
// SPEC CPU2017 scores. SPEC does not include a dedicated cryptography test;
// AES-256 CTR is an explicitly supplemental crypto workload.

uint8_t aes256_subword(uint8_t value) { return kAesSbox[value]; }

void aes256_expand_key(const uint8_t key[32], uint8_t roundKeys[240]) {
    std::memcpy(roundKeys, key, 32);
    uint8_t rcon = 1;
    for (int generated = 32; generated < 240; generated += 4) {
        uint8_t t[4];
        std::memcpy(t, roundKeys + generated - 4, 4);
        if ((generated % 32) == 0) {
            const uint8_t first = t[0];
            t[0] = aes256_subword(t[1]) ^ rcon;
            t[1] = aes256_subword(t[2]);
            t[2] = aes256_subword(t[3]);
            t[3] = aes256_subword(first);
            rcon = aes_xtime(rcon);
        } else if ((generated % 32) == 16) {
            for (uint8_t& value : t) value = aes256_subword(value);
        }
        for (int j = 0; j < 4; ++j)
            roundKeys[generated + j] = roundKeys[generated - 32 + j] ^ t[j];
    }
}

void aes256_encrypt_block(const uint8_t input[16], uint8_t output[16],
                          const uint8_t roundKeys[240]) {
    uint8_t state[16];
    for (int i = 0; i < 16; ++i) state[i] = input[i] ^ roundKeys[i];
    for (int round = 1; round <= 14; ++round) {
        for (int i = 0; i < 16; ++i) state[i] = kAesSbox[state[i]];
        uint8_t shifted[16];
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                shifted[col * 4 + row] = state[((col + row) & 3) * 4 + row];
        std::memcpy(state, shifted, 16);
        if (round != 14) {
            for (int col = 0; col < 4; ++col) {
                const int p = col * 4;
                const uint8_t a = state[p], b = state[p + 1], c = state[p + 2], d = state[p + 3];
                const uint8_t total = a ^ b ^ c ^ d;
                state[p]     ^= total ^ aes_xtime(a ^ b);
                state[p + 1] ^= total ^ aes_xtime(b ^ c);
                state[p + 2] ^= total ^ aes_xtime(c ^ d);
                state[p + 3] ^= total ^ aes_xtime(d ^ a);
            }
        }
        const int keyOffset = round * 16;
        for (int i = 0; i < 16; ++i) state[i] ^= roundKeys[keyOffset + i];
    }
    std::memcpy(output, state, 16);
}

struct RouteEdge {
    int to;
    int reverse;
    int capacity;
    int cost;
};

struct Vec3d {
    double x = 0.0, y = 0.0, z = 0.0;
    Vec3d operator+(const Vec3d& b) const { return {x + b.x, y + b.y, z + b.z}; }
    Vec3d operator-(const Vec3d& b) const { return {x - b.x, y - b.y, z - b.z}; }
    Vec3d operator*(double s) const { return {x * s, y * s, z * s}; }
    Vec3d& operator+=(const Vec3d& b) { x += b.x; y += b.y; z += b.z; return *this; }
    Vec3d& operator-=(const Vec3d& b) { x -= b.x; y -= b.y; z -= b.z; return *this; }
};

double dot3(const Vec3d& a, const Vec3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3d normalize3(const Vec3d& v) {
    const double length = std::sqrt(std::max(1.0e-24, dot3(v, v)));
    return v * (1.0 / length);
}

struct RaySphere {
    Vec3d center;
    double radius;
    Vec3d albedo;
    double reflectivity;
};

bool intersect_sphere(const Vec3d& origin, const Vec3d& direction,
                      const RaySphere& sphere, double& distance) {
    const Vec3d offset = origin - sphere.center;
    const double halfB = dot3(offset, direction);
    const double c = dot3(offset, offset) - sphere.radius * sphere.radius;
    const double discriminant = halfB * halfB - c;
    if (discriminant <= 0.0) return false;
    const double root = std::sqrt(discriminant);
    double candidate = -halfB - root;
    if (candidate <= 1.0e-5) candidate = -halfB + root;
    if (candidate <= 1.0e-5) return false;
    distance = candidate;
    return true;
}

class CpuSuiteWorkload {
public:
    CpuSuiteWorkload(int id, uint64_t seed) : id_(id), seed_(seed) {
        switch (id_) {
            case 0: prepareVideoFrames(); break;
            case 1: prepareRouteNetwork(); break;
            case 2: prepareAes256(); break;
            case 3: prepareRayScene(); break;
            case 4: prepareMolecularSystem(); break;
            case 5: prepareLatticeBoltzmann(); break;
            case 6: prepareTensorEvolution(); break;
            case 7: prepareFiniteElementSystem(); break;
            case 8: prepareNetworkModel(); break;
            case 9: prepareCompressionInput(); break;
            default: break;
        }
    }

    uint64_t runUntil(Clock::time_point end) {
        switch (id_) {
            case 0: return runVideoEncoder(end);
            case 1: return runRouteOptimizer(end);
            case 2: return runAes256(end);
            case 3: return runRayTracer(end);
            case 4: return runMolecularDynamics(end);
            case 5: return runLatticeBoltzmann(end);
            case 6: return runTensorEvolution(end);
            case 7: return runFiniteElementTomography(end);
            case 8: return runDiscreteEventNetwork(end);
            case 9: return runHighRatioCompression(end);
            default: return 0;
        }
    }

private:
    int id_;
    uint64_t seed_;
    static constexpr int kVideoWidth = 320;
    static constexpr int kVideoHeight = 176;
    static constexpr int kVideoFrameCount = 3;
    std::vector<uint8_t> videoReference_;
    std::vector<uint8_t> videoFrames_;

    std::vector<std::vector<RouteEdge>> routeBase_;
    int routeDemand_ = 12;

    static constexpr size_t kAesBytes = 1024U * 1024U;
    std::array<uint8_t, 240> aesRoundKeys_{};
    std::vector<uint8_t> aesPlain_;
    std::vector<uint8_t> aesCipher_;

    static constexpr int kImageWidth = 256;
    static constexpr int kImageHeight = 144;
    std::vector<uint32_t> rayImage_;
    std::vector<RaySphere> spheres_;
    Vec3d lightDirection_;

    static constexpr int kParticleCount = 192;
    static constexpr int kMdStepsPerBatch = 3;
    double boxLength_ = 13.2;
    std::vector<Vec3d> positions_;
    std::vector<Vec3d> velocities_;
    std::vector<Vec3d> forces_;

    // 519.lbm-inspired D3Q19 single-precision fluid solver. The two population
    // fields and precomputed pull-neighbour map keep the timed path focused on
    // lattice updates rather than coordinate arithmetic.
    static constexpr int kLbmX = 36;
    static constexpr int kLbmY = 32;
    static constexpr int kLbmZ = 28;
    static constexpr int kLbmQ = 19;
    std::vector<float> lbmPopA_;
    std::vector<float> lbmPopB_;
    std::vector<uint8_t> lbmObstacles_;
    std::vector<std::array<uint32_t, kLbmQ>> lbmNeighbours_;

    // 507.cactuBSSN-inspired coupled tensor-field evolution. This is an
    // original reduced eight-field finite-difference workload, not BSSN code.
    static constexpr int kTensorX = 30;
    static constexpr int kTensorY = 26;
    static constexpr int kTensorZ = 22;
    static constexpr int kTensorFields = 8;
    std::vector<std::array<uint32_t, 6>> tensorNeighbours_;
    std::array<std::vector<double>, kTensorFields> tensorState_;
    std::array<std::vector<double>, kTensorFields> tensorStage_;
    std::array<std::vector<double>, kTensorFields> tensorDerivative_;

    // 510.parest-inspired synthetic optical-tomography reconstruction using
    // a heterogeneous 3-D sparse finite-element-like diffusion operator.
    static constexpr int kFemX = 30;
    static constexpr int kFemY = 26;
    static constexpr int kFemZ = 22;
    std::vector<std::array<uint32_t, 6>> femNeighbours_;
    std::array<std::vector<double>, 6> femWeights_;
    std::vector<double> femDiagonal_;
    std::array<std::vector<double>, 4> femRightHandSides_;
    std::vector<double> femX_, femR_, femZ_, femP_, femAp_;

    // 520.omnetpp-inspired discrete-event network simulator.
    static constexpr int kNetworkNodes = 64;
    static constexpr int kNetworkDegree = 6;
    struct NetworkEvent {
        uint64_t time = 0;
        uint32_t sequence = 0;
        uint32_t packet = 0;
        uint16_t node = 0;
        uint16_t destination = 0;
        uint8_t hops = 0;
        uint8_t kind = 0;
    };
    std::array<std::array<uint16_t, kNetworkDegree>, kNetworkNodes> networkAdjacency_{};
    std::vector<NetworkEvent> networkHeap_;
    std::array<uint32_t, kNetworkNodes> networkPending_{};
    uint32_t networkSequence_ = 0;
    uint32_t networkScenarioIndex_ = 0;

    // 557.xz-inspired in-memory high-compression workload. The implementation
    // uses portable zlib DEFLATE, not XZ/LZMA or SPEC source/data.
    std::vector<uint8_t> compressionInput_;
    std::vector<uint8_t> compressionOutput_;
    std::vector<uint8_t> compressionDecoded_;

    void prepareVideoFrames() {
        const size_t pixels = static_cast<size_t>(kVideoWidth) * kVideoHeight;
        videoReference_.resize(pixels);
        videoFrames_.resize(pixels * kVideoFrameCount);
        for (int y = 0; y < kVideoHeight; ++y) {
            for (int x = 0; x < kVideoWidth; ++x) {
                const uint64_t pattern =
                    static_cast<uint64_t>(x) * 13U +
                    static_cast<uint64_t>(y) * 29U +
                    static_cast<uint64_t>((x / 16) ^ (y / 16)) * 37U + seed_;
                videoReference_[static_cast<size_t>(y) * kVideoWidth + x] =
                    static_cast<uint8_t>((pattern ^ (pattern >> 7U) ^ (pattern >> 13U)) & 0xffU);
            }
        }
        for (int frame = 0; frame < kVideoFrameCount; ++frame) {
            const int shiftX = (frame % 3) - 1;
            const int shiftY = 1 - (frame % 3);
            for (int y = 0; y < kVideoHeight; ++y) {
                for (int x = 0; x < kVideoWidth; ++x) {
                    const int sourceX = std::max(0, std::min(kVideoWidth - 1, x + shiftX));
                    const int sourceY = std::max(0, std::min(kVideoHeight - 1, y + shiftY));
                    const int base = videoReference_[static_cast<size_t>(sourceY) * kVideoWidth + sourceX];
                    const int noise = static_cast<int>((static_cast<uint64_t>(x * 7 + y * 3 + frame * 19) + seed_) % 7U) - 3;
                    const int value = std::max(0, std::min(255, base + noise));
                    videoFrames_[static_cast<size_t>(frame) * pixels +
                        static_cast<size_t>(y) * kVideoWidth + x] = static_cast<uint8_t>(value);
                }
            }
        }
    }

    static int expGolombLength(int signedLevel) {
        if (signedLevel == 0) return 1;
        const uint32_t magnitude = static_cast<uint32_t>(std::abs(signedLevel));
        const uint32_t code = magnitude * 2U - (signedLevel > 0 ? 1U : 0U);
        uint32_t value = code + 1U;
        int order = 0;
        while (value > 1U) { value >>= 1U; ++order; }
        return order * 2 + 1;
    }

    uint64_t encodeVideoFrame(const uint8_t* frame, uint64_t frameNumber) const {
        constexpr int block = 8;
        constexpr int search = 4;
        const int quantStep = 7 + static_cast<int>((seed_ + frameNumber) % 5U);
        uint64_t codedBits = 0;
        uint64_t checksum = 1469598103934665603ULL;

        for (int by = 0; by < kVideoHeight; by += block) {
            for (int bx = 0; bx < kVideoWidth; bx += block) {
                int bestSad = std::numeric_limits<int>::max();
                int bestDx = 0;
                int bestDy = 0;

                // Exhaustive integer-pel block motion search, a core x264-like
                // encoder stage. Candidate order is fixed for reproducibility.
                for (int dy = -search; dy <= search; ++dy) {
                    const int referenceY = by + dy;
                    if (referenceY < 0 || referenceY + block > kVideoHeight) continue;
                    for (int dx = -search; dx <= search; ++dx) {
                        const int referenceX = bx + dx;
                        if (referenceX < 0 || referenceX + block > kVideoWidth) continue;
                        int sad = 0;
                        for (int y = 0; y < block; ++y) {
                            const size_t currentRow = static_cast<size_t>(by + y) * kVideoWidth + bx;
                            const size_t referenceRow = static_cast<size_t>(referenceY + y) * kVideoWidth + referenceX;
                            for (int x = 0; x < block; ++x) {
                                sad += std::abs(static_cast<int>(frame[currentRow + x]) -
                                                static_cast<int>(videoReference_[referenceRow + x]));
                            }
                        }
                        if (sad < bestSad) {
                            bestSad = sad;
                            bestDx = dx;
                            bestDy = dy;
                        }
                    }
                }

                int residual[8][8]{};
                for (int y = 0; y < block; ++y) {
                    for (int x = 0; x < block; ++x) {
                        const int current = frame[static_cast<size_t>(by + y) * kVideoWidth + bx + x];
                        const int reference = videoReference_[
                            static_cast<size_t>(by + bestDy + y) * kVideoWidth + bx + bestDx + x];
                        residual[y][x] = current - reference;
                    }
                }

                // Four 4x4 integer Hadamard transforms approximate the integer
                // transform/quantization stage used by block video codecs.
                for (int qy = 0; qy < 8; qy += 4) {
                    for (int qx = 0; qx < 8; qx += 4) {
                        int temporary[4][4]{};
                        for (int y = 0; y < 4; ++y) {
                            const int a = residual[qy + y][qx + 0];
                            const int b = residual[qy + y][qx + 1];
                            const int c = residual[qy + y][qx + 2];
                            const int d = residual[qy + y][qx + 3];
                            temporary[y][0] = a + b + c + d;
                            temporary[y][1] = a - b + c - d;
                            temporary[y][2] = a + b - c - d;
                            temporary[y][3] = a - b - c + d;
                        }
                        for (int x = 0; x < 4; ++x) {
                            const int a = temporary[0][x];
                            const int b = temporary[1][x];
                            const int c = temporary[2][x];
                            const int d = temporary[3][x];
                            const int transformed[4] = {
                                a + b + c + d, a - b + c - d,
                                a + b - c - d, a - b - c + d
                            };
                            for (int y = 0; y < 4; ++y) {
                                const int level = transformed[y] / quantStep;
                                codedBits += static_cast<uint64_t>(expGolombLength(level));
                                checksum ^= static_cast<uint32_t>(level);
                                checksum *= 1099511628211ULL;
                            }
                        }
                    }
                }
                checksum ^= static_cast<uint32_t>((bestDx + 8) | ((bestDy + 8) << 4));
                checksum *= 1099511628211ULL;
                codedBits += 8U + static_cast<uint64_t>(std::abs(bestDx) + std::abs(bestDy));
            }
        }
        return checksum ^ (codedBits << 1U) ^ frameNumber;
    }

    uint64_t runVideoEncoder(Clock::time_point end) {
        const size_t pixels = static_cast<size_t>(kVideoWidth) * kVideoHeight;
        uint64_t encodedPixels = 0;
        uint64_t frameNumber = 0;
        while (Clock::now() < end) {
            for (int frame = 0; frame < kVideoFrameCount; ++frame) {
                const uint8_t* source = videoFrames_.data() + static_cast<size_t>(frame) * pixels;
                g_sink.fetch_xor(encodeVideoFrame(source, frameNumber++), std::memory_order_relaxed);
                encodedPixels += pixels;
            }
        }
        return encodedPixels;
    }

    void addRouteEdge(int from, int to, int capacity, int cost) {
        RouteEdge forward{to, static_cast<int>(routeBase_[static_cast<size_t>(to)].size()), capacity, cost};
        RouteEdge reverse{from, static_cast<int>(routeBase_[static_cast<size_t>(from)].size()), 0, -cost};
        routeBase_[static_cast<size_t>(from)].push_back(forward);
        routeBase_[static_cast<size_t>(to)].push_back(reverse);
    }

    void prepareRouteNetwork() {
        constexpr int nodes = 160;
        routeBase_.resize(nodes);
        for (int from = 0; from < nodes - 1; ++from) {
            const int baseCost = 2 + static_cast<int>((static_cast<uint64_t>(from) * 29U + seed_) % 23U);
            addRouteEdge(from, from + 1, 24, baseCost);
            for (int hop = 2; hop <= 12 && from + hop < nodes; ++hop) {
                const uint64_t mix = static_cast<uint64_t>(from + 1) * 0x9E3779B185EBCA87ULL +
                                     static_cast<uint64_t>(hop) * 0xC2B2AE3D27D4EB4FULL + seed_;
                if ((mix % 5U) == 0U) {
                    const int capacity = 1 + static_cast<int>((mix >> 9U) % 8U);
                    const int cost = 1 + static_cast<int>((mix >> 17U) % 37U);
                    addRouteEdge(from, from + hop, capacity, cost);
                }
            }
        }
        // A small number of cross-links make route choices data-dependent.
        for (int from = 3; from < nodes - 4; from += 7) {
            const int to = std::min(nodes - 1, from + 3 + static_cast<int>((from + seed_) % 9U));
            addRouteEdge(from, to, 2 + static_cast<int>((from + seed_) % 5U),
                         3 + static_cast<int>((from * 7U + seed_) % 31U));
        }
    }

    uint64_t solveMinCostFlow() const {
        auto graph = routeBase_;
        const int nodes = static_cast<int>(graph.size());
        const int source = 0;
        const int sink = nodes - 1;
        const long long infinity = std::numeric_limits<long long>::max() / 4;
        std::vector<long long> potential(static_cast<size_t>(nodes), 0);
        std::vector<long long> distance(static_cast<size_t>(nodes));
        std::vector<int> previousNode(static_cast<size_t>(nodes));
        std::vector<int> previousEdge(static_cast<size_t>(nodes));
        int flow = 0;
        long long totalCost = 0;

        using QueueItem = std::pair<long long, int>;
        while (flow < routeDemand_) {
            std::fill(distance.begin(), distance.end(), infinity);
            distance[static_cast<size_t>(source)] = 0;
            std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> queue;
            queue.push({0, source});
            while (!queue.empty()) {
                const auto [dist, node] = queue.top();
                queue.pop();
                if (dist != distance[static_cast<size_t>(node)]) continue;
                const auto& edges = graph[static_cast<size_t>(node)];
                for (size_t edgeIndex = 0; edgeIndex < edges.size(); ++edgeIndex) {
                    const RouteEdge& edge = edges[edgeIndex];
                    if (edge.capacity <= 0) continue;
                    const long long next = dist + edge.cost +
                        potential[static_cast<size_t>(node)] - potential[static_cast<size_t>(edge.to)];
                    if (next < distance[static_cast<size_t>(edge.to)]) {
                        distance[static_cast<size_t>(edge.to)] = next;
                        previousNode[static_cast<size_t>(edge.to)] = node;
                        previousEdge[static_cast<size_t>(edge.to)] = static_cast<int>(edgeIndex);
                        queue.push({next, edge.to});
                    }
                }
            }
            if (distance[static_cast<size_t>(sink)] == infinity) break;
            for (int node = 0; node < nodes; ++node)
                if (distance[static_cast<size_t>(node)] < infinity)
                    potential[static_cast<size_t>(node)] += distance[static_cast<size_t>(node)];

            int augment = routeDemand_ - flow;
            for (int node = sink; node != source; node = previousNode[static_cast<size_t>(node)]) {
                const RouteEdge& edge = graph[static_cast<size_t>(previousNode[static_cast<size_t>(node)])]
                    [static_cast<size_t>(previousEdge[static_cast<size_t>(node)])];
                augment = std::min(augment, edge.capacity);
            }
            for (int node = sink; node != source; node = previousNode[static_cast<size_t>(node)]) {
                RouteEdge& edge = graph[static_cast<size_t>(previousNode[static_cast<size_t>(node)])]
                    [static_cast<size_t>(previousEdge[static_cast<size_t>(node)])];
                edge.capacity -= augment;
                graph[static_cast<size_t>(node)][static_cast<size_t>(edge.reverse)].capacity += augment;
                totalCost += static_cast<long long>(augment) * edge.cost;
            }
            flow += augment;
        }
        if (flow != routeDemand_) return 0;
        const uint64_t signature = static_cast<uint64_t>(totalCost) ^
            (static_cast<uint64_t>(flow) << 48U) ^ static_cast<uint64_t>(nodes);
        return signature == 0 ? 1 : signature;
    }

    uint64_t runRouteOptimizer(Clock::time_point end) {
        uint64_t solved = 0;
        while (Clock::now() < end) {
            const uint64_t result = solveMinCostFlow();
            if (result == 0) break;
            g_sink.fetch_xor(result, std::memory_order_relaxed);
            ++solved;
        }
        return solved;
    }

    void prepareAes256() {
        std::array<uint8_t, 32> key{};
        for (size_t i = 0; i < key.size(); ++i)
            key[i] = static_cast<uint8_t>((seed_ >> ((i % 8U) * 8U)) + i * 31U + 0x5bU);
        aes256_expand_key(key.data(), aesRoundKeys_.data());
        aesPlain_.resize(kAesBytes);
        aesCipher_.resize(kAesBytes);
        for (size_t i = 0; i < aesPlain_.size(); ++i)
            aesPlain_[i] = static_cast<uint8_t>((i * 197U + (i >> 5U) + seed_ * 3U) & 0xffU);
    }

    uint64_t runAes256(Clock::time_point end) {
        uint64_t encryptedBytes = 0;
        std::array<uint8_t, 16> counter{};
        std::array<uint8_t, 16> stream{};
        while (Clock::now() < end) {
            for (size_t block = 0; block < kAesBytes / 16U; ++block) {
                uint64_t value = static_cast<uint64_t>(block) + seed_ +
                    encryptedBytes / static_cast<uint64_t>(kAesBytes);
                for (int i = 15; i >= 8; --i) {
                    counter[static_cast<size_t>(i)] = static_cast<uint8_t>(value);
                    value >>= 8U;
                }
                for (int i = 0; i < 8; ++i)
                    counter[static_cast<size_t>(i)] = static_cast<uint8_t>(seed_ >> ((i % 8) * 8));
                aes256_encrypt_block(counter.data(), stream.data(), aesRoundKeys_.data());
                const size_t offset = block * 16U;
                for (size_t j = 0; j < 16; ++j)
                    aesCipher_[offset + j] = aesPlain_[offset + j] ^ stream[j];
            }
            uint64_t checksum = 1469598103934665603ULL;
            for (uint8_t byte : aesCipher_) {
                checksum ^= byte;
                checksum *= 1099511628211ULL;
            }
            g_sink.fetch_xor(checksum, std::memory_order_relaxed);
            encryptedBytes += kAesBytes;
        }
        return encryptedBytes;
    }

    void prepareRayScene() {
        spheres_ = {
            {{-3.2, -0.5, 5.5}, 1.35, {0.82, 0.18, 0.14}, 0.10},
            {{-0.8,  0.2, 6.8}, 1.55, {0.12, 0.58, 0.82}, 0.35},
            {{ 2.2, -0.6, 5.9}, 1.20, {0.86, 0.68, 0.16}, 0.18},
            {{ 4.0,  0.1, 8.6}, 1.05, {0.24, 0.78, 0.35}, 0.12},
            {{-4.1,  1.4, 9.4}, 1.20, {0.72, 0.34, 0.76}, 0.25},
            {{ 0.7, -2.0, 10.5}, 1.35, {0.75, 0.75, 0.80}, 0.55},
            {{-1.6,  2.1, 11.4}, 1.10, {0.90, 0.38, 0.12}, 0.16},
            {{ 3.2,  1.9, 12.2}, 1.35, {0.16, 0.56, 0.72}, 0.28},
            {{-5.0, -1.5, 13.0}, 1.05, {0.72, 0.72, 0.25}, 0.20},
            {{ 5.4, -1.0, 14.0}, 1.25, {0.35, 0.72, 0.46}, 0.22},
            {{-2.6, -2.1, 15.0}, 1.35, {0.50, 0.48, 0.86}, 0.42},
            {{ 1.4,  2.5, 15.8}, 1.45, {0.88, 0.58, 0.34}, 0.12}
        };
        lightDirection_ = normalize3({-0.55, 0.78, -0.30});
        rayImage_.resize(static_cast<size_t>(kImageWidth) * kImageHeight);
    }

    Vec3d traceRay(const Vec3d& origin, const Vec3d& direction, int depth) const {
        double nearest = std::numeric_limits<double>::max();
        int hit = -1;
        for (size_t index = 0; index < spheres_.size(); ++index) {
            double distance = 0.0;
            if (intersect_sphere(origin, direction, spheres_[index], distance) && distance < nearest) {
                nearest = distance;
                hit = static_cast<int>(index);
            }
        }
        if (hit < 0) {
            const double t = 0.5 * (direction.y + 1.0);
            return Vec3d{0.10, 0.13, 0.20} * (1.0 - t) + Vec3d{0.42, 0.60, 0.82} * t;
        }

        const RaySphere& sphere = spheres_[static_cast<size_t>(hit)];
        const Vec3d point = origin + direction * nearest;
        const Vec3d normal = normalize3(point - sphere.center);
        const Vec3d shadowOrigin = point + normal * 0.002;
        bool shadowed = false;
        for (size_t index = 0; index < spheres_.size(); ++index) {
            if (static_cast<int>(index) == hit) continue;
            double distance = 0.0;
            if (intersect_sphere(shadowOrigin, lightDirection_, spheres_[index], distance)) {
                shadowed = true;
                break;
            }
        }
        const double diffuse = shadowed ? 0.0 : std::max(0.0, dot3(normal, lightDirection_));
        const double illumination = 0.12 + 0.88 * diffuse;
        Vec3d color = sphere.albedo * illumination;
        if (depth < 1 && sphere.reflectivity > 0.05) {
            const double projection = dot3(direction, normal);
            const Vec3d reflected = normalize3(direction - normal * (2.0 * projection));
            const Vec3d reflectedColor = traceRay(point + normal * 0.003, reflected, depth + 1);
            color = color * (1.0 - sphere.reflectivity) + reflectedColor * sphere.reflectivity;
        }
        return color;
    }

    uint64_t runRayTracer(Clock::time_point end) {
        uint64_t renderedPixels = 0;
        const Vec3d camera{0.0, 0.0, -12.0};
        const double aspect = static_cast<double>(kImageWidth) / kImageHeight;
        while (Clock::now() < end) {
            for (int y = 0; y < kImageHeight; ++y) {
                for (int x = 0; x < kImageWidth; ++x) {
                    const double sx = (2.0 * (static_cast<double>(x) + 0.5) / kImageWidth - 1.0) * aspect;
                    const double sy = 1.0 - 2.0 * (static_cast<double>(y) + 0.5) / kImageHeight;
                    const Vec3d direction = normalize3({sx, sy, 1.65});
                    const Vec3d color = traceRay(camera, direction, 0);
                    const auto channel = [](double value) -> uint32_t {
                        return static_cast<uint32_t>(std::max(0.0, std::min(255.0, value * 255.0 + 0.5)));
                    };
                    rayImage_[static_cast<size_t>(y) * kImageWidth + x] =
                        (channel(color.x) << 16U) | (channel(color.y) << 8U) | channel(color.z);
                }
            }
            uint64_t checksum = 1469598103934665603ULL;
            for (uint32_t pixel : rayImage_) {
                checksum ^= pixel;
                checksum *= 1099511628211ULL;
            }
            g_sink.fetch_xor(checksum, std::memory_order_relaxed);
            renderedPixels += static_cast<uint64_t>(kImageWidth) * kImageHeight;
        }
        return renderedPixels;
    }

    void prepareMolecularSystem() {
        positions_.resize(kParticleCount);
        velocities_.resize(kParticleCount);
        forces_.resize(kParticleCount);
        constexpr int side = 6;
        const double spacing = 2.15;
        for (int i = 0; i < kParticleCount; ++i) {
            const int gx = i % side;
            const int gy = (i / side) % side;
            const int gz = i / (side * side);
            const uint64_t mix = static_cast<uint64_t>(i + 1) * 0x9E3779B185EBCA87ULL + seed_;
            const double jx = static_cast<double>((mix >> 8U) & 0xffU) / 255.0;
            const double jy = static_cast<double>((mix >> 16U) & 0xffU) / 255.0;
            const double jz = static_cast<double>((mix >> 24U) & 0xffU) / 255.0;
            positions_[static_cast<size_t>(i)] = {
                (gx + 0.18 + jx * 0.18) * spacing,
                (gy + 0.18 + jy * 0.18) * spacing,
                (gz + 0.18 + jz * 0.18) * spacing
            };
            velocities_[static_cast<size_t>(i)] = {
                (jx - 0.5) * 0.02, (jy - 0.5) * 0.02, (jz - 0.5) * 0.02
            };
        }
    }

    uint64_t runMolecularDynamics(Clock::time_point end) {
        const double cutoffSquared = 6.25;
        const double dt = 0.00015;
        const uint64_t pairCount = static_cast<uint64_t>(kParticleCount) *
                                   static_cast<uint64_t>(kParticleCount - 1) / 2ULL;
        uint64_t interactions = 0;
        while (Clock::now() < end) {
            double energyAccumulator = 0.0;
            for (int step = 0; step < kMdStepsPerBatch; ++step) {
                std::fill(forces_.begin(), forces_.end(), Vec3d{});
                for (int i = 0; i < kParticleCount; ++i) {
                    for (int j = i + 1; j < kParticleCount; ++j) {
                        Vec3d delta = positions_[static_cast<size_t>(i)] -
                                      positions_[static_cast<size_t>(j)];
                        if (delta.x > boxLength_ * 0.5) delta.x -= boxLength_;
                        if (delta.x < -boxLength_ * 0.5) delta.x += boxLength_;
                        if (delta.y > boxLength_ * 0.5) delta.y -= boxLength_;
                        if (delta.y < -boxLength_ * 0.5) delta.y += boxLength_;
                        if (delta.z > boxLength_ * 0.5) delta.z -= boxLength_;
                        if (delta.z < -boxLength_ * 0.5) delta.z += boxLength_;
                        const double r2 = dot3(delta, delta);
                        if (r2 > 0.16 && r2 < cutoffSquared) {
                            const double invR2 = 1.0 / r2;
                            const double invR6 = invR2 * invR2 * invR2;
                            const double scalar = 24.0 * invR2 * invR6 * (2.0 * invR6 - 1.0);
                            const Vec3d force = delta * scalar;
                            forces_[static_cast<size_t>(i)] += force;
                            forces_[static_cast<size_t>(j)] -= force;
                            energyAccumulator += 4.0 * invR6 * (invR6 - 1.0);
                        }
                    }
                }
                for (int i = 0; i < kParticleCount; ++i) {
                    const size_t index = static_cast<size_t>(i);
                    velocities_[index] += forces_[index] * dt;
                    positions_[index] += velocities_[index] * dt;
                    auto wrap = [this](double value) {
                        while (value < 0.0) value += boxLength_;
                        while (value >= boxLength_) value -= boxLength_;
                        return value;
                    };
                    positions_[index].x = wrap(positions_[index].x);
                    positions_[index].y = wrap(positions_[index].y);
                    positions_[index].z = wrap(positions_[index].z);
                }
                interactions += pairCount;
            }
            const double stateValue = energyAccumulator + positions_[0].x + velocities_[17].y;
            uint64_t stateBits = 0;
            std::memcpy(&stateBits, &stateValue, sizeof(stateBits));
            g_sink.fetch_xor(stateBits, std::memory_order_relaxed);
        }
        return interactions;
    }

    void prepareLatticeBoltzmann() {
        constexpr size_t cells = static_cast<size_t>(kLbmX) * kLbmY * kLbmZ;
        lbmPopA_.resize(cells * kLbmQ);
        lbmPopB_.resize(cells * kLbmQ);
        lbmObstacles_.resize(cells);
        lbmNeighbours_.resize(cells);
        static constexpr int cx[kLbmQ] = {0, 1,-1, 0, 0, 0, 0, 1,-1, 1,-1, 1,-1, 1,-1, 0, 0, 0, 0};
        static constexpr int cy[kLbmQ] = {0, 0, 0, 1,-1, 0, 0, 1,-1,-1, 1, 0, 0, 0, 0, 1,-1, 1,-1};
        static constexpr int cz[kLbmQ] = {0, 0, 0, 0, 0, 1,-1, 0, 0, 0, 0, 1,-1,-1, 1, 1,-1,-1, 1};
        static constexpr int opposite[kLbmQ] = {0,2,1,4,3,6,5,8,7,10,9,14,13,12,11,18,17,16,15};
        static constexpr float weights[kLbmQ] = {
            1.0f/3.0f,
            1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,
            1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,
            1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,
            1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,1.0f/36.0f
        };
        (void)opposite;
        for (int z = 0; z < kLbmZ; ++z) {
            for (int y = 0; y < kLbmY; ++y) {
                for (int x = 0; x < kLbmX; ++x) {
                    const size_t cell = (static_cast<size_t>(z) * kLbmY + y) * kLbmX + x;
                    const uint64_t mixed = (static_cast<uint64_t>(cell + 1) * 0x9E3779B185EBCA87ULL) ^ seed_;
                    const float density = 1.0f + static_cast<float>((mixed >> 11U) & 1023U) * (0.00008f / 1023.0f);
                    const float ux = 0.025f + static_cast<float>((mixed >> 23U) & 255U) * (0.004f / 255.0f);
                    const float uy = static_cast<float>((mixed >> 31U) & 255U) * (0.002f / 255.0f) - 0.001f;
                    const float uz = static_cast<float>((mixed >> 39U) & 255U) * (0.002f / 255.0f) - 0.001f;
                    const float u2 = ux * ux + uy * uy + uz * uz;
                    lbmObstacles_[cell] = static_cast<uint8_t>(((x * 13 + y * 7 + z * 11 + static_cast<int>(seed_)) % 67) == 0);
                    for (int q = 0; q < kLbmQ; ++q) {
                        int sx = (x - cx[q] + kLbmX) % kLbmX;
                        int sy = (y - cy[q] + kLbmY) % kLbmY;
                        int sz = (z - cz[q] + kLbmZ) % kLbmZ;
                        const uint32_t source = static_cast<uint32_t>(
                            (static_cast<size_t>(sz) * kLbmY + sy) * kLbmX + sx);
                        lbmNeighbours_[cell][static_cast<size_t>(q)] = source;
                        const float cu = static_cast<float>(cx[q]) * ux +
                                         static_cast<float>(cy[q]) * uy +
                                         static_cast<float>(cz[q]) * uz;
                        const float equilibrium = weights[q] * density *
                            (1.0f + 3.0f * cu + 4.5f * cu * cu - 1.5f * u2);
                        lbmPopA_[cell * kLbmQ + static_cast<size_t>(q)] = equilibrium;
                        lbmPopB_[cell * kLbmQ + static_cast<size_t>(q)] = 0.0f;
                    }
                }
            }
        }
    }

    uint64_t runLatticeBoltzmann(Clock::time_point end) {
        static constexpr int cx[kLbmQ] = {0, 1,-1, 0, 0, 0, 0, 1,-1, 1,-1, 1,-1, 1,-1, 0, 0, 0, 0};
        static constexpr int cy[kLbmQ] = {0, 0, 0, 1,-1, 0, 0, 1,-1,-1, 1, 0, 0, 0, 0, 1,-1, 1,-1};
        static constexpr int cz[kLbmQ] = {0, 0, 0, 0, 0, 1,-1, 0, 0, 0, 0, 1,-1,-1, 1, 1,-1,-1, 1};
        static constexpr int opposite[kLbmQ] = {0,2,1,4,3,6,5,8,7,10,9,14,13,12,11,18,17,16,15};
        static constexpr float weights[kLbmQ] = {
            1.0f/3.0f,
            1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,1.0f/18.0f,
            1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,
            1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,
            1.0f/36.0f,1.0f/36.0f,1.0f/36.0f,1.0f/36.0f
        };
        constexpr float omega = 1.12f;
        constexpr size_t cells = static_cast<size_t>(kLbmX) * kLbmY * kLbmZ;
        uint64_t cellUpdates = 0;
        while (Clock::now() < end) {
            const std::vector<float>& source = lbmPopA_;
            std::vector<float>& destination = lbmPopB_;
            for (size_t cell = 0; cell < cells; ++cell) {
                const size_t base = cell * kLbmQ;
                if (lbmObstacles_[cell]) {
                    for (int q = 0; q < kLbmQ; ++q)
                        destination[base + static_cast<size_t>(q)] =
                            source[base + static_cast<size_t>(opposite[q])];
                    continue;
                }
                float incoming[kLbmQ];
                float rho = 0.0f, mx = 0.0f, my = 0.0f, mz = 0.0f;
                for (int q = 0; q < kLbmQ; ++q) {
                    const size_t upstreamCell = static_cast<size_t>(
                        lbmNeighbours_[cell][static_cast<size_t>(q)]);
                    // Pull streaming from a solid upstream cell reflects the
                    // population locally into the opposite direction. Merely
                    // bouncing populations when the destination itself is a
                    // solid node would allow fluid to stream through obstacles.
                    const float value = lbmObstacles_[upstreamCell]
                        ? source[base + static_cast<size_t>(opposite[q])]
                        : source[upstreamCell * kLbmQ + static_cast<size_t>(q)];
                    incoming[q] = value;
                    rho += value;
                    mx += value * static_cast<float>(cx[q]);
                    my += value * static_cast<float>(cy[q]);
                    mz += value * static_cast<float>(cz[q]);
                }
                const float invRho = 1.0f / std::max(rho, 1.0e-12f);
                const float ux = mx * invRho;
                const float uy = my * invRho;
                const float uz = mz * invRho;
                const float u2 = ux * ux + uy * uy + uz * uz;
                for (int q = 0; q < kLbmQ; ++q) {
                    const float cu = static_cast<float>(cx[q]) * ux +
                                     static_cast<float>(cy[q]) * uy +
                                     static_cast<float>(cz[q]) * uz;
                    const float equilibrium = weights[q] * rho *
                        (1.0f + 3.0f * cu + 4.5f * cu * cu - 1.5f * u2);
                    destination[base + static_cast<size_t>(q)] =
                        incoming[q] - omega * (incoming[q] - equilibrium);
                }
            }
            lbmPopA_.swap(lbmPopB_);
            uint64_t checksum = 1469598103934665603ULL;
            for (size_t i = 0; i < lbmPopA_.size(); i += 4093U) {
                uint32_t bits = 0;
                std::memcpy(&bits, &lbmPopA_[i], sizeof(bits));
                checksum ^= bits;
                checksum *= 1099511628211ULL;
            }
            g_sink.fetch_xor(checksum, std::memory_order_relaxed);
            cellUpdates += cells;
        }
        return cellUpdates;
    }

    void prepareTensorEvolution() {
        constexpr size_t cells = static_cast<size_t>(kTensorX) * kTensorY * kTensorZ;
        tensorNeighbours_.resize(cells);
        for (auto& field : tensorState_) field.resize(cells);
        for (auto& field : tensorStage_) field.resize(cells);
        for (auto& field : tensorDerivative_) field.resize(cells);
        for (int z = 0; z < kTensorZ; ++z) {
            for (int y = 0; y < kTensorY; ++y) {
                for (int x = 0; x < kTensorX; ++x) {
                    const size_t i = (static_cast<size_t>(z) * kTensorY + y) * kTensorX + x;
                    const int xm = (x + kTensorX - 1) % kTensorX;
                    const int xp = (x + 1) % kTensorX;
                    const int ym = (y + kTensorY - 1) % kTensorY;
                    const int yp = (y + 1) % kTensorY;
                    const int zm = (z + kTensorZ - 1) % kTensorZ;
                    const int zp = (z + 1) % kTensorZ;
                    tensorNeighbours_[i] = {
                        static_cast<uint32_t>((static_cast<size_t>(z) * kTensorY + y) * kTensorX + xm),
                        static_cast<uint32_t>((static_cast<size_t>(z) * kTensorY + y) * kTensorX + xp),
                        static_cast<uint32_t>((static_cast<size_t>(z) * kTensorY + ym) * kTensorX + x),
                        static_cast<uint32_t>((static_cast<size_t>(z) * kTensorY + yp) * kTensorX + x),
                        static_cast<uint32_t>((static_cast<size_t>(zm) * kTensorY + y) * kTensorX + x),
                        static_cast<uint32_t>((static_cast<size_t>(zp) * kTensorY + y) * kTensorX + x)
                    };
                    const double px = static_cast<double>(x) / kTensorX;
                    const double py = static_cast<double>(y) / kTensorY;
                    const double pz = static_cast<double>(z) / kTensorZ;
                    for (int f = 0; f < kTensorFields; ++f) {
                        const double phase = (f + 1) * (px * 6.283185307179586 +
                            py * 3.141592653589793 + pz * 4.1887902047863905);
                        const double envelope = 0.006 + 0.001 * ((f * 7 + x + y * 3 + z * 5) % 9);
                        tensorState_[static_cast<size_t>(f)][i] = envelope * std::sin(phase);
                    }
                }
            }
        }
    }

    void computeTensorDerivatives(
        const std::array<std::vector<double>, kTensorFields>& state,
        std::array<std::vector<double>, kTensorFields>& derivative) const {
        static constexpr double diffusion[kTensorFields] = {0.11,0.09,0.13,0.08,0.12,0.10,0.075,0.095};
        static constexpr double coupling[kTensorFields] = {0.025,0.021,0.019,0.023,0.017,0.022,0.018,0.020};
        static constexpr double damping[kTensorFields] = {0.010,0.013,0.009,0.012,0.008,0.011,0.014,0.010};
        constexpr size_t cells = static_cast<size_t>(kTensorX) * kTensorY * kTensorZ;
        for (int f = 0; f < kTensorFields; ++f) {
            const int next = (f + 1) % kTensorFields;
            const int previous = (f + kTensorFields - 1) % kTensorFields;
            const auto& field = state[static_cast<size_t>(f)];
            const auto& nextField = state[static_cast<size_t>(next)];
            const auto& previousField = state[static_cast<size_t>(previous)];
            auto& out = derivative[static_cast<size_t>(f)];
            for (size_t i = 0; i < cells; ++i) {
                const auto& n = tensorNeighbours_[i];
                const double center = field[i];
                const double lap = field[n[0]] + field[n[1]] + field[n[2]] +
                    field[n[3]] + field[n[4]] + field[n[5]] - 6.0 * center;
                const double couplingTerm = nextField[i] - previousField[i];
                const double nonlinear = center * nextField[i] -
                                         previousField[i] * previousField[i];
                out[i] = diffusion[f] * lap + coupling[f] * couplingTerm +
                         0.004 * nonlinear - damping[f] * center;
            }
        }
    }

    uint64_t runTensorEvolution(Clock::time_point end) {
        constexpr size_t cells = static_cast<size_t>(kTensorX) * kTensorY * kTensorZ;
        constexpr double dt = 0.0015;
        uint64_t fieldCellUpdates = 0;
        while (Clock::now() < end) {
            computeTensorDerivatives(tensorState_, tensorDerivative_);
            for (int f = 0; f < kTensorFields; ++f) {
                const auto& state = tensorState_[static_cast<size_t>(f)];
                const auto& derivative = tensorDerivative_[static_cast<size_t>(f)];
                auto& stage = tensorStage_[static_cast<size_t>(f)];
                for (size_t i = 0; i < cells; ++i)
                    stage[i] = state[i] + dt * derivative[i];
            }
            computeTensorDerivatives(tensorStage_, tensorDerivative_);
            for (int f = 0; f < kTensorFields; ++f) {
                auto& state = tensorState_[static_cast<size_t>(f)];
                const auto& stage = tensorStage_[static_cast<size_t>(f)];
                const auto& derivative = tensorDerivative_[static_cast<size_t>(f)];
                for (size_t i = 0; i < cells; ++i)
                    state[i] = 0.5 * (state[i] + stage[i] + dt * derivative[i]);
            }
            uint64_t checksum = 1469598103934665603ULL;
            for (int f = 0; f < kTensorFields; ++f) {
                const auto& field = tensorState_[static_cast<size_t>(f)];
                for (size_t i = static_cast<size_t>(f * 97); i < cells; i += 2053U) {
                    uint64_t bits = 0;
                    std::memcpy(&bits, &field[i], sizeof(bits));
                    checksum ^= bits;
                    checksum *= 1099511628211ULL;
                }
            }
            g_sink.fetch_xor(checksum, std::memory_order_relaxed);
            fieldCellUpdates += cells * kTensorFields;
        }
        return fieldCellUpdates;
    }

    void prepareFiniteElementSystem() {
        constexpr size_t cells = static_cast<size_t>(kFemX) * kFemY * kFemZ;
        femNeighbours_.resize(cells);
        for (auto& weights : femWeights_) weights.assign(cells, 0.0);
        femDiagonal_.resize(cells);
        for (auto& rhs : femRightHandSides_) rhs.resize(cells);
        femX_.resize(cells); femR_.resize(cells); femZ_.resize(cells);
        femP_.resize(cells); femAp_.resize(cells);
        const uint32_t invalid = std::numeric_limits<uint32_t>::max();
        for (int z = 0; z < kFemZ; ++z) {
            for (int y = 0; y < kFemY; ++y) {
                for (int x = 0; x < kFemX; ++x) {
                    const size_t i = (static_cast<size_t>(z) * kFemY + y) * kFemX + x;
                    const uint32_t xm = x > 0 ? static_cast<uint32_t>(i - 1) : invalid;
                    const uint32_t xp = x + 1 < kFemX ? static_cast<uint32_t>(i + 1) : invalid;
                    const uint32_t ym = y > 0 ? static_cast<uint32_t>(i - kFemX) : invalid;
                    const uint32_t yp = y + 1 < kFemY ? static_cast<uint32_t>(i + kFemX) : invalid;
                    const uint32_t zm = z > 0 ? static_cast<uint32_t>(i - kFemX * kFemY) : invalid;
                    const uint32_t zp = z + 1 < kFemZ ? static_cast<uint32_t>(i + kFemX * kFemY) : invalid;
                    femNeighbours_[i] = {xm,xp,ym,yp,zm,zp};
                    const uint32_t neighbours[6] = {xm,xp,ym,yp,zm,zp};
                    double sum = 0.18 + 0.02 * static_cast<double>((i * 13U + seed_) % 17U) / 17.0;
                    for (int d = 0; d < 6; ++d) {
                        if (neighbours[d] == invalid) continue;
                        const uint64_t lo = std::min<uint64_t>(i, neighbours[d]);
                        const uint64_t hi = std::max<uint64_t>(i, neighbours[d]);
                        const double w = 0.55 + 0.12 * static_cast<double>((lo * 19U + hi * 23U + seed_) % 997U) / 997.0;
                        femWeights_[static_cast<size_t>(d)][i] = w;
                        sum += w;
                    }
                    femDiagonal_[i] = sum;
                    const double nx = (static_cast<double>(x) - (kFemX - 1) * 0.5) / kFemX;
                    const double ny = (static_cast<double>(y) - (kFemY - 1) * 0.5) / kFemY;
                    const double nz = (static_cast<double>(z) - (kFemZ - 1) * 0.5) / kFemZ;
                    for (int source = 0; source < 4; ++source) {
                        const double sx = nx - (source - 1.5) * 0.19;
                        const double sy = ny + (source % 2 == 0 ? 0.13 : -0.13);
                        const double sz = nz - (source < 2 ? 0.11 : -0.11);
                        const double gaussian = std::exp(-38.0 * (sx*sx + sy*sy + sz*sz));
                        const double modulation = 0.88 + 0.12 * std::sin((x + 1.0) * (source + 1.0) * 0.17 + y * 0.09);
                        femRightHandSides_[static_cast<size_t>(source)][i] = 0.015 + gaussian * modulation;
                    }
                }
            }
        }
    }

    void applyFiniteElementOperator(const std::vector<double>& input, std::vector<double>& output) const {
        constexpr size_t cells = static_cast<size_t>(kFemX) * kFemY * kFemZ;
        for (size_t i = 0; i < cells; ++i) {
            double value = femDiagonal_[i] * input[i];
            for (int d = 0; d < 6; ++d) {
                const uint32_t neighbour = femNeighbours_[i][static_cast<size_t>(d)];
                if (neighbour != std::numeric_limits<uint32_t>::max())
                    value -= femWeights_[static_cast<size_t>(d)][i] * input[neighbour];
            }
            output[i] = value;
        }
    }

    static double finiteElementDot(const std::vector<double>& a, const std::vector<double>& b) {
        double sum = 0.0;
        for (size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
        return sum;
    }

    uint64_t solveFiniteElementSource(int sourceIndex) {
        constexpr size_t cells = static_cast<size_t>(kFemX) * kFemY * kFemZ;
        constexpr int iterations = 42;
        const auto& rhs = femRightHandSides_[static_cast<size_t>(sourceIndex)];
        std::fill(femX_.begin(), femX_.end(), 0.0);
        femR_ = rhs;
        for (size_t i = 0; i < cells; ++i) femZ_[i] = femR_[i] / femDiagonal_[i];
        femP_ = femZ_;
        double rz = finiteElementDot(femR_, femZ_);
        int performed = 0;
        for (int iteration = 0; iteration < iterations; ++iteration) {
            applyFiniteElementOperator(femP_, femAp_);
            const double denominator = finiteElementDot(femP_, femAp_);
            if (!std::isfinite(denominator) || denominator <= 1.0e-30 ||
                !std::isfinite(rz) || std::abs(rz) <= 1.0e-30) break;
            const double alpha = rz / denominator;
            for (size_t i = 0; i < cells; ++i) {
                femX_[i] += alpha * femP_[i];
                femR_[i] -= alpha * femAp_[i];
                femZ_[i] = femR_[i] / femDiagonal_[i];
            }
            const double nextRz = finiteElementDot(femR_, femZ_);
            const double beta = nextRz / rz;
            for (size_t i = 0; i < cells; ++i) femP_[i] = femZ_[i] + beta * femP_[i];
            rz = nextRz;
            performed++;
        }
        double residual = 0.0;
        for (double value : femR_) residual += value * value;
        const double residualNorm = std::sqrt(residual);
        uint64_t checksum = 1469598103934665603ULL;
        for (size_t i = 0; i < cells; i += 127U) {
            uint64_t bits = 0;
            std::memcpy(&bits, &femX_[i], sizeof(bits));
            checksum ^= bits;
            checksum *= 1099511628211ULL;
        }
        uint64_t residualBits = 0;
        std::memcpy(&residualBits, &residualNorm, sizeof(residualBits));
        g_sink.fetch_xor(checksum ^ residualBits, std::memory_order_relaxed);
        return performed > 0 && std::isfinite(residualNorm)
            ? static_cast<uint64_t>(cells) * static_cast<uint64_t>(performed) : 0ULL;
    }

    uint64_t runFiniteElementTomography(Clock::time_point end) {
        uint64_t dofIterations = 0;
        int sourceIndex = 0;
        while (Clock::now() < end) {
            dofIterations += solveFiniteElementSource(sourceIndex);
            sourceIndex = (sourceIndex + 1) % static_cast<int>(femRightHandSides_.size());
        }
        return dofIterations;
    }

    static bool networkEventEarlier(const NetworkEvent& a, const NetworkEvent& b) {
        return a.time < b.time || (a.time == b.time && a.sequence < b.sequence);
    }

    void networkHeapPush(const NetworkEvent& event) {
        networkHeap_.push_back(event);
        size_t child = networkHeap_.size() - 1;
        while (child > 0) {
            const size_t parent = (child - 1) / 2;
            if (!networkEventEarlier(networkHeap_[child], networkHeap_[parent])) break;
            std::swap(networkHeap_[child], networkHeap_[parent]);
            child = parent;
        }
    }

    NetworkEvent networkHeapPop() {
        const NetworkEvent result = networkHeap_.front();
        const NetworkEvent tail = networkHeap_.back();
        networkHeap_.pop_back();
        if (networkHeap_.empty()) return result;
        networkHeap_[0] = tail;
        size_t parent = 0;
        for (;;) {
            const size_t left = parent * 2 + 1;
            const size_t right = left + 1;
            size_t smallest = parent;
            if (left < networkHeap_.size() && networkEventEarlier(networkHeap_[left], networkHeap_[smallest])) smallest = left;
            if (right < networkHeap_.size() && networkEventEarlier(networkHeap_[right], networkHeap_[smallest])) smallest = right;
            if (smallest == parent) break;
            std::swap(networkHeap_[parent], networkHeap_[smallest]);
            parent = smallest;
        }
        return result;
    }

    void prepareNetworkModel() {
        for (int node = 0; node < kNetworkNodes; ++node) {
            networkAdjacency_[static_cast<size_t>(node)] = {
                static_cast<uint16_t>((node + 1) % kNetworkNodes),
                static_cast<uint16_t>((node + kNetworkNodes - 1) % kNetworkNodes),
                static_cast<uint16_t>((node + 8) % kNetworkNodes),
                static_cast<uint16_t>((node + kNetworkNodes - 8) % kNetworkNodes),
                static_cast<uint16_t>((node + 19) % kNetworkNodes),
                static_cast<uint16_t>((node + kNetworkNodes - 19) % kNetworkNodes)
            };
        }
        networkHeap_.reserve(30000);
        resetNetworkScenario();
    }

    void resetNetworkScenario() {
        constexpr uint32_t packetCount = 16000;
        networkHeap_.clear();
        networkPending_.fill(0);
        networkSequence_ = 0;
        uint32_t randomState = static_cast<uint32_t>(seed_) ^ 0xA341316CU ^
            (networkScenarioIndex_ * 0x9E3779B9U);
        auto nextRandom = [&randomState]() -> uint32_t {
            randomState ^= randomState << 13U;
            randomState ^= randomState >> 17U;
            randomState ^= randomState << 5U;
            return randomState;
        };
        for (uint32_t packet = 0; packet < packetCount; ++packet) {
            const uint16_t source = static_cast<uint16_t>(nextRandom() % kNetworkNodes);
            uint16_t destination = static_cast<uint16_t>(nextRandom() % kNetworkNodes);
            if (destination == source)
                destination = static_cast<uint16_t>((destination + 17) % kNetworkNodes);
            NetworkEvent event;
            event.time = static_cast<uint64_t>(packet) * 37U + (nextRandom() % 12000U);
            event.sequence = networkSequence_++;
            event.packet = packet;
            event.node = source;
            event.destination = destination;
            event.hops = 0;
            event.kind = 0;
            networkHeapPush(event);
            ++networkPending_[source];
        }
        ++networkScenarioIndex_;
    }

    bool processNetworkEvent(uint64_t& delivered, uint64_t& totalLatency,
                             uint64_t& checksum) {
        if (networkHeap_.empty()) return false;
        constexpr uint8_t hopLimit = 22;
        const NetworkEvent event = networkHeapPop();
        if (networkPending_[event.node] > 0) --networkPending_[event.node];
        if (event.node == event.destination) {
            ++delivered;
            totalLatency += event.time;
            checksum ^= (static_cast<uint64_t>(event.packet) << 16U) ^ event.time;
            checksum *= 1099511628211ULL;
            return true;
        }
        if (event.hops >= hopLimit) {
            checksum ^= (static_cast<uint64_t>(event.packet) << 32U) | event.hops;
            checksum *= 1099511628211ULL;
            return true;
        }

        const uint32_t noise = event.packet * 2654435761U +
            static_cast<uint32_t>(event.node) * 2246822519U + event.hops * 3266489917U;
        int best = 0;
        uint64_t bestCost = std::numeric_limits<uint64_t>::max();
        for (int edge = 0; edge < kNetworkDegree; ++edge) {
            const uint16_t candidate = networkAdjacency_[event.node][static_cast<size_t>(edge)];
            const int delta = std::abs(static_cast<int>(candidate) - static_cast<int>(event.destination));
            const int ringDistance = std::min(delta, kNetworkNodes - delta);
            const uint64_t queueCost = static_cast<uint64_t>(networkPending_[candidate]) * 7U;
            const uint64_t tieBreak = (noise >> (edge * 3)) & 31U;
            const uint64_t cost = static_cast<uint64_t>(ringDistance) * 48U + queueCost + tieBreak;
            if (cost < bestCost) { bestCost = cost; best = edge; }
        }
        const uint16_t nextNode = networkAdjacency_[event.node][static_cast<size_t>(best)];
        const uint32_t queueDepth = networkPending_[nextNode];
        NetworkEvent next;
        next.time = event.time + 80U + (noise % 170U) + static_cast<uint64_t>(queueDepth) * 11U;
        next.sequence = networkSequence_++;
        next.packet = event.packet;
        next.node = nextNode;
        next.destination = event.destination;
        next.hops = static_cast<uint8_t>(event.hops + 1U);
        // Retry paths retain their retry state across later hops. This keeps
        // retries from branching again and bounds the event count per packet.
        next.kind = event.kind;
        networkHeapPush(next);
        ++networkPending_[nextNode];

        // A normal packet may schedule one retransmission at this hop. A retry
        // is marked kind=1 and cannot recursively retry itself at the same hop.
        if (event.kind == 0 && (noise % 97U) == 0U && event.hops > 1U) {
            NetworkEvent retry = event;
            retry.time += 900U + (noise % 1300U);
            retry.sequence = networkSequence_++;
            retry.kind = 1;
            networkHeapPush(retry);
            ++networkPending_[retry.node];
        }
        return true;
    }

    uint64_t runDiscreteEventNetwork(Clock::time_point end) {
        uint64_t eventsProcessed = 0;
        uint64_t delivered = 0;
        uint64_t totalLatency = 0;
        uint64_t checksum = 1469598103934665603ULL;
        // Bound each slice to 256 events so the single-core suite can recheck
        // affinity/cancellation frequently instead of waiting for a full
        // simulation scenario to drain.
        constexpr uint32_t kEventBatch = 256;
        while (Clock::now() < end) {
            uint32_t batch = 0;
            while (batch < kEventBatch && Clock::now() < end) {
                if (networkHeap_.empty()) resetNetworkScenario();
                if (!processNetworkEvent(delivered, totalLatency, checksum)) break;
                ++batch;
                ++eventsProcessed;
            }
            checksum ^= (eventsProcessed << 1U) ^ totalLatency ^ delivered;
            checksum *= 1099511628211ULL;
        }
        g_sink.fetch_xor(checksum, std::memory_order_relaxed);
        return eventsProcessed;
    }

    void prepareCompressionInput() {
        constexpr size_t bytes = 768U * 1024U;
        compressionInput_.resize(bytes);
        compressionOutput_.resize(static_cast<size_t>(compressBound(static_cast<uLong>(bytes))));
        compressionDecoded_.resize(bytes);
        uint32_t state = static_cast<uint32_t>(seed_) ^ 0xC8013EA4U;
        auto nextRandom = [&state]() -> uint32_t {
            state ^= state << 13U;
            state ^= state >> 17U;
            state ^= state << 5U;
            return state;
        };
        static constexpr char dictionary[] =
            "insomniac cpu benchmark workload numerical simulation image reconstruction "
            "fluid dynamics finite difference sparse solver packet routing deterministic data ";
        for (size_t i = 0; i < bytes; ++i) {
            const size_t region = (i / 16384U) & 3U;
            if (region == 0U) {
                compressionInput_[i] = static_cast<uint8_t>(dictionary[(i * 7U + (i / 97U)) % (sizeof(dictionary) - 1U)]);
            } else if (region == 1U) {
                compressionInput_[i] = static_cast<uint8_t>(nextRandom() & 0xffU);
            } else if (region == 2U) {
                const uint32_t value = static_cast<uint32_t>((i * 13U) ^ (i >> 3U) ^ (i >> 11U));
                compressionInput_[i] = static_cast<uint8_t>((value + nextRandom() % 9U) & 0xffU);
            } else {
                compressionInput_[i] = static_cast<uint8_t>(dictionary[(i / 3U + i % 19U) % (sizeof(dictionary) - 1U)]);
            }
        }
    }

    uint64_t runHighRatioCompression(Clock::time_point end) {
        const uLong inputBytes = static_cast<uLong>(compressionInput_.size());
        uint64_t processedBytes = 0;
        while (Clock::now() < end) {
            uLongf compressedBytes = static_cast<uLongf>(compressionOutput_.size());
            const int compressed = compress2(
                compressionOutput_.data(), &compressedBytes,
                compressionInput_.data(), inputBytes, Z_BEST_COMPRESSION);
            if (compressed != Z_OK) break;
            uLongf decodedBytes = static_cast<uLongf>(compressionDecoded_.size());
            const int decoded = uncompress(
                compressionDecoded_.data(), &decodedBytes,
                compressionOutput_.data(), compressedBytes);
            if (decoded != Z_OK || decodedBytes != inputBytes ||
                std::memcmp(compressionInput_.data(), compressionDecoded_.data(), compressionInput_.size()) != 0)
                break;
            uint64_t checksum = 1469598103934665603ULL;
            const size_t stride = std::max<size_t>(1, static_cast<size_t>(compressedBytes) / 4096U);
            for (size_t i = 0; i < compressedBytes; i += stride) {
                checksum ^= compressionOutput_[i];
                checksum *= 1099511628211ULL;
            }
            checksum ^= compressedBytes;
            g_sink.fetch_xor(checksum, std::memory_order_relaxed);
            processedBytes += inputBytes;
        }
        return processedBytes;
    }
};

// Convenience wrapper for the native smoke test. Production workers construct
// CpuSuiteWorkload before starting the timer, so allocation and dataset setup
// are excluded from measured throughput.
[[maybe_unused]] uint64_t run_one(int id, Clock::time_point end, uint64_t seed) {
    CpuSuiteWorkload workload(id, seed);
    return workload.runUntil(end);
}

bool read_text_file(const std::string& path, std::string& value) {
    std::ifstream in(path);
    if (!in) return false;
    std::getline(in, value);
    return !value.empty();
}

bool read_long_file(const std::string& path, long long& value) {
    std::string text;
    if (!read_text_file(path, text)) return false;
    char* end = nullptr;
    value = std::strtoll(text.c_str(), &end, 10);
    return end != text.c_str();
}

std::vector<int> parse_cpu_list(const std::string& text) {
    std::set<int> ids;
    std::stringstream input(text);
    std::string token;
    while (std::getline(input, token, ',')) {
        if (token.empty()) continue;
        size_t dash = token.find('-');
        char* end = nullptr;
        long firstLong = std::strtol(token.c_str(), &end, 10);
        if (end == token.c_str()) continue;
        long lastLong = firstLong;
        if (dash != std::string::npos) {
            const char* lastText = token.c_str() + dash + 1;
            char* lastEnd = nullptr;
            lastLong = std::strtol(lastText, &lastEnd, 10);
            if (lastEnd == lastText) continue;
        }
        if (firstLong < 0 || lastLong < firstLong || lastLong >= CPU_SETSIZE) continue;
        for (int cpu = (int)firstLong; cpu <= (int)lastLong; ++cpu) ids.insert(cpu);
    }
    return std::vector<int>(ids.begin(), ids.end());
}

bool read_cpu_list_file(const std::string& path, std::vector<int>& ids) {
    std::string value;
    if (!read_text_file(path, value)) return false;
    ids = parse_cpu_list(value);
    return !ids.empty();
}

std::vector<int> scan_cpu_directories() {
    std::vector<int> ids;
    DIR* directory = opendir("/sys/devices/system/cpu");
    if (!directory) return ids;
    struct dirent* entry = nullptr;
    while ((entry = readdir(directory)) != nullptr) {
        const char* name = entry->d_name;
        if (std::strncmp(name, "cpu", 3) != 0 || !std::isdigit(static_cast<unsigned char>(name[3]))) continue;
        char* end = nullptr;
        long id = std::strtol(name + 3, &end, 10);
        if (end == name + 3 || *end != '\0' || id < 0 || id >= CPU_SETSIZE) continue;
        ids.push_back(static_cast<int>(id));
    }
    closedir(directory);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

bool read_process_affinity(cpu_set_t& allowed);

struct CpuInventorySource {
    std::vector<int> ids;
    bool presenceKnown = false;
    bool possibleFallback = false;
};

CpuInventorySource discover_present_cpus() {
    CpuInventorySource result;
    if (read_cpu_list_file("/sys/devices/system/cpu/present", result.ids)) {
        result.presenceKnown = true;
        return result;
    }

    result.ids = scan_cpu_directories();
    if (!result.ids.empty()) {
        result.presenceKnown = true;
        return result;
    }

    // 'possible' may include CPUs which are not physically present. Keep these
    // entries visible as possible-but-unverified rather than silently dropping
    // every offline CPU or falsely claiming that they are present.
    if (read_cpu_list_file("/sys/devices/system/cpu/possible", result.ids)) {
        result.possibleFallback = true;
        return result;
    }

    // Last-resort fallback: only enumerate actual IDs in this process's
    // affinity mask. Do not synthesize 0..N-1 from a processor count because
    // Linux CPU IDs need not be contiguous and that would invent hardware.
    cpu_set_t allowed;
    if (read_process_affinity(allowed)) {
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
            if (CPU_ISSET(cpu, &allowed)) result.ids.push_back(cpu);
        result.possibleFallback = !result.ids.empty();
    }
    return result;
}

std::vector<int> discover_online_cpus() {
    std::vector<int> ids;
    if (read_cpu_list_file("/sys/devices/system/cpu/online", ids)) return ids;

    const CpuInventorySource present = discover_present_cpus();
    std::vector<int> result;
    for (int cpu : present.ids) {
        if (cpu == 0) {
            result.push_back(cpu);
            continue;
        }
        char path[160];
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
        long long online = -1;
        if (read_long_file(path, online)) {
            if (online == 1) result.push_back(cpu);
        }
    }
    return result;
}

bool cpu_online_state(int cpu, const std::vector<int>& onlineIds, bool onlineListKnown,
                      const cpu_set_t& allowed, bool affinityKnown, bool& stateKnown) {
    if (onlineListKnown) {
        stateKnown = true;
        return std::find(onlineIds.begin(), onlineIds.end(), cpu) != onlineIds.end();
    }
    if (cpu == 0) {
        stateKnown = true;
        return true;
    }
    char path[160];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
    long long value = -1;
    if (read_long_file(path, value)) {
        stateKnown = true;
        return value == 1;
    }
    if (affinityKnown && CPU_ISSET(cpu, &allowed)) {
        stateKnown = true;
        return true;
    }
    stateKnown = false;
    return false;
}

bool read_process_affinity(cpu_set_t& allowed) {
    CPU_ZERO(&allowed);
    return sched_getaffinity(0, sizeof(cpu_set_t), &allowed) == 0;
}

// Discover the app's complete schedulable online set from a disposable
// thread. Its inherited affinity mask may be narrower than the task's cpuset;
// sched_setaffinity() can widen it within that cpuset. The kernel filters the
// requested online set to CPUs the task is actually permitted to use, and
// sched_getaffinity() returns that effective set. The probe exits afterwards,
// so it never changes the affinity of the UI/JNI caller or benchmark workers.
std::vector<int> discover_runnable_cpus() {
    const std::vector<int> online = discover_online_cpus();
    if (online.empty()) return {};

    std::vector<int> runnable;
    std::thread probe([&]() {
        cpu_set_t requested;
        CPU_ZERO(&requested);
        for (int cpu : online) {
            if (cpu >= 0 && cpu < CPU_SETSIZE) CPU_SET(cpu, &requested);
        }
        if (sched_setaffinity(0, sizeof(cpu_set_t), &requested) != 0) return;

        cpu_set_t effective;
        if (sched_getaffinity(0, sizeof(cpu_set_t), &effective) != 0) return;
        for (int cpu : online) {
            if (cpu >= 0 && cpu < CPU_SETSIZE && CPU_ISSET(cpu, &effective))
                runnable.push_back(cpu);
        }
    });
    probe.join();
    return runnable;
}

uint64_t parse_size_bytes(const std::string& value) {
    std::string token;
    for (char ch : value) {
        if (ch == ' ' || ch == '\t') continue;
        token.push_back(ch);
    }
    if (token.empty()) return 0;
    char* end = nullptr;
    const unsigned long long number = std::strtoull(token.c_str(), &end, 10);
    if (end == token.c_str()) return 0;
    uint64_t multiplier = 1;
    if (*end == 'K' || *end == 'k') multiplier = 1024ULL;
    else if (*end == 'M' || *end == 'm') multiplier = 1024ULL * 1024ULL;
    else if (*end == 'G' || *end == 'g') multiplier = 1024ULL * 1024ULL * 1024ULL;
    return number > std::numeric_limits<uint64_t>::max() / multiplier
        ? 0 : static_cast<uint64_t>(number) * multiplier;
}

uint64_t read_total_ram_bytes() {
    std::ifstream in("/proc/meminfo");
    std::string key, unit;
    uint64_t value = 0;
    while (in >> key >> value >> unit) {
        if (key == "MemTotal:") return value * 1024ULL;
        std::string ignored;
        std::getline(in, ignored);
    }
    return 0;
}

uint64_t read_largest_cpu_cache_bytes() {
    std::vector<int> cpus = discover_online_cpus();
    if (cpus.empty()) cpus.push_back(0);

    uint64_t largest = 0;
    for (int cpu : cpus) {
        char root[192];
        std::snprintf(root, sizeof(root), "/sys/devices/system/cpu/cpu%d/cache", cpu);
        DIR* dir = opendir(root);
        if (!dir) continue;

        struct dirent* entry = nullptr;
        while ((entry = readdir(dir)) != nullptr) {
            if (std::strncmp(entry->d_name, "index", 5) != 0) continue;
            const std::string base = std::string(root) + "/" + entry->d_name;
            std::string levelText, type, sizeText;
            if (!read_text_file(base + "/level", levelText) ||
                !read_text_file(base + "/type", type) ||
                !read_text_file(base + "/size", sizeText)) continue;

            const long level = std::strtol(levelText.c_str(), nullptr, 10);
            if (level < 2) continue;
            if (type != "Unified" && type != "Data") continue;
            largest = std::max(largest, parse_size_bytes(sizeText));
        }
        closedir(dir);
    }
    return largest;
}

uint64_t recommended_stream_array_bytes() {
    const uint64_t mib = 1024ULL * 1024ULL;
    const uint64_t totalRam = read_total_ram_bytes();
    const uint64_t largestCache = read_largest_cpu_cache_bytes();

    // Three arrays are used by STREAM kernels. The target tries to make the
    // combined footprint substantially larger than the largest reported CPU
    // cache, while bounding memory use on low-RAM Android devices.
    uint64_t byRam = totalRam > 0 ? totalRam / 256ULL : 16ULL * mib;
    uint64_t byCache = largestCache > 0 ? largestCache * 2ULL : 0ULL;
    uint64_t recommended = std::max<uint64_t>(8ULL * mib, std::max<uint64_t>(byRam, byCache));
    recommended = std::min<uint64_t>(32ULL * mib, recommended);
    return (recommended / 4096ULL) * 4096ULL;
}

const char* memory_kernel_name(int kernel) {
    switch (kernel) {
        case 0: return "COPY";
        case 1: return "SCALE";
        case 2: return "ADD";
        case 3: return "TRIAD";
        default: return "UNKNOWN";
    }
}

uint64_t memory_bytes_per_element(int kernel) {
    switch (kernel) {
        case 0: return sizeof(float) * 2ULL; // one read, one write
        case 1: return sizeof(float) * 2ULL; // one read, one write
        case 2: return sizeof(float) * 3ULL; // two reads, one write
        case 3: return sizeof(float) * 3ULL; // two reads, one write
        default: return 0;
    }
}

inline void memory_compiler_barrier() {
#if defined(__GNUC__) || defined(__clang__)
    __asm__ __volatile__("" ::: "memory");
#endif
}

void execute_memory_kernel(int kernel, float* a, float* b, float* c,
                           size_t begin, size_t finish) {
    constexpr float scale = 1.25f;
    switch (kernel) {
        case 0:
            for (size_t i = begin; i < finish; ++i) c[i] = a[i];
            break;
        case 1:
            for (size_t i = begin; i < finish; ++i) b[i] = scale * a[i];
            break;
        case 2:
            for (size_t i = begin; i < finish; ++i) c[i] = a[i] + b[i];
            break;
        case 3:
            for (size_t i = begin; i < finish; ++i) a[i] = b[i] + scale * c[i];
            break;
    }
}

std::string run_memory_benchmark_json(int kernel, int requestedThreads,
                                      int durationMs, int targetCpu,
                                      uint64_t requestedArrayBytes) {
    const std::vector<int> eligible = discover_runnable_cpus();
    if (eligible.empty()) {
        return "{\"ok\":false,\"error\":\"no_eligible_cpus\"}";
    }
    if (targetCpu >= 0 &&
        std::find(eligible.begin(), eligible.end(), targetCpu) == eligible.end()) {
        return "{\"ok\":false,\"error\":\"target_cpu_restricted\"}";
    }

    const int threadCount = targetCpu >= 0
        ? 1
        : std::max(1, std::min(requestedThreads, static_cast<int>(eligible.size())));

    const uint64_t minArrayBytes = 16ULL * 1024ULL;
    const uint64_t maxArrayBytes = 32ULL * 1024ULL * 1024ULL;
    uint64_t arrayBytes = std::max(minArrayBytes,
        std::min(maxArrayBytes, requestedArrayBytes));
    arrayBytes = (arrayBytes / sizeof(float)) * sizeof(float);
    const size_t elements = static_cast<size_t>(arrayBytes / sizeof(float));
    const uint64_t totalMappingBytes = arrayBytes * 3ULL;

    if (elements < static_cast<size_t>(threadCount) * 64ULL ||
        totalMappingBytes > std::numeric_limits<size_t>::max()) {
        return "{\"ok\":false,\"error\":\"invalid_working_set\"}";
    }

    void* mapping = mmap(nullptr, static_cast<size_t>(totalMappingBytes),
                         PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) {
        return "{\"ok\":false,\"error\":\"allocation_failed\"}";
    }

    float* a = static_cast<float*>(mapping);
    float* b = a + elements;
    float* c = b + elements;

    // First-touch initialization is outside the timed interval. Distinct,
    // non-constant data helps prevent unrealistic constant-folding behaviour.
    for (size_t i = 0; i < elements; ++i) {
        a[i] = 0.5f + static_cast<float>((i % 251U) + 1U) * 0.001f;
        b[i] = 1.0f + static_cast<float>((i % 127U) + 1U) * 0.002f;
        c[i] = 0.25f + static_cast<float>((i % 61U) + 1U) * 0.003f;
    }

    // One untimed pass faults in pages and gives each kernel a consistent start.
    execute_memory_kernel(kernel, a, b, c, 0, elements);

    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<int> affinityApplied{1};
    std::atomic<uint64_t> totalLogicalBytes{0};
    std::vector<int> observedCpus(static_cast<size_t>(threadCount), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(threadCount), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(threadCount));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(threadCount));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(threadCount));
    Clock::time_point benchmarkEnd;

    const uint64_t bytesPerElement = memory_bytes_per_element(kernel);
    if (bytesPerElement == 0) {
        munmap(mapping, static_cast<size_t>(totalMappingBytes));
        return "{\"ok\":false,\"error\":\"invalid_kernel\"}";
    }

    for (int worker = 0; worker < threadCount; ++worker) {
        // Keep inter-worker boundaries on 64-byte cache-line boundaries
        // (16 float32 elements) to avoid avoidable false sharing.
        const size_t alignedChunk =
            (elements / (static_cast<size_t>(threadCount) * 16ULL)) * 16ULL;
        const size_t begin = alignedChunk * static_cast<size_t>(worker);
        const size_t finish = (worker == threadCount - 1)
            ? elements
            : begin + alignedChunk;
        const int cpu = targetCpu >= 0 ? targetCpu : eligible[static_cast<size_t>(worker)];

        workers.emplace_back([&, worker, begin, finish, cpu]() {
            if (!pin_thread(cpu)) affinityApplied.store(0, std::memory_order_relaxed);
            observedCpus[static_cast<size_t>(worker)] = sched_getcpu();
            ready.fetch_add(1, std::memory_order_release);

            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();

            workerStarts[static_cast<size_t>(worker)] = Clock::now();
            uint64_t bytes = 0;
            const auto end = benchmarkEnd;
            while (Clock::now() < end) {
                execute_memory_kernel(kernel, a, b, c, begin, finish);
                // Prevent the optimizer from collapsing repeated streaming passes.
                memory_compiler_barrier();
                bytes += static_cast<uint64_t>(finish - begin) * bytesPerElement;
            }

            const float* observed = (kernel == 0 || kernel == 2) ? c :
                                   (kernel == 1 ? b : a);
            uint32_t bits = 0;
            if (begin < finish) std::memcpy(&bits, observed + begin, sizeof(bits));
            g_sink.fetch_xor(bits, std::memory_order_relaxed);
            observedCpusEnd[static_cast<size_t>(worker)] = sched_getcpu();
            workerEnds[static_cast<size_t>(worker)] = Clock::now();
            totalLogicalBytes.fetch_add(bytes, std::memory_order_relaxed);
        });
    }

    while (ready.load(std::memory_order_acquire) < threadCount) std::this_thread::yield();
    const auto benchmarkStart = Clock::now();
    benchmarkEnd = benchmarkStart +
        std::chrono::milliseconds(std::max(250, durationMs));
    go.store(true, std::memory_order_release);

    for (auto& worker : workers) worker.join();

    auto firstStart = workerStarts.front();
    auto lastEnd = workerEnds.front();
    for (int worker = 1; worker < threadCount; ++worker) {
        firstStart = std::min(firstStart, workerStarts[static_cast<size_t>(worker)]);
        lastEnd = std::max(lastEnd, workerEnds[static_cast<size_t>(worker)]);
    }
    const double elapsed = std::chrono::duration<double>(lastEnd - firstStart).count();
    const uint64_t logicalBytes = totalLogicalBytes.load(std::memory_order_relaxed);
    const double throughput = elapsed > 0.0
        ? static_cast<double>(logicalBytes) / elapsed : 0.0;

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"kernel\":\"" << memory_kernel_name(kernel) << "\""
         << ",\"throughputBytesPerSec\":" << throughput
         << ",\"logicalBytes\":" << logicalBytes
         << ",\"elapsedSeconds\":" << elapsed
         << ",\"arrayBytes\":" << arrayBytes
         << ",\"totalWorkingSetBytes\":" << totalMappingBytes
         << ",\"threadsUsed\":" << threadCount
         << ",\"affinityApplied\":" << (affinityApplied.load() ? "true" : "false")
         << ",\"executionCpu\":" << (observedCpus.empty() ? -1 : observedCpus[0])
         << ",\"executionCpus\":[";
    for (size_t i = 0; i < observedCpus.size(); ++i) {
        if (i) json << ",";
        json << observedCpus[i];
    }
    json << "],\"executionCpusEnd\":[";
    for (size_t i = 0; i < observedCpusEnd.size(); ++i) {
        if (i) json << ",";
        json << observedCpusEnd[i];
    }
    json << "]}";

    munmap(mapping, static_cast<size_t>(totalMappingBytes));
    return json.str();
}

double median_value(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    if (values.size() % 2 == 0) return (values[middle - 1] + values[middle]) * 0.5;
    return values[middle];
}

double timespec_seconds(const timespec& value) {
    return static_cast<double>(value.tv_sec) + static_cast<double>(value.tv_nsec) / 1.0e9;
}

std::string run_core_probe_json(int cpu, int warmupMs, int sampleMs, int repetitions) {
    cpu_set_t originalAffinity;
    if (cpu < 0 || cpu >= CPU_SETSIZE ||
        sched_getaffinity(0, sizeof(cpu_set_t), &originalAffinity) != 0) {
        return "{\"ok\":false,\"error\":\"affinity_unavailable\"}";
    }

    // Do not reject a CPU merely because it is absent from the caller's
    // current mask. Attempt the pin: sched_setaffinity will permit expansion
    // inside the app's cpuset and reject system/cgroup-restricted CPUs.
    if (!pin_thread(cpu)) return "{\"ok\":false,\"error\":\"pin_failed\"}";
    const int observedStart = sched_getcpu();
    if (observedStart != cpu) {
        sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
        return "{\"ok\":false,\"error\":\"cpu_mismatch\"}";
    }

    const int warmup = std::max(20, std::min(250, warmupMs));
    const int sample = std::max(50, std::min(300, sampleMs));
    const int repeats = std::max(2, std::min(5, repetitions));
    // These are intentionally different, application-style workloads. In
    // particular, they no longer reuse the old scalar microbenchmarks whose
    // inner loops polled the wall clock on every tiny arithmetic iteration.
    // The profiler uses the source/IR pipeline, AES-128 CTR and SGEMM.
    const int workloads[] = {0, 2, 3};
    std::vector<double> rates[3];
    std::vector<CoreProfileWorkload> prepared;
    prepared.reserve(3);
    for (int index = 0; index < 3; ++index)
        prepared.emplace_back(workloads[index], static_cast<uint64_t>(cpu + 1 + index * 31));

    for (int index = 0; index < 3; ++index) {
        const auto warmEnd = Clock::now() + std::chrono::milliseconds(warmup);
        (void)prepared[static_cast<size_t>(index)].runUntil(warmEnd);
    }

    timespec cpuBefore{}, cpuAfter{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuBefore);
    const auto wallStart = Clock::now();
    for (int repeat = 0; repeat < repeats; ++repeat) {
        // Rotate workload order after all buffers and datasets have been prepared.
        for (int offset = 0; offset < 3; ++offset) {
            const int index = (offset + repeat) % 3;
            const auto start = Clock::now();
            const auto deadline = start + std::chrono::milliseconds(sample);
            const uint64_t units = prepared[static_cast<size_t>(index)].runUntil(deadline);
            const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            if (seconds > 0.0 && units > 0)
                rates[index].push_back(static_cast<double>(units) / seconds);
        }
    }
    const auto wallEnd = Clock::now();
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuAfter);

    const int observedEnd = sched_getcpu();
    const bool restored = sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;
    const double compilerRate = median_value(rates[0]);
    const double aesRate = median_value(rates[1]);
    const double sgemmRate = median_value(rates[2]);
    const double wallSeconds = std::chrono::duration<double>(wallEnd - wallStart).count();
    const double cpuSeconds = timespec_seconds(cpuAfter) - timespec_seconds(cpuBefore);
    const double busyPercent = wallSeconds > 0.0
        ? std::max(0.0, std::min(100.0, cpuSeconds / wallSeconds * 100.0)) : 0.0;
    const bool valid = observedEnd == cpu && restored && compilerRate > 0.0 &&
        aesRate > 0.0 && sgemmRate > 0.0 && busyPercent >= 85.0;

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (valid ? "true" : "false")
         << ",\"affinityApplied\":true"
         << ",\"affinityRestored\":" << (restored ? "true" : "false")
         << ",\"executionCpuStart\":" << observedStart
         << ",\"executionCpuEnd\":" << observedEnd
         << ",\"samplesPerWorkload\":" << repeats
         << ",\"throughputCompiler\":" << compilerRate
         << ",\"throughputAes\":" << aesRate
         << ",\"throughputSgemm\":" << sgemmRate
         << ",\"cpuBusyPercent\":" << busyPercent
         << ",\"error\":\"" << (valid ? "" : (busyPercent < 85.0 ? "probe_not_saturated" : "probe_validation_failed")) << "\"}";
    return json.str();
}

struct CoreProbeMetrics {
    bool ok = false;
    bool affinityRestored = false;
    int executionCpuStart = -1;
    int executionCpuEnd = -1;
    double compilerRate = 0.0;
    double aesRate = 0.0;
    double sgemmRate = 0.0;
    double busyPercent = 0.0;
};

CoreProbeMetrics measure_pinned_core_profile(
    int cpu, int warmupMs, int sampleMs, int repetitions,
    std::vector<CoreProfileWorkload>& prepared,
    const cpu_set_t& originalAffinity) {
    CoreProbeMetrics result;
    result.executionCpuStart = sched_getcpu();
    const auto placementDeadline = Clock::now() + std::chrono::milliseconds(100);
    while (result.executionCpuStart != cpu && Clock::now() < placementDeadline) {
        std::this_thread::yield();
        result.executionCpuStart = sched_getcpu();
    }
    if (result.executionCpuStart != cpu || prepared.size() != 3) {
        result.affinityRestored = sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;
        return result;
    }

    const int warmup = std::max(20, std::min(250, warmupMs));
    const int sample = std::max(50, std::min(300, sampleMs));
    const int repeats = std::max(2, std::min(5, repetitions));
    for (int index = 0; index < 3; ++index) {
        const auto warmEnd = Clock::now() + std::chrono::milliseconds(warmup);
        (void)prepared[static_cast<size_t>(index)].runUntil(warmEnd);
    }

    timespec cpuBefore{}, cpuAfter{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuBefore);
    const auto wallStart = Clock::now();
    std::vector<double> rates[3];
    for (int repeat = 0; repeat < repeats; ++repeat) {
        for (int offset = 0; offset < 3; ++offset) {
            const int index = (offset + repeat) % 3;
            const auto start = Clock::now();
            const auto deadline = start + std::chrono::milliseconds(sample);
            const uint64_t units = prepared[static_cast<size_t>(index)].runUntil(deadline);
            const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            if (seconds > 0.0 && units > 0)
                rates[index].push_back(static_cast<double>(units) / seconds);
        }
    }
    const auto wallEnd = Clock::now();
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpuAfter);

    result.executionCpuEnd = sched_getcpu();
    result.affinityRestored = sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;
    result.compilerRate = median_value(rates[0]);
    result.aesRate = median_value(rates[1]);
    result.sgemmRate = median_value(rates[2]);
    const double wallSeconds = std::chrono::duration<double>(wallEnd - wallStart).count();
    const double cpuSeconds = timespec_seconds(cpuAfter) - timespec_seconds(cpuBefore);
    result.busyPercent = wallSeconds > 0.0
        ? std::max(0.0, std::min(100.0, cpuSeconds / wallSeconds * 100.0)) : 0.0;
    result.ok = result.executionCpuEnd == cpu && result.affinityRestored &&
        result.compilerRate > 0.0 && result.aesRate > 0.0 && result.sgemmRate > 0.0 &&
        result.busyPercent >= 85.0;
    return result;
}

std::string run_simultaneous_core_prebench_json(
    const std::vector<int>& possibleCpus, int warmupMs, int sampleMs,
    int repetitions, int activationMs, const char* cpuListSource) {
    if (possibleCpus.empty()) return "{\"ok\":false,\"error\":\"no_possible_cpus\",\"profiles\":[]}";
    if (possibleCpus.size() > static_cast<size_t>(CPU_SETSIZE))
        return "{\"ok\":false,\"error\":\"possible_cpu_count_exceeds_cpu_setsize\",\"profiles\":[]}";

    struct WorkerResult {
        bool pinSucceeded = false;
        CoreProbeMetrics metrics;
    };
    std::vector<WorkerResult> results(possibleCpus.size());
    std::vector<std::thread> workers;
    workers.reserve(possibleCpus.size());
    std::atomic<size_t> ready{0};
    std::atomic<size_t> activationDone{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> beginMeasurement{false};
    Clock::time_point activationEnd;

    const int activation = std::max(500, std::min(5000, activationMs));
    const int activationSliceMs = 25;
    const int pinRetryMs = 50;

    for (size_t workerIndex = 0; workerIndex < possibleCpus.size(); ++workerIndex) {
        const int targetCpu = possibleCpus[workerIndex];
        workers.emplace_back([&, workerIndex, targetCpu]() {
            cpu_set_t originalAffinity{};
            const bool originalAffinityKnown =
                sched_getaffinity(0, sizeof(cpu_set_t), &originalAffinity) == 0;

            std::vector<CoreProfileWorkload> prepared;
            prepared.reserve(3);
            prepared.emplace_back(0, static_cast<uint64_t>(targetCpu + 1));
            prepared.emplace_back(2, static_cast<uint64_t>(targetCpu + 32));
            prepared.emplace_back(3, static_cast<uint64_t>(targetCpu + 63));

            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();

            bool pinned = false;
            auto nextPinAttempt = Clock::now();
            size_t activationWorkload = 0;
            while (Clock::now() < activationEnd) {
                const auto now = Clock::now();
                if (!pinned && originalAffinityKnown && now >= nextPinAttempt) {
                    // An offline target can reject affinity with EINVAL. Keep
                    // this worker runnable and retry while the all-core load
                    // gives the kernel's hotplug policy a chance to online it.
                    pinned = pin_thread(targetCpu);
                    nextPinAttempt = now + std::chrono::milliseconds(pinRetryMs);
                }

                const auto sliceEnd = std::min(
                    activationEnd,
                    Clock::now() + std::chrono::milliseconds(activationSliceMs));
                (void)prepared[activationWorkload].runUntil(sliceEnd);
                activationWorkload = (activationWorkload + 1U) % prepared.size();
            }

            results[workerIndex].pinSucceeded = pinned;
            activationDone.fetch_add(1, std::memory_order_release);
            if (!pinned || !originalAffinityKnown) {
                if (originalAffinityKnown)
                    (void)sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
                return;
            }

            while (!beginMeasurement.load(std::memory_order_acquire)) std::this_thread::yield();
            results[workerIndex].metrics = measure_pinned_core_profile(
                targetCpu, warmupMs, sampleMs, repetitions, prepared, originalAffinity);
        });
    }

    while (ready.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    activationEnd = Clock::now() + std::chrono::milliseconds(activation);
    beginActivation.store(true, std::memory_order_release);
    while (activationDone.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    beginMeasurement.store(true, std::memory_order_release);

    for (auto& worker : workers) worker.join();

    size_t profiledCount = 0;
    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"possibleCpuCount\":" << possibleCpus.size()
         << ",\"workerCount\":" << workers.size()
         << ",\"activationMs\":" << activation
         << ",\"cpuListSource\":\"" << (cpuListSource ? cpuListSource : "unknown") << "\""
         << ",\"profiles\":[";
    for (size_t i = 0; i < possibleCpus.size(); ++i) {
        if (i) json << ",";
        const int cpu = possibleCpus[i];
        const WorkerResult& worker = results[i];
        const CoreProbeMetrics& metrics = worker.metrics;
        if (worker.pinSucceeded && metrics.ok) ++profiledCount;
        const char* error = !worker.pinSucceeded ? "activation_timeout_or_restricted" :
                            (metrics.ok ? "" : "probe_validation_failed");
        json << "{\"id\":" << cpu
             << ",\"ok\":" << (worker.pinSucceeded && metrics.ok ? "true" : "false")
             << ",\"affinityApplied\":" << (worker.pinSucceeded ? "true" : "false")
             << ",\"affinityRestored\":" << (metrics.affinityRestored ? "true" : "false")
             << ",\"executionCpuStart\":" << metrics.executionCpuStart
             << ",\"executionCpuEnd\":" << metrics.executionCpuEnd
             << ",\"throughputCompiler\":" << metrics.compilerRate
             << ",\"throughputAes\":" << metrics.aesRate
             << ",\"throughputSgemm\":" << metrics.sgemmRate
             << ",\"cpuBusyPercent\":" << metrics.busyPercent
             << ",\"error\":\"" << error << "\"}";
    }
    json << "],\"profiledCount\":" << profiledCount << "}";
    return json.str();
}
}

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_getCpuInfo(JNIEnv* env, jobject) {
    cpu_set_t allowed;
    const bool affinityKnown = read_process_affinity(allowed);
    const CpuInventorySource inventory = discover_present_cpus();
    const std::vector<int> runnableIds = discover_runnable_cpus();
    std::vector<int> possibleIds;
    const bool possibleListKnown =
        read_cpu_list_file("/sys/devices/system/cpu/possible", possibleIds);
    if (!possibleListKnown) possibleIds = inventory.ids;
    std::vector<int> inventoryIds = inventory.ids;
    for (int cpu : possibleIds) inventoryIds.push_back(cpu);
    std::sort(inventoryIds.begin(), inventoryIds.end());
    inventoryIds.erase(std::unique(inventoryIds.begin(), inventoryIds.end()), inventoryIds.end());
    std::vector<int> onlineIds;
    const bool onlineListKnown = read_cpu_list_file("/sys/devices/system/cpu/online", onlineIds);

    std::ostringstream out;
    out << "{\"cpus\":[";
    bool first = true;
    for (int cpu : inventoryIds) {
        const bool present = std::binary_search(inventory.ids.begin(), inventory.ids.end(), cpu);
        const bool possible = std::binary_search(possibleIds.begin(), possibleIds.end(), cpu);
        bool onlineKnown = false;
        bool online = cpu_online_state(cpu, onlineIds, onlineListKnown,
                                       allowed, affinityKnown, onlineKnown);
        // A disposable-thread affinity expansion detects every online CPU
        // permitted by the app's effective cpuset, not merely CPUs present in
        // the caller's inherited mask. A successful schedulable-set probe also
        // proves online state if this kernel omits per-CPU online metadata.
        const bool appAllowed = std::binary_search(runnableIds.begin(), runnableIds.end(), cpu);
        if (!onlineKnown && appAllowed) {
            online = true;
            onlineKnown = true;
        }
        char path[192];
        long long capacity = -1;
        long long clusterId = -1;

        std::snprintf(path, sizeof(path),
                      "/sys/devices/system/cpu/cpu%d/cpu_capacity", cpu);
        read_long_file(path, capacity);
        std::snprintf(path, sizeof(path),
                      "/sys/devices/system/cpu/cpu%d/topology/cluster_id", cpu);
        read_long_file(path, clusterId);
        if (clusterId == 65535L || clusterId == 4294967295L) clusterId = -1;

        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << cpu
            << ",\"present\":" << (present ? "true" : "false")
            << ",\"presenceKnown\":" << (inventory.presenceKnown ? "true" : "false")
            << ",\"possible\":" << (possible ? "true" : "false")
            << ",\"possibleFallback\":" << ((!possibleListKnown || inventory.possibleFallback) ? "true" : "false")
            << ",\"online\":" << (online ? "true" : "false")
            << ",\"onlineKnown\":" << (onlineKnown ? "true" : "false")
            << ",\"allowed\":" << (appAllowed ? "true" : "false")
            << ",\"capacity\":" << capacity
            << ",\"clusterId\":" << clusterId << "}";
    }
    out << "],\"affinityKnown\":" << (affinityKnown ? "true" : "false")
        << ",\"onlineListKnown\":" << (onlineListKnown ? "true" : "false")
        << ",\"inventoryComplete\":" << (inventory.presenceKnown ? "true" : "false") << "}";

    const std::string json = out.str();
    return env->NewStringUTF(json.c_str());
}

namespace {

std::string run_single_core_workload_json(
    int workload, int targetCpu, int warmupMs, int durationMs,
    const char* cpuListSource) {
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
               "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
               "\"warmupCpusEnd\":[],\"error\":\"invalid_target_cpu\"}";
    }

    std::atomic<int> ready{0};
    std::atomic<int> warmupReady{0};
    std::atomic<bool> beginWarmup{false};
    std::atomic<bool> beginMeasure{false};
    bool pinSucceeded = false;
    bool warmupPlacementOk = false;
    bool measurementStartPlacementOk = false;
    bool measurementEndExclusive = false;
    bool originalAffinityKnown = false;
    int originalMaskCount = -1;
    int pinErrno = 0;
    int pinAttempts = 0;
    int cpuAfterPin = -1;
    int maskCountAfterPin = -1;
    bool wakeLoadUsed = false;
    int pinWaitMs = 0;
    int cpuAtWarmupStart = -1;
    int cpuAtWarmupEnd = -1;
    int maskCountAtWarmupEnd = -1;
    int cpuAtMeasureStart = -1;
    int cpuAtMeasureEnd = -1;
    int maskCountAtMeasureStart = -1;
    int maskCountAtMeasureEnd = -1;
    uint64_t completedUnits = 0;
    Clock::time_point warmupEnd;
    Clock::time_point measurementEnd;
    Clock::time_point measurementStartTime;
    Clock::time_point measurementEndTime;

    std::thread worker([&]() {
        cpu_set_t originalAffinity{};
        originalAffinityKnown =
            sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
        if (originalAffinityKnown) originalMaskCount = CPU_COUNT(&originalAffinity);

        // Retry only the affinity operation. Never execute benchmark work on
        // an arbitrary CPU while waiting for the requested CPU to become
        // schedulable (it may be hotplugged off). This is important for both
        // score integrity and the visible per-core usage trace.
        const ExclusivePinResult pin =
            pin_exclusive_with_wakeup(targetCpu, kExclusivePinWindowMs, nullptr);
        pinAttempts = pin.attempts;
        pinErrno = pin.lastErrno;
        cpuAfterPin = pin.cpuAfterPin;
        maskCountAfterPin = pin.maskCountAfterPin;
        wakeLoadUsed = pin.wakeLoadUsed;
        pinWaitMs = pin.waitedMs;
        pinSucceeded = pin.pinned && thread_is_pinned_exclusively_to(targetCpu);

        if (!pinSucceeded) {
            ready.store(1, std::memory_order_release);
            return;
        }

        // Construct and first-touch the measured dataset only after the
        // dedicated native worker has an exclusive one-CPU affinity mask.
        CpuSuiteWorkload prepared(workload, 1);
        ready.store(1, std::memory_order_release);
        while (!beginWarmup.load(std::memory_order_acquire))
            std::this_thread::yield();

        cpuAtWarmupStart = sched_getcpu();
        (void)prepared.runUntil(warmupEnd);
        cpuAtWarmupEnd = sched_getcpu();
        cpu_set_t warmupMask{};
        if (sched_getaffinity(0, sizeof(warmupMask), &warmupMask) == 0)
            maskCountAtWarmupEnd = CPU_COUNT(&warmupMask);
        warmupPlacementOk = cpuAtWarmupStart == targetCpu &&
            cpuAtWarmupEnd == targetCpu && maskCountAtWarmupEnd == 1 &&
            thread_is_pinned_exclusively_to(targetCpu);
        warmupReady.store(1, std::memory_order_release);
        if (!warmupPlacementOk) return;

        while (!beginMeasure.load(std::memory_order_acquire))
            std::this_thread::yield();

        cpuAtMeasureStart = sched_getcpu();
        cpu_set_t measureStartMask{};
        if (sched_getaffinity(0, sizeof(measureStartMask), &measureStartMask) == 0)
            maskCountAtMeasureStart = CPU_COUNT(&measureStartMask);
        measurementStartPlacementOk = cpuAtMeasureStart == targetCpu &&
            maskCountAtMeasureStart == 1 && thread_is_pinned_exclusively_to(targetCpu);
        if (!measurementStartPlacementOk) return;
        measurementStartTime = Clock::now();
        completedUnits = prepared.runUntil(measurementEnd);
        measurementEndTime = Clock::now();
        cpuAtMeasureEnd = sched_getcpu();
        cpu_set_t measureEndMask{};
        if (sched_getaffinity(0, sizeof(measureEndMask), &measureEndMask) == 0)
            maskCountAtMeasureEnd = CPU_COUNT(&measureEndMask);
        measurementEndExclusive = thread_is_pinned_exclusively_to(targetCpu);
    });

    while (ready.load(std::memory_order_acquire) == 0)
        std::this_thread::yield();

    if (!pinSucceeded) {
        worker.join();
        std::ostringstream failure;
        failure << "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                << ",\"threadsUsed\":1,\"cpuListSource\":\"" << cpuListSource << "\""
                << ",\"targetCpus\":[" << targetCpu << "]"
                << ",\"executionCpu\":" << cpuAfterPin
                << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
                << ",\"originalAffinityMaskCount\":" << originalMaskCount
                << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                << ",\"pinAttempts\":" << pinAttempts
                << ",\"pinErrno\":" << pinErrno
                << ",\"wakeLoadUsed\":" << (wakeLoadUsed ? "true" : "false")
                << ",\"pinWaitMs\":" << pinWaitMs
                << ",\"error\":\"exclusive_affinity_not_obtained\"}";
        return failure.str();
    }

    const int warmup = std::max(0, std::min(4000, warmupMs));
    const int duration = std::max(2000, std::min(15000, durationMs));
    warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
    beginWarmup.store(true, std::memory_order_release);
    while (warmupReady.load(std::memory_order_acquire) == 0)
        std::this_thread::yield();

    measurementEnd = Clock::now() + std::chrono::milliseconds(duration);
    beginMeasure.store(true, std::memory_order_release);
    worker.join();

    const double seconds = std::chrono::duration<double>(
        measurementEndTime - measurementStartTime).count();
    const double throughput = seconds > 0.0
        ? static_cast<double>(completedUnits) / seconds : 0.0;
    const bool measurementPlacementOk = measurementStartPlacementOk &&
        cpuAtMeasureEnd == targetCpu && maskCountAtMeasureEnd == 1 && measurementEndExclusive;
    const bool valid = pinSucceeded && warmupPlacementOk &&
        measurementPlacementOk && completedUnits > 0 && seconds > 0.0;
    const char* validationError = valid ? "" :
        (!warmupPlacementOk ? "affinity_lost_during_warmup" :
         (!measurementStartPlacementOk ? "affinity_not_exclusive_at_measure_start" :
          "placement_changed_during_workload"));

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (valid ? "true" : "false")
         << ",\"throughput\":" << throughput
         << ",\"affinityApplied\":" << (valid ? "true" : "false")
         << ",\"threadsUsed\":1"
         << ",\"cpuListSource\":\"" << cpuListSource << "\""
         << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration
         << ",\"targetCpus\":[" << targetCpu << "]"
         << ",\"executionCpu\":" << cpuAtMeasureStart
         << ",\"executionCpus\":[" << cpuAtMeasureStart << "]"
         << ",\"executionCpusEnd\":[" << cpuAtMeasureEnd << "]"
         << ",\"warmupCpusEnd\":[" << cpuAtWarmupEnd << "]"
         << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
         << ",\"originalAffinityMaskCount\":" << originalMaskCount
         << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
         << ",\"affinityMaskCountAtWarmupEnd\":" << maskCountAtWarmupEnd
         << ",\"affinityMaskCountAtMeasureStart\":" << maskCountAtMeasureStart
         << ",\"affinityMaskCountAtMeasureEnd\":" << maskCountAtMeasureEnd
         << ",\"executionCpuAfterPin\":" << cpuAfterPin
         << ",\"executionCpuAtWarmupStart\":" << cpuAtWarmupStart
         << ",\"executionCpuAtWarmupEnd\":" << cpuAtWarmupEnd
         << ",\"pinAttempts\":" << pinAttempts
         << ",\"pinErrno\":" << pinErrno
         << ",\"wakeLoadUsed\":" << (wakeLoadUsed ? "true" : "false")
         << ",\"pinWaitMs\":" << pinWaitMs
         << ",\"elapsedSeconds\":" << seconds
         << ",\"error\":\"" << validationError << "\"}";
    return json.str();
}

bool single_worker_placement_ok(int targetCpu, int* executionCpu, int* affinityCount) {
    const int current = sched_getcpu();
    cpu_set_t effective{};
    const bool affinityKnown =
        sched_getaffinity(0, sizeof(effective), &effective) == 0;
    const int count = affinityKnown ? CPU_COUNT(&effective) : -1;
    if (executionCpu) *executionCpu = current;
    if (affinityCount) *affinityCount = count;
    return current == targetCpu && affinityKnown && count == 1 &&
        CPU_ISSET(targetCpu, &effective);
}

uint64_t run_until_with_placement_checks(
    CpuSuiteWorkload& workload, Clock::time_point end, int targetCpu,
    bool& placementOk, bool& cancelled, int& lastCpu, int& lastMaskCount,
    int progressBasePermille, int progressSpanPermille) {
    uint64_t completed = 0;
    constexpr int kPlacementCheckIntervalMs = 20;
    const auto phaseStart = Clock::now();
    const auto phaseDuration = std::max(
        std::chrono::nanoseconds(1),
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - phaseStart));
    while (Clock::now() < end) {
        if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
            cancelled = true;
            break;
        }
        const auto sliceEnd = std::min(
            end, Clock::now() + std::chrono::milliseconds(kPlacementCheckIntervalMs));
        completed += workload.runUntil(sliceEnd);
        if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
            cancelled = true;
            break;
        }
        if (!single_worker_placement_ok(targetCpu, &lastCpu, &lastMaskCount)) {
            placementOk = false;
            break;
        }

        // The native suite runs synchronously from Kotlin's executor. Publish
        // fractional phase progress atomically so the UI can poll it while the
        // JNI call is still executing instead of remaining frozen at 50%.
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now() - phaseStart);
        const double fraction = std::clamp(
            static_cast<double>(elapsed.count()) / static_cast<double>(phaseDuration.count()),
            0.0, 1.0);
        const int phaseProgress = static_cast<int>(
            std::floor(static_cast<double>(progressSpanPermille) * fraction));
        g_singleCoreSuiteProgressPermille.store(
            progressBasePermille + phaseProgress, std::memory_order_release);
    }

    if (!cancelled && placementOk && Clock::now() >= end) {
        g_singleCoreSuiteProgressPermille.store(
            progressBasePermille + progressSpanPermille, std::memory_order_release);
    }
    return completed;
}

std::string run_single_core_suite_json(
    int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs,
    const char* cpuListSource) {
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"invalid_target_cpu\"}";
    }

    const int warmup = std::max(0, std::min(4000, warmupMs));
    // The app requests 2,000 ms per lane. Keep a shorter native minimum so
    // host regression tests can exercise all ten lanes without a long delay.
    const int duration = std::max(100, std::min(15000, durationMs));
    const int interTestCooldown = std::max(0, std::min(10000, interTestCooldownMs));
    std::string resultJson;
    std::thread worker([&]() {
        cpu_set_t originalAffinity{};
        const bool originalAffinityKnown =
            sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
        const int originalMaskCount = originalAffinityKnown ? CPU_COUNT(&originalAffinity) : -1;
        // Wait for the target CPU even if it is currently hotplugged off.
        const ExclusivePinResult pin = pin_exclusive_with_wakeup(
            targetCpu, kExclusivePinWindowMs, &g_cancelSingleCoreSuite);
        const int pinErrno = pin.lastErrno;
        const int pinAttempts = pin.attempts;
        const int cpuAfterPin = pin.cpuAfterPin;
        const int maskCountAfterPin = pin.maskCountAfterPin;
        const bool pinSucceeded = pin.pinned && thread_is_pinned_exclusively_to(targetCpu);
        bool cancelled = pin.cancelled;

        std::ostringstream json;
        json << "{\"targetCpu\":" << targetCpu
             << ",\"threadsUsed\":1"
             << ",\"cpuListSource\":\"" << cpuListSource << "\""
             << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
             << ",\"originalAffinityMaskCount\":" << originalMaskCount
             << ",\"pinAttempts\":" << pinAttempts
             << ",\"pinErrno\":" << pinErrno
             << ",\"executionCpuAfterPin\":" << cpuAfterPin
             << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
             << ",\"wakeLoadUsed\":" << (pin.wakeLoadUsed ? "true" : "false")
             << ",\"pinWaitMs\":" << pin.waitedMs
             << ",\"results\":[";

        bool allLanesValid = pinSucceeded;
        bool firstLane = true;
        bool stopAfterFailure = !pinSucceeded || cancelled;
        for (int workloadId = 0; workloadId < kCpuSuiteWorkloadCount; ++workloadId) {
            if (!firstLane) json << ",";
            firstLane = false;

            if (stopAfterFailure) {
                json << "{\"workloadId\":" << workloadId
                     << ",\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                     << ",\"threadsUsed\":1,\"executionCpu\":-1"
                     << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                     << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                     << ",\"affinityMaskCountAtWarmupEnd\":-1"
                     << ",\"affinityMaskCountAtMeasureStart\":-1"
                     << ",\"affinityMaskCountAtMeasureEnd\":-1"
                     << ",\"pinAttempts\":" << pinAttempts
                     << ",\"pinErrno\":" << pinErrno
                     << ",\"error\":\"" << (cancelled ? "cancelled" :
                            (pinSucceeded ? "not_run_after_affinity_loss" : "exclusive_affinity_not_obtained")) << "\"}";
                allLanesValid = false;
                continue;
            }

            const int laneProgressBase = workloadId * 1000;
            g_singleCoreSuiteProgressPermille.store(laneProgressBase, std::memory_order_release);
            const bool hasCooldown = workloadId < kCpuSuiteWorkloadCount - 1 && interTestCooldown > 0;
            const int laneProgressSpan = hasCooldown ? 900 : 1000;
            const int laneTotalMs = std::max(1, warmup + duration);
            const int warmupProgressSpan = (warmup * laneProgressSpan) / laneTotalMs;
            const int measurementProgressSpan = laneProgressSpan - warmupProgressSpan;
            CpuSuiteWorkload prepared(workloadId, static_cast<uint64_t>(workloadId + 1));
            int cpuAtWarmupStart = -1;
            int cpuAtWarmupEnd = -1;
            int maskCountAtWarmupEnd = -1;
            int cpuAtMeasureStart = -1;
            int cpuAtMeasureEnd = -1;
            int maskCountAtMeasureStart = -1;
            int maskCountAtMeasureEnd = -1;
            bool warmupPlacementOk = single_worker_placement_ok(
                targetCpu, &cpuAtWarmupStart, nullptr);
            bool measurementPlacementOk = false;
            bool laneCancelled = false;
            uint64_t completedUnits = 0;
            double elapsedSeconds = 0.0;
            const char* laneError = "";

            if (warmupPlacementOk) {
                bool warmupRunOk = true;
                const auto warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
                (void)run_until_with_placement_checks(
                    prepared, warmupEnd, targetCpu, warmupRunOk, laneCancelled,
                    cpuAtWarmupEnd, maskCountAtWarmupEnd,
                    laneProgressBase, warmupProgressSpan);
                warmupPlacementOk = warmupRunOk && !laneCancelled &&
                    single_worker_placement_ok(targetCpu, &cpuAtWarmupEnd, &maskCountAtWarmupEnd);
            } else {
                laneError = "affinity_not_exclusive_at_warmup_start";
            }
            if (laneCancelled) laneError = "cancelled";
            if (!warmupPlacementOk && laneError[0] == '\0')
                laneError = "affinity_lost_during_warmup";

            if (warmupPlacementOk) {
                measurementPlacementOk = single_worker_placement_ok(
                    targetCpu, &cpuAtMeasureStart, &maskCountAtMeasureStart);
                if (!measurementPlacementOk) laneError = "affinity_not_exclusive_at_measure_start";
            }

            if (measurementPlacementOk) {
                bool measurementRunOk = true;
                const auto measurementStart = Clock::now();
                const auto measurementEnd = measurementStart + std::chrono::milliseconds(duration);
                completedUnits = run_until_with_placement_checks(
                    prepared, measurementEnd, targetCpu, measurementRunOk, laneCancelled,
                    cpuAtMeasureEnd, maskCountAtMeasureEnd,
                    laneProgressBase + warmupProgressSpan, measurementProgressSpan);
                elapsedSeconds = std::chrono::duration<double>(Clock::now() - measurementStart).count();
                measurementPlacementOk = measurementRunOk && !laneCancelled &&
                    single_worker_placement_ok(targetCpu, &cpuAtMeasureEnd, &maskCountAtMeasureEnd);
                if (!measurementPlacementOk && laneCancelled) laneError = "cancelled";
                else if (!measurementPlacementOk) laneError = "placement_changed_during_workload";
            }

            const bool laneValid = pinSucceeded && warmupPlacementOk &&
                measurementPlacementOk && completedUnits > 0 && elapsedSeconds > 0.0;
            if (!laneValid) {
                allLanesValid = false;
                stopAfterFailure = true;
            } else if (!hasCooldown) {
                g_singleCoreSuiteProgressPermille.store(
                    laneProgressBase + 1000, std::memory_order_release);
            }
            const double throughput = elapsedSeconds > 0.0
                ? static_cast<double>(completedUnits) / elapsedSeconds : 0.0;
            json << std::fixed << std::setprecision(6)
                 << "{\"workloadId\":" << workloadId
                 << ",\"ok\":" << (laneValid ? "true" : "false")
                 << ",\"throughput\":" << throughput
                 << ",\"affinityApplied\":" << (laneValid ? "true" : "false")
                 << ",\"threadsUsed\":1"
                 << ",\"executionCpu\":" << cpuAtMeasureStart
                 << ",\"executionCpus\":[" << (cpuAtMeasureStart >= 0 ? std::to_string(cpuAtMeasureStart) : "") << "]"
                 << ",\"executionCpusEnd\":[" << (cpuAtMeasureEnd >= 0 ? std::to_string(cpuAtMeasureEnd) : "") << "]"
                 << ",\"warmupCpusEnd\":[" << (cpuAtWarmupEnd >= 0 ? std::to_string(cpuAtWarmupEnd) : "") << "]"
                 << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                 << ",\"affinityMaskCountAtWarmupEnd\":" << maskCountAtWarmupEnd
                 << ",\"affinityMaskCountAtMeasureStart\":" << maskCountAtMeasureStart
                 << ",\"affinityMaskCountAtMeasureEnd\":" << maskCountAtMeasureEnd
                 << ",\"pinAttempts\":" << pinAttempts
                 << ",\"pinErrno\":" << pinErrno
                 << ",\"elapsedSeconds\":" << elapsedSeconds
                 << ",\"error\":\"" << laneError << "\"}";

            if (laneValid && hasCooldown) {
                const auto cooldownStart = Clock::now();
                const auto cooldownEnd = cooldownStart + std::chrono::milliseconds(interTestCooldown);
                bool cooldownPlacementOk = true;
                while (Clock::now() < cooldownEnd) {
                    if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
                        cancelled = true;
                        break;
                    }
                    int observedCpu = -1;
                    int observedMask = -1;
                    if (!single_worker_placement_ok(targetCpu, &observedCpu, &observedMask)) {
                        cooldownPlacementOk = false;
                        break;
                    }
                    const double cooldownElapsedMs =
                        std::chrono::duration<double, std::milli>(Clock::now() - cooldownStart).count();
                    const double fraction = std::clamp(
                        cooldownElapsedMs / static_cast<double>(interTestCooldown), 0.0, 1.0);
                    g_singleCoreSuiteProgressPermille.store(
                        laneProgressBase + 900 + static_cast<int>(fraction * 100.0),
                        std::memory_order_release);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                if (!cooldownPlacementOk) {
                    allLanesValid = false;
                    stopAfterFailure = true;
                } else if (!cancelled) {
                    g_singleCoreSuiteProgressPermille.store(
                        laneProgressBase + 1000, std::memory_order_release);
                }
            }
        }
        const bool suiteOk = allLanesValid && !cancelled &&
            !g_cancelSingleCoreSuite.load(std::memory_order_acquire);
        if (suiteOk) {
            g_singleCoreSuiteProgressPermille.store(kCpuSuiteWorkloadCount * 1000, std::memory_order_release);
        }
        json << "],\"cancelled\":" << (cancelled || g_cancelSingleCoreSuite.load(std::memory_order_acquire) ? "true" : "false")
             << ",\"ok\":" << (suiteOk ? "true" : "false") << "}";
        resultJson = json.str();
    });
    worker.join();
    return resultJson;
}

} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(
    JNIEnv* env, jobject, jint workload, jint requestedThreads, jint warmupMs, jint durationMs, jint targetCpu) {
    (void)requestedThreads; // Multi-core worker count comes from /possible.
    if (workload < 0 || workload >= kCpuSuiteWorkloadCount) {
        return env->NewStringUTF("{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"error\":\"invalid_workload_id\"}");
    }

    const bool multiCore = targetCpu < 0;
    std::vector<int> cpus;
    const char* cpuListSource = multiCore ? "possible" : "possible_selected";
    std::vector<int> possibleCpus;
    const bool possibleListKnown =
        read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus);
    if (!possibleListKnown) {
        possibleCpus = discover_present_cpus().ids;
        cpuListSource = multiCore ? "present_fallback" : "present_fallback_selected";
    }

    if (!multiCore) {
        if (std::find(possibleCpus.begin(), possibleCpus.end(), targetCpu) == possibleCpus.end()) {
            return env->NewStringUTF(
                "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
                "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
                "\"warmupCpusEnd\":[],\"error\":\"selected_cpu_not_possible\"}");
        }
        const std::string result = run_single_core_workload_json(
            workload, targetCpu, warmupMs, durationMs, cpuListSource);
        return env->NewStringUTF(result.c_str());
    }

    // One worker per possible CPU that is physically present. 'possible' can
    // list CPU IDs that do not exist on this SoC; those could never be woken.
    const CpuInventorySource present = discover_present_cpus();
    if (present.presenceKnown && !present.ids.empty()) {
        std::vector<int> filtered;
        for (int cpu : possibleCpus)
            if (std::binary_search(present.ids.begin(), present.ids.end(), cpu)) filtered.push_back(cpu);
        if (!filtered.empty()) cpus = filtered;
        else cpus = possibleCpus;
    } else {
        cpus = possibleCpus;
    }
    if (cpus.empty()) {
        return env->NewStringUTF(
            "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
            "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
            "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
            "\"error\":\"no_possible_cpus\"}");
    }
    if (cpus.size() > static_cast<size_t>(CPU_SETSIZE)) {
        return env->NewStringUTF(
            "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
            "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
            "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
            "\"error\":\"possible_cpu_count_exceeds_cpu_setsize\"}");
    }

    const int candidates = static_cast<int>(cpus.size());
    std::atomic<uint64_t> total{0};
    std::atomic<int> ready{0};
    std::atomic<int> activationPinned{0};
    std::atomic<int> activationAck{0};
    std::atomic<int> warmupReady{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> stopActivation{false};
    std::atomic<bool> beginWarmup{false};
    std::atomic<bool> abortRun{false};
    std::atomic<bool> beginMeasure{false};
    std::vector<char> pinnedFlag(static_cast<size_t>(candidates), 0);
    std::vector<int> pinErrnos(static_cast<size_t>(candidates), 0);
    std::vector<char> lostFlag(static_cast<size_t>(candidates), 0);
    std::vector<int> observedCpus(static_cast<size_t>(candidates), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(candidates), -1);
    std::vector<int> observedWarmupEnd(static_cast<size_t>(candidates), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(candidates));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(candidates));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(candidates));
    Clock::time_point warmupEnd;
    Clock::time_point end;

    // Activation: every worker runs its workload while retrying its pin, so
    // hotplug governors see all-core demand and online parked cores. Stop as
    // soon as every core is pinned; otherwise keep waiting after the minimum
    // window while cores are still coming online, up to a hard cap. Cores
    // that never come online are excluded and reported instead of failing
    // the whole run.
    constexpr int kActivationMinMs = 4000;  // only reached when some core is still offline
    constexpr int kActivationSettleMs = 1000;
    constexpr int kActivationMaxMs = 8000;
    constexpr int activationSliceMs = 25;
    constexpr int pinRetryMs = 50;

    for (int t = 0; t < candidates; ++t) {
        const int requestedCpu = cpus[static_cast<size_t>(t)];
        pool.emplace_back([&, t, requestedCpu]() {
            const size_t slot = static_cast<size_t>(t);
            CpuSuiteWorkload prepared(workload, static_cast<uint64_t>(t + 1));
            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire))
                std::this_thread::yield();

            bool pinned = false;
            auto nextPinAttempt = Clock::now();
            while (!stopActivation.load(std::memory_order_acquire)) {
                const auto now = Clock::now();
                if (!pinned && now >= nextPinAttempt) {
                    errno = 0;
                    pinned = pin_thread(requestedCpu);
                    if (!pinned) pinErrnos[slot] = errno;
                    nextPinAttempt = now + std::chrono::milliseconds(pinRetryMs);
                    if (pinned) {
                        pinErrnos[slot] = 0;
                        activationPinned.fetch_add(1, std::memory_order_release);
                    }
                }
                (void)prepared.runUntil(Clock::now() + std::chrono::milliseconds(activationSliceMs));
            }
            pinnedFlag[slot] = pinned ? 1 : 0;
            activationAck.fetch_add(1, std::memory_order_acq_rel);
            // Unpinned workers leave so they cannot steal time from measured cores.
            if (!pinned) return;

            while (!beginWarmup.load(std::memory_order_acquire))
                std::this_thread::yield();
            if (abortRun.load(std::memory_order_acquire)) return;

            (void)prepared.runUntil(warmupEnd);
            observedWarmupEnd[slot] = sched_getcpu();
            warmupReady.fetch_add(1, std::memory_order_release);

            while (!beginMeasure.load(std::memory_order_acquire))
                std::this_thread::yield();
            observedCpus[slot] = sched_getcpu();
            workerStarts[slot] = Clock::now();
            total.fetch_add(prepared.runUntil(end), std::memory_order_relaxed);
            observedCpusEnd[slot] = sched_getcpu();
            workerEnds[slot] = Clock::now();
            // If the core was hotplugged out mid-run the kernel migrated this
            // thread and widened its mask; the measurement is contaminated.
            if (observedWarmupEnd[slot] != requestedCpu || observedCpus[slot] != requestedCpu ||
                observedCpusEnd[slot] != requestedCpu || !thread_is_pinned_exclusively_to(requestedCpu))
                lostFlag[slot] = 1;
        });
    }

    while (ready.load(std::memory_order_acquire) < candidates)
        std::this_thread::yield();
    const auto activationStart = Clock::now();
    beginActivation.store(true, std::memory_order_release);
    int lastPinned = 0;
    auto lastPinChange = activationStart;
    while (true) {
        const int pinnedNow = activationPinned.load(std::memory_order_acquire);
        const auto now = Clock::now();
        if (pinnedNow >= candidates) break;
        if (pinnedNow != lastPinned) {
            lastPinned = pinnedNow;
            lastPinChange = now;
        }
        const auto elapsed = now - activationStart;
        if (elapsed >= std::chrono::milliseconds(kActivationMaxMs)) break;
        if (elapsed >= std::chrono::milliseconds(kActivationMinMs) &&
            now - lastPinChange >= std::chrono::milliseconds(kActivationSettleMs)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    stopActivation.store(true, std::memory_order_release);
    while (activationAck.load(std::memory_order_acquire) < candidates)
        std::this_thread::yield();
    const int activationMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - activationStart).count());

    std::vector<int> active;       // indices into cpus
    std::vector<int> unavailable;  // CPU IDs that never accepted affinity
    for (int t = 0; t < candidates; ++t) {
        if (pinnedFlag[static_cast<size_t>(t)]) active.push_back(t);
        else unavailable.push_back(cpus[static_cast<size_t>(t)]);
    }

    auto writeIntList = [](std::ostringstream& out, const std::vector<int>& values) {
        for (size_t i = 0; i < values.size(); ++i) {
            if (i) out << ",";
            out << values[i];
        }
    };
    auto writeCommon = [&](std::ostringstream& out) {
        out << ",\"activationMs\":" << activationMs
            << ",\"cpuListSource\":\"" << cpuListSource << "\""
            << ",\"requestedCpus\":[";
        writeIntList(out, cpus);
        out << "],\"unavailableCpus\":[";
        writeIntList(out, unavailable);
        out << "],\"unavailablePinErrnos\":[";
        bool first = true;
        for (int t = 0; t < candidates; ++t) {
            if (pinnedFlag[static_cast<size_t>(t)]) continue;
            if (!first) out << ",";
            first = false;
            out << pinErrnos[static_cast<size_t>(t)];
        }
        out << "],\"degraded\":" << (unavailable.empty() ? "false" : "true");
    };

    if (active.empty()) {
        abortRun.store(true, std::memory_order_release);
        beginWarmup.store(true, std::memory_order_release);
        for (auto& worker : pool) worker.join();
        std::ostringstream failure;
        failure << "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                << ",\"threadsUsed\":0";
        writeCommon(failure);
        failure << ",\"executionCpu\":-1,\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[]"
                << ",\"warmupCpusEnd\":[],\"error\":\"no_cpu_could_be_activated\"}";
        const std::string result = failure.str();
        return env->NewStringUTF(result.c_str());
    }

    const int threads = static_cast<int>(active.size());
    const int warmup = std::max(0, std::min(4000, static_cast<int>(warmupMs)));
    const int duration = std::max(2000, std::min(15000, static_cast<int>(durationMs)));
    warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
    beginWarmup.store(true, std::memory_order_release);
    while (warmupReady.load(std::memory_order_acquire) < threads)
        std::this_thread::yield();
    end = Clock::now() + std::chrono::milliseconds(duration);
    beginMeasure.store(true, std::memory_order_release);
    for (auto& worker : pool) worker.join();

    std::vector<int> targetCpus, execStart, execEnd, warmEnd, lost;
    auto firstStart = workerStarts[static_cast<size_t>(active.front())];
    auto lastEnd = workerEnds[static_cast<size_t>(active.front())];
    for (int t : active) {
        const size_t slot = static_cast<size_t>(t);
        targetCpus.push_back(cpus[slot]);
        execStart.push_back(observedCpus[slot]);
        execEnd.push_back(observedCpusEnd[slot]);
        warmEnd.push_back(observedWarmupEnd[slot]);
        if (lostFlag[slot]) lost.push_back(cpus[slot]);
        firstStart = std::min(firstStart, workerStarts[slot]);
        lastEnd = std::max(lastEnd, workerEnds[slot]);
    }
    const double seconds = std::chrono::duration<double>(lastEnd - firstStart).count();
    const double throughput = seconds <= 0.0
        ? 0.0 : static_cast<double>(total.load(std::memory_order_relaxed)) / seconds;
    const bool placementOk = lost.empty();
    const char* error = !placementOk ? "cpu_went_offline_during_run" : "";

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << ((placementOk && total.load() > 0) ? "true" : "false")
         << ",\"throughput\":" << throughput
         << ",\"affinityApplied\":" << (placementOk ? "true" : "false")
         << ",\"threadsUsed\":" << threads;
    writeCommon(json);
    json << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration
         << ",\"executionCpu\":" << execStart.front()
         << ",\"targetCpus\":[";
    writeIntList(json, targetCpus);
    json << "],\"executionCpus\":[";
    writeIntList(json, execStart);
    json << "],\"executionCpusEnd\":[";
    writeIntList(json, execEnd);
    json << "],\"warmupCpusEnd\":[";
    writeIntList(json, warmEnd);
    json << "],\"lostCpus\":[";
    writeIntList(json, lost);
    json << "],\"elapsedSeconds\":" << seconds
         << ",\"error\":\"" << error << "\"}";
    const std::string result = json.str();
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_runSingleCoreSuite(
    JNIEnv* env, jobject, jint targetCpu, jint warmupMs, jint durationMs, jint interTestCooldownMs) {
    g_singleCoreSuiteProgressPermille.store(0, std::memory_order_release);
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return env->NewStringUTF(
            "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"invalid_target_cpu\"}");
    }

    std::vector<int> possibleCpus;
    const char* source = "possible_selected";
    if (!read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus)) {
        possibleCpus = discover_present_cpus().ids;
        source = "present_fallback_selected";
    }
    if (std::find(possibleCpus.begin(), possibleCpus.end(), targetCpu) == possibleCpus.end()) {
        return env->NewStringUTF(
            "{\"ok\":false,\"targetCpu\":-1,\"threadsUsed\":1,\"results\":[],\"error\":\"selected_cpu_not_possible\"}");
    }

    const std::string result = run_single_core_suite_json(
        targetCpu, warmupMs, durationMs, interTestCooldownMs, source);
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT void JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_beginSingleCoreSuite(
    JNIEnv*, jobject) {
    g_cancelSingleCoreSuite.store(false, std::memory_order_release);
    g_singleCoreSuiteProgressPermille.store(0, std::memory_order_release);
}

extern "C" JNIEXPORT jint JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_getSingleCoreSuiteProgress(
    JNIEnv*, jobject) {
    return static_cast<jint>(g_singleCoreSuiteProgressPermille.load(std::memory_order_acquire));
}

extern "C" JNIEXPORT void JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_cancelSingleCoreSuite(
    JNIEnv*, jobject) {
    g_cancelSingleCoreSuite.store(true, std::memory_order_release);
}

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_profileCore(
    JNIEnv* env, jobject, jint cpu, jint warmupMs, jint sampleMs, jint repetitions) {
    // Profile on a dedicated native thread. The calling Java executor thread
    // must never inherit a per-core affinity mask, even if restoration fails
    // because a CPU goes offline while the probe is running.
    std::string result;
    std::thread profiler([&]() {
        result = run_core_probe_json(cpu, warmupMs, sampleMs, repetitions);
    });
    profiler.join();
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_profileAllPossibleCores(
    JNIEnv* env, jobject, jint warmupMs, jint sampleMs, jint repetitions, jint activationMs) {
    std::vector<int> possibleCpus;
    const char* source = "possible";
    if (!read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus)) {
        source = "present_fallback";
        const CpuInventorySource present = discover_present_cpus();
        possibleCpus = present.ids;
    }
    const std::string result = run_simultaneous_core_prebench_json(
        possibleCpus, warmupMs, sampleMs, repetitions, activationMs, source);
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_getMemoryInfo(JNIEnv* env, jobject) {
    const uint64_t totalRam = read_total_ram_bytes();
    const uint64_t largestCache = read_largest_cpu_cache_bytes();
    const uint64_t recommended = recommended_stream_array_bytes();

    char result[256];
    std::snprintf(result, sizeof(result),
                  "{\"totalRamBytes\":%llu,\"largestCpuCacheBytes\":%llu,"
                  "\"recommendedArrayBytes\":%llu}",
                  static_cast<unsigned long long>(totalRam),
                  static_cast<unsigned long long>(largestCache),
                  static_cast<unsigned long long>(recommended));
    return env->NewStringUTF(result);
}

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_runMemoryWorkload(
    JNIEnv* env, jobject, jint kernel, jint requestedThreads, jint durationMs,
    jint targetCpu, jlong arrayBytes) {
    const std::string result = run_memory_benchmark_json(
        kernel, requestedThreads, durationMs, targetCpu,
        arrayBytes > 0 ? static_cast<uint64_t>(arrayBytes) : 0ULL);
    return env->NewStringUTF(result.c_str());
}
