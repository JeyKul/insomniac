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
#include <sys/auxv.h>
// Resolves to the zlib 1.3.1 copy in third_party/zlib (built with Z_PREFIX so
// it can never bind to the device's system libz).
#include <zlib.h>
#include "aes_accel.h"
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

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
// Process-wide sink that receives each worker's thread-local checksum once at
// the end of a run, so the optimizer can never discard measured work.
std::atomic<uint64_t> g_sink{0};
inline void publish_sink(uint64_t value) { g_sink.fetch_xor(value, std::memory_order_relaxed); }
std::atomic<bool> g_cancelSingleCoreSuite{false};
// Suite progress is expressed in permille-workload units: 0..10000 for ten lanes.
std::atomic<int> g_singleCoreSuiteProgressPermille{0};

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

    // Per-instance result sink. Each worker owns its workload instance, so
    // checksums are folded thread-locally and published once per run instead
    // of bouncing one shared atomic cache line between cores.
    uint64_t sink() const { return sink_; }

private:
    static constexpr size_t kDatasetBytes = 256U * 1024U;
    int id_;
    uint64_t seed_;
    uint64_t sink_ = 0;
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
            sink_ ^= result;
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
            sink_ ^= static_cast<uint64_t>(compressedBytes) ^ decodedBytes;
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
            sink_ ^= checksum;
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
            sink_ ^= checksumBits;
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
            sink_ ^= checksum;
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

// Portable fallback for CPUs without AES instructions (ARMv7 such as Krait,
// Cortex-A9/A15/A7, ARMv8 cores without the Crypto Extensions, 32-bit x86).
// Classic 32-bit T-table AES: four 1 KiB tables built once from the S-box,
// little-endian state columns, 16 table lookups per round. It needs only
// 32-bit loads, shifts and XORs, so it runs on any ARMv7 core (no NEON, no
// unaligned-access requirement: all byte <-> word moves go through memcpy).
struct AesTables {
    uint32_t te[4][256];
    AesTables() {
        for (int i = 0; i < 256; ++i) {
            const uint32_t s = kAesSbox[i];
            const uint32_t s2 = aes_xtime(static_cast<uint8_t>(s));
            const uint32_t s3 = s2 ^ s;
            // Column bytes for row 0..3: 02*s, 01*s, 01*s, 03*s (little-endian word).
            const uint32_t t0 = s2 | (s << 8U) | (s << 16U) | (s3 << 24U);
            te[0][i] = t0;
            te[1][i] = (t0 << 8U) | (t0 >> 24U);
            te[2][i] = (t0 << 16U) | (t0 >> 16U);
            te[3][i] = (t0 << 24U) | (t0 >> 8U);
        }
    }
};

const AesTables& aes_tables() {
    static const AesTables tables;
    return tables;
}

inline uint32_t aes_load32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;  // all supported Android ABIs are little-endian
}

void aes256_encrypt_block_tables(const AesTables& t, const uint8_t input[16],
                                 uint8_t output[16], const uint8_t roundKeys[240]) {
    uint32_t s0 = aes_load32(input) ^ aes_load32(roundKeys);
    uint32_t s1 = aes_load32(input + 4) ^ aes_load32(roundKeys + 4);
    uint32_t s2 = aes_load32(input + 8) ^ aes_load32(roundKeys + 8);
    uint32_t s3 = aes_load32(input + 12) ^ aes_load32(roundKeys + 12);
    const uint32_t (*te)[256] = t.te;
    for (int round = 1; round < 14; ++round) {
        const uint8_t* rk = roundKeys + round * 16;
        const uint32_t t0 = te[0][s0 & 0xffU] ^ te[1][(s1 >> 8U) & 0xffU] ^
                            te[2][(s2 >> 16U) & 0xffU] ^ te[3][s3 >> 24U] ^ aes_load32(rk);
        const uint32_t t1 = te[0][s1 & 0xffU] ^ te[1][(s2 >> 8U) & 0xffU] ^
                            te[2][(s3 >> 16U) & 0xffU] ^ te[3][s0 >> 24U] ^ aes_load32(rk + 4);
        const uint32_t t2 = te[0][s2 & 0xffU] ^ te[1][(s3 >> 8U) & 0xffU] ^
                            te[2][(s0 >> 16U) & 0xffU] ^ te[3][s1 >> 24U] ^ aes_load32(rk + 8);
        const uint32_t t3 = te[0][s3 & 0xffU] ^ te[1][(s0 >> 8U) & 0xffU] ^
                            te[2][(s1 >> 16U) & 0xffU] ^ te[3][s2 >> 24U] ^ aes_load32(rk + 12);
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    const uint8_t* rk = roundKeys + 14 * 16;
    const uint32_t o0 = (static_cast<uint32_t>(kAesSbox[s0 & 0xffU]) |
                         (static_cast<uint32_t>(kAesSbox[(s1 >> 8U) & 0xffU]) << 8U) |
                         (static_cast<uint32_t>(kAesSbox[(s2 >> 16U) & 0xffU]) << 16U) |
                         (static_cast<uint32_t>(kAesSbox[s3 >> 24U]) << 24U)) ^ aes_load32(rk);
    const uint32_t o1 = (static_cast<uint32_t>(kAesSbox[s1 & 0xffU]) |
                         (static_cast<uint32_t>(kAesSbox[(s2 >> 8U) & 0xffU]) << 8U) |
                         (static_cast<uint32_t>(kAesSbox[(s3 >> 16U) & 0xffU]) << 16U) |
                         (static_cast<uint32_t>(kAesSbox[s0 >> 24U]) << 24U)) ^ aes_load32(rk + 4);
    const uint32_t o2 = (static_cast<uint32_t>(kAesSbox[s2 & 0xffU]) |
                         (static_cast<uint32_t>(kAesSbox[(s3 >> 8U) & 0xffU]) << 8U) |
                         (static_cast<uint32_t>(kAesSbox[(s0 >> 16U) & 0xffU]) << 16U) |
                         (static_cast<uint32_t>(kAesSbox[s1 >> 24U]) << 24U)) ^ aes_load32(rk + 8);
    const uint32_t o3 = (static_cast<uint32_t>(kAesSbox[s3 & 0xffU]) |
                         (static_cast<uint32_t>(kAesSbox[(s0 >> 8U) & 0xffU]) << 8U) |
                         (static_cast<uint32_t>(kAesSbox[(s1 >> 16U) & 0xffU]) << 16U) |
                         (static_cast<uint32_t>(kAesSbox[s2 >> 24U]) << 24U)) ^ aes_load32(rk + 12);
    std::memcpy(output, &o0, 4);
    std::memcpy(output + 4, &o1, 4);
    std::memcpy(output + 8, &o2, 4);
    std::memcpy(output + 12, &o3, 4);
}

// ---------------------------------------------------------------------------
// AES implementation selection for CPU suite workload 2 (AES-256 CTR).
// ARMv8 CPUs with the Cryptography Extensions use AESE/AESMC, x86-64 CPUs with
// AES-NI use AESENC, and everything else (ARMv7 such as Krait/Cortex-A15, or
// ARMv8 parts shipped without the optional crypto unit) falls back to the
// portable software implementation above, as Geekbench does.
// ---------------------------------------------------------------------------
#ifndef AT_HWCAP2
#define AT_HWCAP2 26
#endif

// Test hook: -1 = automatic detection, 0 = force software.
std::atomic<int> g_aesImplementationOverride{-1};

int detect_aes_implementation_uncached() {
#if defined(INSOMNIAC_HAVE_AES_HW)
#  if defined(__aarch64__)
    constexpr unsigned long kHwcapAes = 1UL << 3;   // HWCAP_AES (arm64 uapi)
    if ((getauxval(AT_HWCAP) & kHwcapAes) != 0) return insomniac::kAesArmv8CryptoExtensions;
#  elif defined(__arm__)
    constexpr unsigned long kHwcap2Aes = 1UL << 0;  // HWCAP2_AES (arm uapi)
    if ((getauxval(AT_HWCAP2) & kHwcap2Aes) != 0) return insomniac::kAesArmv8CryptoExtensions;
#  elif defined(__x86_64__) || defined(__i386__)
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx) && (ecx & (1U << 25)) != 0 && (edx & (1U << 26)) != 0)
        return insomniac::kAesX86AesNi;
#  endif
#endif
    return insomniac::kAesSoftware;
}

int detect_aes_implementation() {
    const int forced = g_aesImplementationOverride.load(std::memory_order_relaxed);
    if (forced == insomniac::kAesSoftware) return insomniac::kAesSoftware;
    static const int detected = detect_aes_implementation_uncached();
    return detected;
}

const char* aes_implementation_name(int implementation) {
    switch (implementation) {
        case insomniac::kAesArmv8CryptoExtensions: return "ARMv8 Crypto Extensions";
        case insomniac::kAesX86AesNi: return "AES-NI";
        default: return "Software (T-table)";
    }
}

// Portable T-table AES-256 CTR with the exact counter layout used by the
// hardware kernels (aes_accel.h): nonce little-endian in bytes 0..7, counter
// big-endian in bytes 8..15.
void aes256_ctr_xor_software(const uint8_t roundKeys[240], uint64_t nonce, uint64_t counterBase,
                             const uint8_t* in, uint8_t* out, size_t blocks) {
    const AesTables& tables = aes_tables();
    uint8_t counter[16];
    uint8_t stream[16];
    for (int i = 0; i < 8; ++i) counter[i] = static_cast<uint8_t>(nonce >> (i * 8));
    for (size_t block = 0; block < blocks; ++block) {
        uint64_t value = counterBase + block;
        for (int i = 15; i >= 8; --i) {
            counter[i] = static_cast<uint8_t>(value);
            value >>= 8U;
        }
        aes256_encrypt_block_tables(tables, counter, stream, roundKeys);
        const size_t offset = block * 16U;
        for (size_t j = 0; j < 16; ++j) out[offset + j] = in[offset + j] ^ stream[j];
    }
}

void aes256_ctr_xor(int implementation, const uint8_t roundKeys[240], uint64_t nonce,
                    uint64_t counterBase, const uint8_t* in, uint8_t* out, size_t blocks) {
#if defined(INSOMNIAC_HAVE_AES_HW)
    if (implementation != insomniac::kAesSoftware) {
        insomniac::aes256_ctr_xor_hw(roundKeys, nonce, counterBase, in, out, blocks);
        return;
    }
#else
    (void)implementation;
#endif
    aes256_ctr_xor_software(roundKeys, nonce, counterBase, in, out, blocks);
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

    CpuSuiteWorkload(const CpuSuiteWorkload&) = delete;
    CpuSuiteWorkload& operator=(const CpuSuiteWorkload&) = delete;
    ~CpuSuiteWorkload() {
        if (deflaterReady_) deflateEnd(&deflater_);
        if (inflaterReady_) inflateEnd(&inflater_);
    }

    // Per-instance result sink (see CoreProfileWorkload::sink()).
    uint64_t sink() const { return sink_; }
    int aesImplementation() const { return aesImplementation_; }

private:
    int id_;
    uint64_t seed_;
    uint64_t sink_ = 0;
    static constexpr int kVideoWidth = 320;
    static constexpr int kVideoHeight = 176;
    static constexpr int kVideoFrameCount = 3;
    std::vector<uint8_t> videoReference_;
    std::vector<uint8_t> videoFrames_;

    // The route graph is built as adjacency lists during preparation and then
    // flattened into one CSR arc array. The timed solver resets capacities and
    // reuses preallocated buffers, so it performs no heap allocation and the
    // platform allocator (jemalloc/Scudo) is not part of the measurement.
    std::vector<std::vector<RouteEdge>> routeBuild_;
    std::vector<uint32_t> routeOffset_;
    std::vector<RouteEdge> routeArcs_;       // capacity = initial capacity; reverse = global arc index
    std::vector<int> routeCapacity_;
    std::vector<long long> routePotential_;
    std::vector<long long> routeDistance_;
    std::vector<int> routePreviousNode_;
    std::vector<uint32_t> routePreviousArc_;
    std::vector<std::pair<long long, int>> routeHeap_;
    int routeDemand_ = 12;

    // 64 KiB plaintext + 64 KiB ciphertext per worker stays cache-resident,
    // so hardware AES measures the crypto unit rather than DRAM bandwidth
    // when every core runs it at several GB/s.
    static constexpr size_t kAesBytes = 64U * 1024U;
    int aesImplementation_ = 0;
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
    // uses DEFLATE from the zlib 1.3.1 copy bundled with the app (built with
    // the app's own compiler flags), not the device's system libz, whose
    // version, SIMD paths and build options differ between Android releases
    // and vendor ROMs. One deflate and one inflate stream are created during
    // preparation and reset per iteration, so the timed loop performs no
    // allocation. Not XZ/LZMA and not SPEC source/data.
    std::vector<uint8_t> compressionInput_;
    std::vector<uint8_t> compressionOutput_;
    std::vector<uint8_t> compressionDecoded_;
    z_stream deflater_{};
    z_stream inflater_{};
    bool deflaterReady_ = false;
    bool inflaterReady_ = false;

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
                sink_ ^= encodeVideoFrame(source, frameNumber++);
                encodedPixels += pixels;
            }
        }
        return encodedPixels;
    }

    void addRouteEdge(int from, int to, int capacity, int cost) {
        RouteEdge forward{to, static_cast<int>(routeBuild_[static_cast<size_t>(to)].size()), capacity, cost};
        RouteEdge reverse{from, static_cast<int>(routeBuild_[static_cast<size_t>(from)].size()), 0, -cost};
        routeBuild_[static_cast<size_t>(from)].push_back(forward);
        routeBuild_[static_cast<size_t>(to)].push_back(reverse);
    }

    void prepareRouteNetwork() {
        constexpr int nodes = 160;
        routeBuild_.assign(nodes, {});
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

        // Flatten to CSR. Arc order inside each node is preserved exactly, so
        // the solver visits arcs, breaks ties and augments identically to the
        // 0.9.0 vector-of-vectors implementation.
        routeOffset_.assign(static_cast<size_t>(nodes) + 1U, 0U);
        for (int node = 0; node < nodes; ++node)
            routeOffset_[static_cast<size_t>(node) + 1U] = routeOffset_[static_cast<size_t>(node)] +
                static_cast<uint32_t>(routeBuild_[static_cast<size_t>(node)].size());
        routeArcs_.resize(routeOffset_.back());
        for (int node = 0; node < nodes; ++node) {
            const auto& edges = routeBuild_[static_cast<size_t>(node)];
            for (size_t local = 0; local < edges.size(); ++local) {
                RouteEdge arc = edges[local];
                arc.reverse = static_cast<int>(routeOffset_[static_cast<size_t>(arc.to)]) + arc.reverse;
                routeArcs_[routeOffset_[static_cast<size_t>(node)] + local] = arc;
            }
        }
        routeCapacity_.assign(routeArcs_.size(), 0);
        routePotential_.assign(static_cast<size_t>(nodes), 0);
        routeDistance_.assign(static_cast<size_t>(nodes), 0);
        routePreviousNode_.assign(static_cast<size_t>(nodes), 0);
        routePreviousArc_.assign(static_cast<size_t>(nodes), 0U);
        // Lazy-deletion Dijkstra pushes at most one entry per successful
        // relaxation (each arc relaxes at most once per search) plus the
        // source, so this reservation is never exceeded in the timed loop.
        routeHeap_.reserve(routeArcs_.size() + static_cast<size_t>(nodes) + 16U);
        routeBuild_.clear();
        routeBuild_.shrink_to_fit();
    }

    uint64_t solveMinCostFlow() {
        const int nodes = static_cast<int>(routeOffset_.size()) - 1;
        const int source = 0;
        const int sink = nodes - 1;
        const long long infinity = std::numeric_limits<long long>::max() / 4;
        const size_t arcCount = routeArcs_.size();
        for (size_t arc = 0; arc < arcCount; ++arc) routeCapacity_[arc] = routeArcs_[arc].capacity;
        std::fill(routePotential_.begin(), routePotential_.end(), 0LL);
        int flow = 0;
        long long totalCost = 0;

        // Same ordering as std::priority_queue<..., std::greater<>>, which is
        // specified in terms of push_heap/pop_heap on its container.
        using QueueItem = std::pair<long long, int>;
        const std::greater<QueueItem> later;
        while (flow < routeDemand_) {
            std::fill(routeDistance_.begin(), routeDistance_.end(), infinity);
            routeDistance_[static_cast<size_t>(source)] = 0;
            routeHeap_.clear();
            routeHeap_.push_back({0, source});
            std::push_heap(routeHeap_.begin(), routeHeap_.end(), later);
            while (!routeHeap_.empty()) {
                std::pop_heap(routeHeap_.begin(), routeHeap_.end(), later);
                const auto [dist, node] = routeHeap_.back();
                routeHeap_.pop_back();
                if (dist != routeDistance_[static_cast<size_t>(node)]) continue;
                const uint32_t first = routeOffset_[static_cast<size_t>(node)];
                const uint32_t last = routeOffset_[static_cast<size_t>(node) + 1U];
                for (uint32_t arc = first; arc < last; ++arc) {
                    if (routeCapacity_[arc] <= 0) continue;
                    const RouteEdge& edge = routeArcs_[arc];
                    const long long next = dist + edge.cost +
                        routePotential_[static_cast<size_t>(node)] - routePotential_[static_cast<size_t>(edge.to)];
                    if (next < routeDistance_[static_cast<size_t>(edge.to)]) {
                        routeDistance_[static_cast<size_t>(edge.to)] = next;
                        routePreviousNode_[static_cast<size_t>(edge.to)] = node;
                        routePreviousArc_[static_cast<size_t>(edge.to)] = arc;
                        routeHeap_.push_back({next, edge.to});
                        std::push_heap(routeHeap_.begin(), routeHeap_.end(), later);
                    }
                }
            }
            if (routeDistance_[static_cast<size_t>(sink)] == infinity) break;
            for (int node = 0; node < nodes; ++node)
                if (routeDistance_[static_cast<size_t>(node)] < infinity)
                    routePotential_[static_cast<size_t>(node)] += routeDistance_[static_cast<size_t>(node)];

            int augment = routeDemand_ - flow;
            for (int node = sink; node != source; node = routePreviousNode_[static_cast<size_t>(node)])
                augment = std::min(augment, routeCapacity_[routePreviousArc_[static_cast<size_t>(node)]]);
            for (int node = sink; node != source; node = routePreviousNode_[static_cast<size_t>(node)]) {
                const uint32_t arc = routePreviousArc_[static_cast<size_t>(node)];
                routeCapacity_[arc] -= augment;
                routeCapacity_[static_cast<size_t>(routeArcs_[arc].reverse)] += augment;
                totalCost += static_cast<long long>(augment) * routeArcs_[arc].cost;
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
            sink_ ^= result;
            ++solved;
        }
        return solved;
    }

    void prepareAes256() {
        std::array<uint8_t, 32> key{};
        for (size_t i = 0; i < key.size(); ++i)
            key[i] = static_cast<uint8_t>((seed_ >> ((i % 8U) * 8U)) + i * 31U + 0x5bU);
        aes256_expand_key(key.data(), aesRoundKeys_.data());
        aesImplementation_ = detect_aes_implementation();
        aesPlain_.resize(kAesBytes);
        aesCipher_.resize(kAesBytes);
        for (size_t i = 0; i < aesPlain_.size(); ++i)
            aesPlain_[i] = static_cast<uint8_t>((i * 197U + (i >> 5U) + seed_ * 3U) & 0xffU);
    }

    uint64_t runAes256(Clock::time_point end) {
        uint64_t encryptedBytes = 0;
        uint64_t pass = 0;
        constexpr size_t blocks = kAesBytes / 16U;
        while (Clock::now() < end) {
            aes256_ctr_xor(aesImplementation_, aesRoundKeys_.data(), seed_, seed_ + pass,
                           aesPlain_.data(), aesCipher_.data(), blocks);
            // Consume the whole ciphertext with an inexpensive, vectorisable
            // 64-bit fold. 0.9.0 used a serial byte-wise FNV-1a hash here,
            // which costs ~4 cycles/byte and would dominate hardware AES
            // (~1 cycle/byte or less).
            uint64_t fold = 0;
            uint64_t sum = 0;
            for (size_t offset = 0; offset < kAesBytes; offset += sizeof(uint64_t)) {
                uint64_t word = 0;
                std::memcpy(&word, aesCipher_.data() + offset, sizeof(word));
                fold ^= word;
                sum += word;
            }
            sink_ ^= fold ^ (sum * 0x9E3779B97F4A7C15ULL);
            encryptedBytes += kAesBytes;
            ++pass;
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
            sink_ ^= checksum;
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
            sink_ ^= stateBits;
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
            sink_ ^= checksum;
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
            sink_ ^= checksum;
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
        sink_ ^= checksum ^ residualBits;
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
        // Events are processed in fixed batches of 256 with ONE clock read per
        // batch. 0.9.0 read the clock on every event. Where the clock has no
        // vDSO fast path (32-bit ARM kernels before 4.1, 32-bit apps on arm64
        // kernels before 5.3, or a clocksource the vDSO cannot read) every
        // read is a system call, which penalised exactly those devices. A
        // batch is ~50-200 us, so the runner still rechecks placement and
        // cancellation often.
        constexpr uint32_t kEventBatch = 256;
        while (Clock::now() < end) {
            uint32_t batch = 0;
            while (batch < kEventBatch) {
                if (networkHeap_.empty()) resetNetworkScenario();
                if (!processNetworkEvent(delivered, totalLatency, checksum)) break;
                ++batch;
                ++eventsProcessed;
            }
            checksum ^= (eventsProcessed << 1U) ^ totalLatency ^ delivered;
            checksum *= 1099511628211ULL;
        }
        sink_ ^= checksum;
        return eventsProcessed;
    }

    void prepareCompressionInput() {
        constexpr size_t bytes = 768U * 1024U;
        compressionInput_.resize(bytes);
        compressionOutput_.resize(static_cast<size_t>(compressBound(static_cast<uLong>(bytes))));
        compressionDecoded_.resize(bytes);
        // Same parameters compress2(..., Z_BEST_COMPRESSION) uses internally:
        // deflateInit -> windowBits 15, memLevel 8, default strategy.
        deflaterReady_ = deflateInit(&deflater_, Z_BEST_COMPRESSION) == Z_OK;
        inflaterReady_ = inflateInit(&inflater_) == Z_OK;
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
        if (!deflaterReady_ || !inflaterReady_) return 0;
        const uInt inputBytes = static_cast<uInt>(compressionInput_.size());
        uint64_t processedBytes = 0;
        while (Clock::now() < end) {
            if (deflateReset(&deflater_) != Z_OK) break;
            deflater_.next_in = const_cast<Bytef*>(compressionInput_.data());
            deflater_.avail_in = inputBytes;
            deflater_.next_out = compressionOutput_.data();
            deflater_.avail_out = static_cast<uInt>(compressionOutput_.size());
            if (deflate(&deflater_, Z_FINISH) != Z_STREAM_END) break;
            const size_t compressedBytes = static_cast<size_t>(deflater_.total_out);

            if (inflateReset(&inflater_) != Z_OK) break;
            inflater_.next_in = compressionOutput_.data();
            inflater_.avail_in = static_cast<uInt>(compressedBytes);
            inflater_.next_out = compressionDecoded_.data();
            inflater_.avail_out = static_cast<uInt>(compressionDecoded_.size());
            if (inflate(&inflater_, Z_FINISH) != Z_STREAM_END ||
                inflater_.total_out != static_cast<uLong>(inputBytes) ||
                std::memcmp(compressionInput_.data(), compressionDecoded_.data(), compressionInput_.size()) != 0)
                break;
            uint64_t checksum = 1469598103934665603ULL;
            const size_t stride = std::max<size_t>(1, compressedBytes / 4096U);
            for (size_t i = 0; i < compressedBytes; i += stride) {
                checksum ^= compressionOutput_[i];
                checksum *= 1099511628211ULL;
            }
            checksum ^= compressedBytes;
            sink_ ^= checksum;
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
    const uint64_t units = workload.runUntil(end);
    publish_sink(workload.sink());
    return units;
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

// ---------------------------------------------------------------------------
// Hotplug- and cpuset-tolerant CPU placement (0.9.3)
//
// Design rules:
//  * An online CPU is pinned with a single sched_setaffinity call. No load is
//    generated, so devices without hotplug (Exynos, core_ctl isolation, most
//    modern kernels) pay nothing.
//  * An offline CPU can only be brought online by the kernel's hotplug policy
//    (mpdecision, msm_hotplug, ...), which reacts to load. Only then is load
//    generated, and only the minimum: a low-power integer spin on the waiting
//    thread, plus extra low-power helper threads added one at a time while the
//    CPU stays offline. Everything stops the moment the pin succeeds.
//  * The kernel may legitimately break a pin later (CPU hot-unplugged during a
//    cooldown, cpuset change). That is no longer treated as a fatal error:
//    measurement runs in short slices, a slice whose placement changed is
//    discarded, the thread is re-pinned and measurement continues.
// ---------------------------------------------------------------------------
constexpr int kWakeBudgetMs = 4000;
constexpr int kWakeRampStepMs = 150;
constexpr int kWakeRetryMs = 10;
constexpr int kRestrictedGraceMs = 300;
constexpr int kPlacementSliceMs = 20;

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

bool cpu_currently_online(int cpu) {
    std::vector<int> online;
    if (read_cpu_list_file("/sys/devices/system/cpu/online", online))
        return std::binary_search(online.begin(), online.end(), cpu);
    if (cpu == 0) return true;
    char path[160];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
    long long value = -1;
    if (read_long_file(path, value)) return value == 1;
    return true;  // Unknown: the pin attempt itself is authoritative.
}

// CPUs the benchmark should use: physically present CPUs (which includes CPUs
// that are currently hot-unplugged), not 'possible', which on some kernels
// lists CPU IDs that do not exist on the SoC.
std::vector<int> benchmark_target_cpus(const char*& source) {
    std::vector<int> ids;
    if (read_cpu_list_file("/sys/devices/system/cpu/present", ids)) { source = "present"; return ids; }
    if (read_cpu_list_file("/sys/devices/system/cpu/possible", ids)) { source = "possible_fallback"; return ids; }
    ids = discover_present_cpus().ids;
    source = "inventory_fallback";
    return ids;
}

// Pin the calling thread to exactly one CPU. With waitForMigration, waits
// (yielding) until the thread is observed on that CPU.
bool try_pin_exclusive(int cpu, int& lastErrno, bool waitForMigration = true) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) { lastErrno = EINVAL; return false; }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    errno = 0;
    if (sched_setaffinity(0, sizeof(cpu_set_t), &set) != 0) {
        lastErrno = errno;
        return false;
    }
    lastErrno = 0;
    if (single_worker_placement_ok(cpu, nullptr, nullptr)) return true;
    if (!waitForMigration) return false;
    for (int check = 0; check < 50; ++check) {
        sched_yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (single_worker_placement_ok(cpu, nullptr, nullptr)) return true;
    }
    return false;
}

// Lowest-power way to look busy to a hotplug governor: a dependent integer
// multiply chain (low IPC, no SIMD/FP, no memory traffic).
uint64_t light_spin_until(Clock::time_point until, uint64_t state) {
    do {
        for (int i = 0; i < 2048; ++i)
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    } while (Clock::now() < until);
    return state;
}

struct WakeReport {
    bool pinned = false;
    bool restricted = false;
    bool cancelled = false;
    bool wasOffline = false;
    int attempts = 0;
    int lastErrno = 0;
    int helperThreads = 0;
    double wakeMs = 0.0;
};

WakeReport pin_with_minimal_wake(int cpu, int budgetMs, const std::atomic<bool>* cancel) {
    WakeReport report;
    const auto start = Clock::now();
    ++report.attempts;
    if (try_pin_exclusive(cpu, report.lastErrno)) {
        report.pinned = true;
        return report;
    }
    if (cpu < 0 || cpu >= CPU_SETSIZE) return report;

    const char* ignored = nullptr;
    const int maxHelpers = std::max(0, static_cast<int>(benchmark_target_cpus(ignored).size()) - 1);
    const auto deadline = start + std::chrono::milliseconds(std::max(0, budgetMs));
    std::atomic<bool> stopHelpers{false};
    std::vector<std::thread> helpers;
    auto nextHelperAt = start + std::chrono::milliseconds(kWakeRampStepMs);
    bool refusedWhileOnline = false;
    Clock::time_point refusedSince{};
    uint64_t spinState = static_cast<uint64_t>(cpu) * 0x9E3779B97F4A7C15ULL + 1U;

    while (true) {
        const auto now = Clock::now();
        if (cancel && cancel->load(std::memory_order_acquire)) { report.cancelled = true; break; }
        if (now >= deadline) break;
        const bool online = cpu_currently_online(cpu);
        if (!online) report.wasOffline = true;
        if (online && report.lastErrno == EINVAL) {
            // Online but refused: excluded by the app's cpuset. Allow a short
            // grace period (cpusets change right after focus transitions).
            if (!refusedWhileOnline) {
                refusedWhileOnline = true;
                refusedSince = now;
            } else if (now - refusedSince >= std::chrono::milliseconds(kRestrictedGraceMs)) {
                report.restricted = true;
                break;
            }
        } else {
            refusedWhileOnline = false;
        }
        if (!online && now >= nextHelperAt && static_cast<int>(helpers.size()) < maxHelpers) {
            const uint64_t seed = spinState ^ (helpers.size() + 1U);
            helpers.emplace_back([&stopHelpers, seed]() {
                uint64_t state = seed;
                while (!stopHelpers.load(std::memory_order_relaxed))
                    state = light_spin_until(Clock::now() + std::chrono::milliseconds(2), state);
                publish_sink(state);
            });
            nextHelperAt = now + std::chrono::milliseconds(kWakeRampStepMs);
        }
        const auto retryAt = std::min(deadline, now + std::chrono::milliseconds(kWakeRetryMs));
        if (!online) spinState = light_spin_until(retryAt, spinState);
        else std::this_thread::sleep_until(retryAt);
        ++report.attempts;
        if (try_pin_exclusive(cpu, report.lastErrno)) {
            report.pinned = true;
            break;
        }
    }
    stopHelpers.store(true, std::memory_order_relaxed);
    for (auto& helper : helpers) helper.join();
    report.helperThreads = static_cast<int>(helpers.size());
    publish_sink(spinState);
    report.wakeMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    return report;
}

// Multi-worker activation shared by the CPU multi-core runner, the startup
// prebench and the multi-core memory benchmark.
enum WorkerPinState : int {
    kPinPending = 0,
    kPinPinned = 1,
    kPinRestricted = 2,
    kPinUnavailable = 3,
};

struct ActivationShared {
    std::atomic<int> resolved{0};
    std::atomic<int> pinned{0};
    std::atomic<bool> stop{false};
    Clock::time_point deadline;
};

// Runs on each worker. Pins immediately when the CPU is online. Otherwise the
// worker keeps running `load(sliceEnd)` (its real workload, or a light spin)
// so the hotplug policy sees demand for every target CPU, retrying the pin
// every 25 ms until pinned, refused by the cpuset, or the activation ends.
// Already pinned workers also keep loading their CPU until all workers are
// resolved, so a hotplug governor does not unplug them meanwhile.
template <typename LoadFn>
int activation_pin(int cpu, ActivationShared& shared, LoadFn&& load) {
    int err = 0;
    int state = kPinPending;
    bool counted = false;
    bool refusedWhileOnline = false;
    Clock::time_point refusedSince{};
    if (try_pin_exclusive(cpu, err, false)) state = kPinPinned;
    while (true) {
        if (state != kPinPending && !counted) {
            if (state == kPinPinned) shared.pinned.fetch_add(1, std::memory_order_acq_rel);
            shared.resolved.fetch_add(1, std::memory_order_acq_rel);
            counted = true;
            if (state != kPinPinned) return state;
        }
        const auto now = Clock::now();
        if (shared.stop.load(std::memory_order_acquire) || now >= shared.deadline) break;
        // Pending workers load in 25 ms slices between pin retries. Workers that
        // are already pinned only keep their core busy until the phase stops,
        // so they check the stop flag every 2 ms: when every CPU is online the
        // whole activation costs a few milliseconds of load at most.
        load(std::min(shared.deadline,
                      now + std::chrono::milliseconds(state == kPinPinned ? 2 : 25)));
        if (state == kPinPending) {
            if (try_pin_exclusive(cpu, err, false)) {
                state = kPinPinned;
            } else if (err == EINVAL && cpu_currently_online(cpu)) {
                const auto t = Clock::now();
                if (!refusedWhileOnline) { refusedWhileOnline = true; refusedSince = t; }
                else if (t - refusedSince >= std::chrono::milliseconds(kRestrictedGraceMs)) state = kPinRestricted;
            } else {
                refusedWhileOnline = false;
            }
        }
    }
    if (state == kPinPending) {
        // One last attempt at the end of the activation window.
        if (try_pin_exclusive(cpu, err, false)) state = kPinPinned;
        else state = kPinUnavailable;
    }
    if (!counted) {
        if (state == kPinPinned) shared.pinned.fetch_add(1, std::memory_order_acq_rel);
        shared.resolved.fetch_add(1, std::memory_order_acq_rel);
    }
    return state;
}

// Main-thread side: wait until every worker is resolved (or the budget ends),
// then stop the activation phase immediately.
double await_activation(ActivationShared& shared, int workers) {
    const auto start = Clock::now();
    while (shared.resolved.load(std::memory_order_acquire) < workers && Clock::now() < shared.deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    shared.stop.store(true, std::memory_order_release);
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void append_int_array(std::ostringstream& out, const std::vector<int>& values) {
    out << "[";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out << ",";
        out << values[i];
    }
    out << "]";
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

struct MemoryArrays {
    void* mapping = nullptr;
    size_t mappingBytes = 0;
    float* a = nullptr;
    float* b = nullptr;
    float* c = nullptr;
    size_t elements = 0;

    bool allocate(size_t elementCount) {
        elements = elementCount;
        mappingBytes = elementCount * sizeof(float) * 3U;
        void* result = mmap(nullptr, mappingBytes, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (result == MAP_FAILED) { mapping = nullptr; return false; }
        mapping = result;
        a = static_cast<float*>(mapping);
        b = a + elements;
        c = b + elements;
        // First-touch initialisation outside the timed interval. Distinct,
        // non-constant data prevents constant folding.
        for (size_t i = 0; i < elements; ++i) {
            a[i] = 0.5f + static_cast<float>((i % 251U) + 1U) * 0.001f;
            b[i] = 1.0f + static_cast<float>((i % 127U) + 1U) * 0.002f;
            c[i] = 0.25f + static_cast<float>((i % 61U) + 1U) * 0.003f;
        }
        return true;
    }
    ~MemoryArrays() { if (mapping) munmap(mapping, mappingBytes); }
};

// Streams `begin..finish` repeatedly until `end`. Passes are batched so one
// batch moves at least ~1 MiB of logical traffic before the clock is read:
// with L1-sized arrays a single pass takes well under a microsecond, and a
// clock read per pass (0.9.0) distorted small-array bandwidth, badly so on
// kernels without a vDSO clock.
uint64_t stream_until(int kernel, float* a, float* b, float* c, size_t begin, size_t finish,
                      uint64_t bytesPerElement, Clock::time_point end) {
    const uint64_t passBytes = static_cast<uint64_t>(finish - begin) * bytesPerElement;
    if (passBytes == 0) return 0;
    const uint64_t repeats = std::max<uint64_t>(1, (1024ULL * 1024ULL) / passBytes);
    uint64_t bytes = 0;
    while (Clock::now() < end) {
        for (uint64_t r = 0; r < repeats; ++r) {
            execute_memory_kernel(kernel, a, b, c, begin, finish);
            // Prevent the optimizer from collapsing repeated streaming passes.
            memory_compiler_barrier();
        }
        bytes += passBytes * repeats;
    }
    return bytes;
}

std::string run_memory_benchmark_json(int kernel, int requestedThreads,
                                      int durationMs, int targetCpu,
                                      uint64_t requestedArrayBytes, bool perThreadArrays) {
    (void)requestedThreads;  // Multi-core memory uses every present CPU it can pin.
    const uint64_t bytesPerElement = memory_bytes_per_element(kernel);
    if (bytesPerElement == 0) return "{\"ok\":false,\"error\":\"invalid_kernel\"}";

    const uint64_t minArrayBytes = 4ULL * 1024ULL;
    const uint64_t maxArrayBytes = 32ULL * 1024ULL * 1024ULL;
    uint64_t arrayBytes = std::max(minArrayBytes, std::min(maxArrayBytes, requestedArrayBytes));
    arrayBytes = (arrayBytes / 64ULL) * 64ULL;
    const size_t elements = static_cast<size_t>(arrayBytes / sizeof(float));

    const char* source = "selected";
    std::vector<int> targets;
    if (targetCpu >= 0) targets.push_back(targetCpu);
    else targets = benchmark_target_cpus(source);
    if (targets.empty()) return "{\"ok\":false,\"error\":\"no_eligible_cpus\"}";
    const int workerCount = static_cast<int>(targets.size());

    // Shared mode (large-array STREAM): one set of arrays split between the
    // workers. Per-thread mode (cache sweep): every worker owns a private set
    // of arrays of the requested size, so each core works on the same
    // footprint in single- and multi-core runs.
    MemoryArrays shared;
    if (!perThreadArrays) {
        if (elements < static_cast<size_t>(workerCount) * 64ULL)
            return "{\"ok\":false,\"error\":\"invalid_working_set\"}";
        if (!shared.allocate(elements)) return "{\"ok\":false,\"error\":\"allocation_failed\"}";
        execute_memory_kernel(kernel, shared.a, shared.b, shared.c, 0, elements);
    }

    ActivationShared activation;
    std::atomic<int> ready{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> go{false};
    std::atomic<int> preparedCount{0};
    std::atomic<bool> allocationFailed{false};
    std::atomic<uint64_t> totalLogicalBytes{0};
    std::vector<int> pinState(static_cast<size_t>(workerCount), kPinPending);
    std::atomic<int> stateReady{0};
    std::vector<int> observedCpus(static_cast<size_t>(workerCount), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(workerCount), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(workerCount));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(workerCount));
    std::vector<std::pair<size_t, size_t>> ranges(static_cast<size_t>(workerCount), {0, 0});
    std::atomic<bool> rangesReady{false};
    std::atomic<int> placementEvents{0};
    WakeReport singleWake;
    Clock::time_point benchmarkEnd;
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(workerCount));

    for (int worker = 0; worker < workerCount; ++worker) {
        const int cpu = targets[static_cast<size_t>(worker)];
        workers.emplace_back([&, worker, cpu]() {
            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();
            int state = kPinPending;
            if (targetCpu >= 0) {
                singleWake = pin_with_minimal_wake(cpu, kWakeBudgetMs, nullptr);
                state = singleWake.pinned ? kPinPinned :
                        (singleWake.restricted ? kPinRestricted : kPinUnavailable);
                if (state == kPinPinned) activation.pinned.fetch_add(1, std::memory_order_acq_rel);
                activation.resolved.fetch_add(1, std::memory_order_acq_rel);
            } else {
                uint64_t spin = static_cast<uint64_t>(cpu) + 7U;
                state = activation_pin(cpu, activation, [&spin](Clock::time_point until) {
                    spin = light_spin_until(until, spin);
                });
                publish_sink(spin);
            }
            pinState[static_cast<size_t>(worker)] = state;
            stateReady.fetch_add(1, std::memory_order_release);
            while (!rangesReady.load(std::memory_order_acquire)) std::this_thread::yield();
            if (state != kPinPinned) return;

            MemoryArrays local;
            float* a = shared.a;
            float* b = shared.b;
            float* c = shared.c;
            size_t begin = ranges[static_cast<size_t>(worker)].first;
            size_t finish = ranges[static_cast<size_t>(worker)].second;
            if (perThreadArrays) {
                if (!local.allocate(elements)) allocationFailed.store(true, std::memory_order_release);
                else {
                    a = local.a; b = local.b; c = local.c;
                    begin = 0;
                    finish = elements;
                    execute_memory_kernel(kernel, a, b, c, begin, finish);
                }
            }
            preparedCount.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            if (allocationFailed.load(std::memory_order_acquire)) return;

            if (!single_worker_placement_ok(cpu, nullptr, nullptr)) {
                placementEvents.fetch_add(1, std::memory_order_relaxed);
                int err = 0;
                (void)try_pin_exclusive(cpu, err);
            }
            observedCpus[static_cast<size_t>(worker)] = sched_getcpu();
            workerStarts[static_cast<size_t>(worker)] = Clock::now();
            const uint64_t bytes = stream_until(kernel, a, b, c, begin, finish, bytesPerElement, benchmarkEnd);
            const float* observed = (kernel == 0 || kernel == 2) ? c : (kernel == 1 ? b : a);
            uint32_t bits = 0;
            if (begin < finish) std::memcpy(&bits, observed + begin, sizeof(bits));
            publish_sink(bits);
            observedCpusEnd[static_cast<size_t>(worker)] = sched_getcpu();
            workerEnds[static_cast<size_t>(worker)] = Clock::now();
            totalLogicalBytes.fetch_add(bytes, std::memory_order_relaxed);
        });
    }

    while (ready.load(std::memory_order_acquire) < workerCount) std::this_thread::yield();
    activation.deadline = Clock::now() + std::chrono::milliseconds(targetCpu >= 0 ? kWakeBudgetMs + 1000 : 3000);
    beginActivation.store(true, std::memory_order_release);
    const double activationMs = await_activation(activation, workerCount);
    // Every worker publishes its final pin state right after resolving.
    while (stateReady.load(std::memory_order_acquire) < workerCount) std::this_thread::yield();

    std::vector<int> usedCpus, usedWorkers, unavailable, restricted;
    for (int worker = 0; worker < workerCount; ++worker) {
        const int state = pinState[static_cast<size_t>(worker)];
        const int cpu = targets[static_cast<size_t>(worker)];
        if (state == kPinPinned) { usedCpus.push_back(cpu); usedWorkers.push_back(worker); }
        else if (state == kPinRestricted) restricted.push_back(cpu);
        else unavailable.push_back(cpu);
    }
    const int used = static_cast<int>(usedWorkers.size());
    if (!perThreadArrays && used > 0) {
        const size_t alignedChunk = (elements / (static_cast<size_t>(used) * 16ULL)) * 16ULL;
        for (int index = 0; index < used; ++index) {
            const size_t begin = alignedChunk * static_cast<size_t>(index);
            const size_t finish = index == used - 1 ? elements : begin + alignedChunk;
            ranges[static_cast<size_t>(usedWorkers[static_cast<size_t>(index)])] = {begin, finish};
        }
    }
    rangesReady.store(true, std::memory_order_release);
    while (preparedCount.load(std::memory_order_acquire) < used) std::this_thread::yield();
    benchmarkEnd = Clock::now() + std::chrono::milliseconds(std::max(250, durationMs));
    go.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();

    if (used == 0) {
        std::ostringstream failure;
        failure << "{\"ok\":false,\"error\":\""
                << (!restricted.empty() ? "target_cpu_restricted" : "cpu_could_not_be_brought_online") << "\"}";
        return failure.str();
    }
    if (allocationFailed.load()) return "{\"ok\":false,\"error\":\"allocation_failed\"}";

    Clock::time_point firstStart = workerStarts[static_cast<size_t>(usedWorkers.front())];
    Clock::time_point lastEnd = workerEnds[static_cast<size_t>(usedWorkers.front())];
    std::vector<int> startCpus, endCpus;
    for (int worker : usedWorkers) {
        firstStart = std::min(firstStart, workerStarts[static_cast<size_t>(worker)]);
        lastEnd = std::max(lastEnd, workerEnds[static_cast<size_t>(worker)]);
        startCpus.push_back(observedCpus[static_cast<size_t>(worker)]);
        endCpus.push_back(observedCpusEnd[static_cast<size_t>(worker)]);
    }
    const double elapsed = std::chrono::duration<double>(lastEnd - firstStart).count();
    const uint64_t logicalBytes = totalLogicalBytes.load(std::memory_order_relaxed);
    const double throughput = elapsed > 0.0 ? static_cast<double>(logicalBytes) / elapsed : 0.0;
    const uint64_t workingSet = arrayBytes * 3ULL * (perThreadArrays ? static_cast<uint64_t>(used) : 1ULL);

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"kernel\":\"" << memory_kernel_name(kernel) << "\""
         << ",\"throughputBytesPerSec\":" << throughput
         << ",\"logicalBytes\":" << logicalBytes
         << ",\"elapsedSeconds\":" << elapsed
         << ",\"arrayBytes\":" << arrayBytes
         << ",\"totalWorkingSetBytes\":" << workingSet
         << ",\"perThreadArrays\":" << (perThreadArrays ? "true" : "false")
         << ",\"threadsUsed\":" << used
         << ",\"coresExpected\":" << workerCount
         << ",\"cpuListSource\":\"" << source << "\""
         << ",\"activationMs\":" << activationMs
         << ",\"placementEvents\":" << placementEvents.load()
         << ",\"affinityApplied\":true"
         << ",\"tolerantPlacement\":true"
         << ",\"executionCpu\":" << startCpus.front()
         << ",\"targetCpus\":";
    append_int_array(json, usedCpus);
    json << ",\"executionCpus\":";
    append_int_array(json, startCpus);
    json << ",\"executionCpusEnd\":";
    append_int_array(json, endCpus);
    json << ",\"unavailableCpus\":";
    append_int_array(json, unavailable);
    json << ",\"restrictedCpus\":";
    append_int_array(json, restricted);
    json << "}";
    return json.str();
}

// ---------------------------------------------------------------------------
// Memory latency: dependent random pointer chase over one cache line per node.
// The chain is a single random cycle through every 64-byte line of the
// working set, so hardware prefetchers cannot predict it and each load waits
// for the previous one. Large sizes include TLB misses, as in other
// "full random" latency tests.
// ---------------------------------------------------------------------------
__attribute__((noinline)) void* chase_pointers(void* p, uint64_t blocksOf16) {
    while (blocksOf16-- > 0) {
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
        p = *static_cast<void**>(p); p = *static_cast<void**>(p);
    }
    return p;
}

std::string run_latency_json(int targetCpu, uint64_t requestedBytes) {
    constexpr uint64_t kLine = 64;
    const uint64_t bytes = std::max<uint64_t>(4096ULL,
        std::min<uint64_t>(512ULL * 1024ULL * 1024ULL, requestedBytes)) / kLine * kLine;
    std::string result;
    std::thread worker([&]() {
        WakeReport wake = pin_with_minimal_wake(targetCpu, kWakeBudgetMs, nullptr);
        if (!wake.pinned) {
            result = std::string("{\"ok\":false,\"error\":\"") +
                (wake.restricted ? "target_cpu_restricted" : "cpu_could_not_be_brought_online") + "\"}";
            return;
        }
        const size_t lines = static_cast<size_t>(bytes / kLine);
        void* mapping = mmap(nullptr, static_cast<size_t>(bytes), PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapping == MAP_FAILED) {
            result = "{\"ok\":false,\"error\":\"allocation_failed\"}";
            return;
        }
        char* base = static_cast<char*>(mapping);
        {
            // The engine is built with -fno-exceptions, so the temporary
            // permutation comes from mmap as well (failure is reported, not
            // aborted on).
            const size_t orderBytes = lines * sizeof(uint32_t);
            void* orderMapping = mmap(nullptr, orderBytes, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (orderMapping == MAP_FAILED) {
                munmap(mapping, static_cast<size_t>(bytes));
                result = "{\"ok\":false,\"error\":\"allocation_failed\"}";
                return;
            }
            uint32_t* order = static_cast<uint32_t*>(orderMapping);
            for (size_t i = 0; i < lines; ++i) order[i] = static_cast<uint32_t>(i);
            uint64_t state = 0x2545F4914F6CDD1DULL ^ bytes;
            for (size_t i = lines - 1; i > 0; --i) {
                state ^= state << 13U; state ^= state >> 7U; state ^= state << 17U;
                const size_t j = static_cast<size_t>(state % (i + 1));
                std::swap(order[i], order[j]);
            }
            for (size_t k = 0; k < lines; ++k) {
                void** node = reinterpret_cast<void**>(base + static_cast<size_t>(order[k]) * kLine);
                *node = base + static_cast<size_t>(order[(k + 1) % lines]) * kLine;
            }
            munmap(orderMapping, orderBytes);
        }
        void* p = base;
        // One untimed lap brings the working set into whatever level holds it.
        p = chase_pointers(p, std::max<uint64_t>(1, lines / 16U + 1U));

        double bestNs = std::numeric_limits<double>::max();
        uint64_t blocks = 4096;  // 65,536 loads
        int discarded = 0;
        int measuredRounds = 0;
        // Calibrate to ~12 ms, then keep the fastest of three ~40 ms rounds.
        for (int calibration = 0; calibration < 24; ++calibration) {
            const auto t0 = Clock::now();
            p = chase_pointers(p, blocks);
            const double seconds = std::chrono::duration<double>(Clock::now() - t0).count();
            if (seconds >= 0.012) {
                blocks = std::max<uint64_t>(1, static_cast<uint64_t>(blocks * (0.040 / seconds)));
                break;
            }
            blocks *= 2;
        }
        for (int attempt = 0; attempt < 8 && measuredRounds < 3; ++attempt) {
            if (!single_worker_placement_ok(targetCpu, nullptr, nullptr)) {
                ++discarded;
                WakeReport again = pin_with_minimal_wake(targetCpu, kWakeBudgetMs, nullptr);
                if (!again.pinned) break;
                continue;
            }
            const auto t0 = Clock::now();
            p = chase_pointers(p, blocks);
            const double seconds = std::chrono::duration<double>(Clock::now() - t0).count();
            if (!single_worker_placement_ok(targetCpu, nullptr, nullptr)) { ++discarded; continue; }
            bestNs = std::min(bestNs, seconds * 1.0e9 / static_cast<double>(blocks * 16ULL));
            ++measuredRounds;
        }
        publish_sink(reinterpret_cast<uintptr_t>(p));
        munmap(mapping, static_cast<size_t>(bytes));
        if (measuredRounds == 0) {
            result = "{\"ok\":false,\"error\":\"placement_unstable\"}";
            return;
        }
        std::ostringstream json;
        json << std::fixed << std::setprecision(4)
             << "{\"ok\":true,\"kernel\":\"LATENCY\""
             << ",\"arrayBytes\":" << bytes
             << ",\"totalWorkingSetBytes\":" << bytes
             << ",\"latencyNs\":" << bestNs
             << ",\"loadsPerRound\":" << blocks * 16ULL
             << ",\"rounds\":" << measuredRounds
             << ",\"discardedRounds\":" << discarded
             << ",\"threadsUsed\":1,\"affinityApplied\":true,\"tolerantPlacement\":true"
             << ",\"targetWasOffline\":" << (wake.wasOffline ? "true" : "false")
             << ",\"executionCpu\":" << targetCpu
             << ",\"targetCpus\":[" << targetCpu << "]"
             << ",\"executionCpus\":[" << targetCpu << "]"
             << ",\"executionCpusEnd\":[" << targetCpu << "]}";
        result = json.str();
    });
    worker.join();
    return result;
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
    // inside the app's cpuset and reject system/cgroup-restricted CPUs. An
    // offline (hot-unplugged) CPU is woken with the minimal-load procedure.
    if (!pin_with_minimal_wake(cpu, kWakeBudgetMs, nullptr).pinned) {
        sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
        return "{\"ok\":false,\"error\":\"pin_failed\"}";
    }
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
        int pinState = kPinPending;
        CoreProbeMetrics metrics;
    };
    std::vector<WorkerResult> results(possibleCpus.size());
    std::vector<std::thread> workers;
    workers.reserve(possibleCpus.size());
    std::atomic<size_t> ready{0};
    std::atomic<size_t> activationDone{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> beginMeasurement{false};
    ActivationShared activation;

    const int activation_budget = std::max(500, std::min(5000, activationMs));

    for (size_t workerIndex = 0; workerIndex < possibleCpus.size(); ++workerIndex) {
        const int targetCpu = possibleCpus[workerIndex];
        workers.emplace_back([&, workerIndex, targetCpu]() {
            cpu_set_t originalAffinity{};
            const bool originalAffinityKnown =
                sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;

            std::vector<CoreProfileWorkload> prepared;
            prepared.reserve(3);
            prepared.emplace_back(0, static_cast<uint64_t>(targetCpu + 1));
            prepared.emplace_back(2, static_cast<uint64_t>(targetCpu + 32));
            prepared.emplace_back(3, static_cast<uint64_t>(targetCpu + 63));

            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();

            // Offline CPUs are brought online with the lightest busy loop
            // that still registers as demand (dependent integer multiplies);
            // the activation ends as soon as every CPU is pinned or known to
            // be unavailable. 0.9.0 always ran the full 2.5 s window with the
            // heavy profile kernels, even when all CPUs pinned instantly. The
            // profile's own warm-up and median-of-N samples are unchanged.
            uint64_t spin = static_cast<uint64_t>(targetCpu) * 0x9E3779B97F4A7C15ULL + 11U;
            const int state = activation_pin(targetCpu, activation,
                [&spin](Clock::time_point until) { spin = light_spin_until(until, spin); });
            publish_sink(spin);
            // Frequency ramp (as in 0.9.0): the profile measures relative core
            // speed, so every pinned core runs the real profile kernels until
            // the full activation window ends and the governor has settled.
            // Only the pin-wake load is light; this ramp is the startup profile.
            if (state == kPinPinned) {
                size_t rampWorkload = 0;
                while (Clock::now() < activation.deadline) {
                    (void)prepared[rampWorkload].runUntil(
                        std::min(activation.deadline, Clock::now() + std::chrono::milliseconds(25)));
                    rampWorkload = (rampWorkload + 1U) % prepared.size();
                }
            }
            const bool pinned = state == kPinPinned && originalAffinityKnown;
            results[workerIndex].pinSucceeded = pinned;
            results[workerIndex].pinState = state;
            activationDone.fetch_add(1, std::memory_order_release);
            if (!pinned) {
                if (originalAffinityKnown)
                    (void)sched_setaffinity(0, sizeof(cpu_set_t), &originalAffinity);
                for (auto& workload : prepared) publish_sink(workload.sink());
                return;
            }

            while (!beginMeasurement.load(std::memory_order_acquire)) std::this_thread::yield();
            int err = 0;
            if (!single_worker_placement_ok(targetCpu, nullptr, nullptr))
                (void)try_pin_exclusive(targetCpu, err);
            results[workerIndex].metrics = measure_pinned_core_profile(
                targetCpu, warmupMs, sampleMs, repetitions, prepared, originalAffinity);
            for (auto& workload : prepared) publish_sink(workload.sink());
        });
    }

    while (ready.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    activation.deadline = Clock::now() + std::chrono::milliseconds(activation_budget);
    beginActivation.store(true, std::memory_order_release);
    const double activationElapsedMs = await_activation(activation, static_cast<int>(possibleCpus.size()));
    while (activationDone.load(std::memory_order_acquire) < possibleCpus.size()) std::this_thread::yield();
    beginMeasurement.store(true, std::memory_order_release);

    for (auto& worker : workers) worker.join();
    const int activationReportMs = static_cast<int>(activationElapsedMs + 0.5);

    size_t profiledCount = 0;
    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":true"
         << ",\"possibleCpuCount\":" << possibleCpus.size()
         << ",\"workerCount\":" << workers.size()
         << ",\"activationMs\":" << activationReportMs
         << ",\"activationBudgetMs\":" << activation_budget
         << ",\"cpuListSource\":\"" << (cpuListSource ? cpuListSource : "unknown") << "\""
         << ",\"profiles\":[";
    for (size_t i = 0; i < possibleCpus.size(); ++i) {
        if (i) json << ",";
        const int cpu = possibleCpus[i];
        const WorkerResult& worker = results[i];
        const CoreProbeMetrics& metrics = worker.metrics;
        if (worker.pinSucceeded && metrics.ok) ++profiledCount;
        const char* error = !worker.pinSucceeded ?
                                (worker.pinState == kPinRestricted ? "restricted_by_cpuset" : "activation_timeout_or_offline") :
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

// Result of one single-core workload lane (warm-up + measurement).
struct LaneOutcome {
    bool ok = false;
    bool cancelled = false;
    const char* error = "";
    uint64_t units = 0;
    double validSeconds = 0.0;
    int cpuAtWarmupStart = -1;
    int cpuAtWarmupEnd = -1;
    int maskAtWarmupEnd = -1;
    int cpuAtMeasureStart = -1;
    int maskAtMeasureStart = -1;
    int cpuAtMeasureEnd = -1;
    int maskAtMeasureEnd = -1;
    int repins = 0;
    int discardedSlices = 0;
    int wakeHelpers = 0;
    double wakeMs = 0.0;
    bool targetWasOffline = false;
    int pinAttempts = 0;
    int pinErrno = 0;
    int aesImplementation = -1;
};

// Make sure the calling thread is exclusively on `cpu`, waking the CPU with
// the minimal-load procedure if it is hot-unplugged.
bool ensure_pinned(int cpu, LaneOutcome& lane, const std::atomic<bool>* cancel) {
    if (single_worker_placement_ok(cpu, nullptr, nullptr)) return true;
    const WakeReport wake = pin_with_minimal_wake(cpu, kWakeBudgetMs, cancel);
    lane.pinAttempts += wake.attempts;
    lane.pinErrno = wake.lastErrno;
    lane.wakeHelpers = std::max(lane.wakeHelpers, wake.helperThreads);
    lane.wakeMs += wake.wakeMs;
    lane.targetWasOffline = lane.targetWasOffline || wake.wasOffline;
    if (wake.pinned) return true;
    if (wake.cancelled) { lane.cancelled = true; lane.error = "cancelled"; }
    else if (wake.restricted) lane.error = "cpu_restricted_by_cpuset";
    else lane.error = "cpu_could_not_be_brought_online";
    return false;
}

// Runs `durationMs` of work whose placement was verified on `cpu` before and
// after every ~20 ms slice. A slice during which the kernel moved the thread
// (hot-unplug, cpuset change) is discarded, the thread is re-pinned (waking
// the CPU if needed), re-warmed briefly, and measurement continues until the
// full verified duration has been collected. Only time and work from verified
// slices enter the throughput.
using ProgressFn = std::function<void(double)>;

bool run_verified_phase(CpuSuiteWorkload& workload, int cpu, int durationMs, bool measure,
                        LaneOutcome& lane, const std::atomic<bool>* cancel,
                        const ProgressFn& progress) {
    const double target = static_cast<double>(std::max(0, durationMs)) / 1000.0;
    const auto hardDeadline = Clock::now() +
        std::chrono::milliseconds(static_cast<int64_t>(durationMs) * 3 + 2 * kWakeBudgetMs + 1000);
    double valid = 0.0;
    uint64_t units = 0;
    bool first = true;
    int lastCpu = -1;
    int lastMask = -1;
    while (valid < target) {
        if (cancel && cancel->load(std::memory_order_acquire)) {
            lane.cancelled = true;
            lane.error = "cancelled";
            return false;
        }
        if (Clock::now() > hardDeadline) {
            lane.error = "placement_unstable";
            return false;
        }
        int cpuNow = -1;
        int maskNow = -1;
        if (!single_worker_placement_ok(cpu, &cpuNow, &maskNow)) {
            ++lane.repins;
            if (!ensure_pinned(cpu, lane, cancel)) return false;
            // A CPU that was just brought back online starts at a low clock.
            if (!first || measure)
                (void)workload.runUntil(Clock::now() + std::chrono::milliseconds(250));
            continue;
        }
        if (first) {
            if (measure) { lane.cpuAtMeasureStart = cpuNow; lane.maskAtMeasureStart = maskNow; }
            else lane.cpuAtWarmupStart = cpuNow;
            first = false;
        }
        const auto sliceStart = Clock::now();
        const auto remaining = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(target - valid));
        const auto sliceEnd = sliceStart + std::min<Clock::duration>(
            std::chrono::milliseconds(kPlacementSliceMs), remaining);
        const uint64_t done = workload.runUntil(sliceEnd);
        const auto finished = Clock::now();
        int cpuAfter = -1;
        int maskAfter = -1;
        if (single_worker_placement_ok(cpu, &cpuAfter, &maskAfter)) {
            valid += std::chrono::duration<double>(finished - sliceStart).count();
            units += done;
            lastCpu = cpuAfter;
            lastMask = maskAfter;
        } else {
            ++lane.discardedSlices;
        }
        if (progress && target > 0.0) progress(std::min(1.0, valid / target));
    }
    if (measure) {
        lane.units = units;
        lane.validSeconds = valid;
        lane.cpuAtMeasureEnd = lastCpu;
        lane.maskAtMeasureEnd = lastMask;
    } else {
        int cpuNow = -1;
        int maskNow = -1;
        single_worker_placement_ok(cpu, &cpuNow, &maskNow);
        lane.cpuAtWarmupEnd = lastCpu >= 0 ? lastCpu : cpuNow;
        lane.maskAtWarmupEnd = lastMask >= 0 ? lastMask : maskNow;
        if (lane.cpuAtWarmupStart < 0) lane.cpuAtWarmupStart = cpuNow;
    }
    return true;
}

LaneOutcome run_single_core_lane(int workloadId, int cpu, int warmupMs, int durationMs,
                                 const std::atomic<bool>* cancel,
                                 const ProgressFn& warmupProgress, const ProgressFn& measureProgress) {
    LaneOutcome lane;
    if (!ensure_pinned(cpu, lane, cancel)) return lane;
    // Construct and first-touch the dataset on the target CPU.
    CpuSuiteWorkload prepared(workloadId, static_cast<uint64_t>(workloadId + 1));
    if (workloadId == 2) lane.aesImplementation = prepared.aesImplementation();
    bool ok = true;
    if (warmupMs > 0)
        ok = run_verified_phase(prepared, cpu, warmupMs, false, lane, cancel, warmupProgress);
    else
        single_worker_placement_ok(cpu, &lane.cpuAtWarmupEnd, &lane.maskAtWarmupEnd);
    if (ok) ok = run_verified_phase(prepared, cpu, durationMs, true, lane, cancel, measureProgress);
    publish_sink(prepared.sink());
    lane.ok = ok && lane.units > 0 && lane.validSeconds > 0.0;
    if (ok && !lane.ok) lane.error = "no_work_completed";
    return lane;
}

void append_lane_fields(std::ostringstream& json, const LaneOutcome& lane, int maskAfterPin) {
    json << ",\"executionCpu\":" << lane.cpuAtMeasureStart
         << ",\"executionCpus\":[" << (lane.cpuAtMeasureStart >= 0 ? std::to_string(lane.cpuAtMeasureStart) : "") << "]"
         << ",\"executionCpusEnd\":[" << (lane.cpuAtMeasureEnd >= 0 ? std::to_string(lane.cpuAtMeasureEnd) : "") << "]"
         << ",\"warmupCpusEnd\":[" << (lane.cpuAtWarmupEnd >= 0 ? std::to_string(lane.cpuAtWarmupEnd) : "") << "]"
         << ",\"affinityMaskCountAfterPin\":" << maskAfterPin
         << ",\"affinityMaskCountAtWarmupEnd\":" << lane.maskAtWarmupEnd
         << ",\"affinityMaskCountAtMeasureStart\":" << lane.maskAtMeasureStart
         << ",\"affinityMaskCountAtMeasureEnd\":" << lane.maskAtMeasureEnd
         << ",\"pinAttempts\":" << lane.pinAttempts
         << ",\"pinErrno\":" << lane.pinErrno
         << ",\"repins\":" << lane.repins
         << ",\"discardedSlices\":" << lane.discardedSlices
         << ",\"wakeHelperThreads\":" << lane.wakeHelpers
         << ",\"wakeMs\":" << lane.wakeMs
         << ",\"targetWasOffline\":" << (lane.targetWasOffline ? "true" : "false")
         << ",\"tolerantPlacement\":true";
    if (lane.aesImplementation >= 0)
        json << ",\"aesImplementation\":\"" << aes_implementation_name(lane.aesImplementation) << "\"";
}

// Single workload on one CPU (Score Builder single-core runs and any other
// direct single-core request). Same placement procedure as the suite.
std::string run_single_core_workload_json(
    int workload, int targetCpu, int warmupMs, int durationMs,
    const char* cpuListSource) {
    if (targetCpu < 0 || targetCpu >= CPU_SETSIZE) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"threadsUsed\":1,"
               "\"targetCpus\":[],\"executionCpus\":[],\"executionCpusEnd\":[],"
               "\"warmupCpusEnd\":[],\"error\":\"invalid_target_cpu\"}";
    }
    const int warmup = std::max(0, std::min(4000, warmupMs));
    const int duration = std::max(2000, std::min(15000, durationMs));
    std::string result;
    std::thread worker([&]() {
        cpu_set_t originalAffinity{};
        const bool originalAffinityKnown =
            sched_getaffinity(0, sizeof(originalAffinity), &originalAffinity) == 0;
        const LaneOutcome lane = run_single_core_lane(workload, targetCpu, warmup, duration,
                                                      nullptr, nullptr, nullptr);
        const double throughput = lane.validSeconds > 0.0
            ? static_cast<double>(lane.units) / lane.validSeconds : 0.0;
        std::ostringstream json;
        json << std::fixed << std::setprecision(6)
             << "{\"ok\":" << (lane.ok ? "true" : "false")
             << ",\"throughput\":" << throughput
             << ",\"affinityApplied\":" << (lane.ok ? "true" : "false")
             << ",\"threadsUsed\":1"
             << ",\"cpuListSource\":\"" << cpuListSource << "\""
             << ",\"warmupMs\":" << warmup
             << ",\"measuredDurationMs\":" << duration
             << ",\"targetCpus\":[" << targetCpu << "]"
             << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
             << ",\"originalAffinityMaskCount\":" << (originalAffinityKnown ? CPU_COUNT(&originalAffinity) : -1);
        append_lane_fields(json, lane, lane.maskAtWarmupEnd);
        json << ",\"executionCpuAtWarmupStart\":" << lane.cpuAtWarmupStart
             << ",\"executionCpuAtWarmupEnd\":" << lane.cpuAtWarmupEnd
             << ",\"elapsedSeconds\":" << lane.validSeconds
             << ",\"error\":\"" << lane.error << "\"}";
        result = json.str();
    });
    worker.join();
    return result;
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

        // Initial placement (waking the CPU if it is hot-unplugged).
        LaneOutcome initial;
        const bool initiallyPinned = ensure_pinned(targetCpu, initial, &g_cancelSingleCoreSuite);
        int cpuAfterPin = -1;
        int maskCountAfterPin = -1;
        single_worker_placement_ok(targetCpu, &cpuAfterPin, &maskCountAfterPin);
        bool cancelled = initial.cancelled;

        std::ostringstream json;
        json << "{\"targetCpu\":" << targetCpu
             << ",\"threadsUsed\":1"
             << ",\"cpuListSource\":\"" << cpuListSource << "\""
             << ",\"originalAffinityKnown\":" << (originalAffinityKnown ? "true" : "false")
             << ",\"originalAffinityMaskCount\":" << originalMaskCount
             << ",\"pinAttempts\":" << initial.pinAttempts
             << ",\"pinErrno\":" << initial.pinErrno
             << ",\"executionCpuAfterPin\":" << cpuAfterPin
             << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
             << ",\"targetWasOffline\":" << (initial.targetWasOffline ? "true" : "false")
             << ",\"wakeMs\":" << std::fixed << std::setprecision(3) << initial.wakeMs
             << ",\"wakeHelperThreads\":" << initial.wakeHelpers
             << ",\"tolerantPlacement\":true"
             << ",\"results\":[";

        bool allLanesValid = initiallyPinned;
        bool stopAfterFailure = !initiallyPinned || cancelled;
        for (int workloadId = 0; workloadId < kCpuSuiteWorkloadCount; ++workloadId) {
            if (workloadId) json << ",";

            if (stopAfterFailure) {
                json << "{\"workloadId\":" << workloadId
                     << ",\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                     << ",\"threadsUsed\":1,\"executionCpu\":-1"
                     << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                     << ",\"affinityMaskCountAfterPin\":" << maskCountAfterPin
                     << ",\"affinityMaskCountAtWarmupEnd\":-1"
                     << ",\"affinityMaskCountAtMeasureStart\":-1"
                     << ",\"affinityMaskCountAtMeasureEnd\":-1"
                     << ",\"pinAttempts\":" << initial.pinAttempts
                     << ",\"pinErrno\":" << initial.pinErrno
                     << ",\"error\":\"" << (cancelled ? "cancelled" :
                            (initiallyPinned ? "not_run_after_lane_failure" : initial.error)) << "\"}";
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
            const ProgressFn warmupProgress = [&](double fraction) {
                g_singleCoreSuiteProgressPermille.store(
                    laneProgressBase + static_cast<int>(std::floor(warmupProgressSpan * fraction)),
                    std::memory_order_release);
            };
            const ProgressFn measureProgress = [&](double fraction) {
                g_singleCoreSuiteProgressPermille.store(
                    laneProgressBase + warmupProgressSpan +
                        static_cast<int>(std::floor(measurementProgressSpan * fraction)),
                    std::memory_order_release);
            };

            const LaneOutcome lane = run_single_core_lane(
                workloadId, targetCpu, warmup, duration, &g_cancelSingleCoreSuite,
                warmupProgress, measureProgress);
            if (lane.cancelled) cancelled = true;
            if (!lane.ok) {
                allLanesValid = false;
                stopAfterFailure = true;
            } else if (!hasCooldown) {
                g_singleCoreSuiteProgressPermille.store(laneProgressBase + 1000, std::memory_order_release);
            }
            const double throughput = lane.validSeconds > 0.0
                ? static_cast<double>(lane.units) / lane.validSeconds : 0.0;
            json << std::fixed << std::setprecision(6)
                 << "{\"workloadId\":" << workloadId
                 << ",\"ok\":" << (lane.ok ? "true" : "false")
                 << ",\"throughput\":" << throughput
                 << ",\"affinityApplied\":" << (lane.ok ? "true" : "false")
                 << ",\"threadsUsed\":1";
            append_lane_fields(json, lane, maskCountAfterPin);
            json << ",\"elapsedSeconds\":" << lane.validSeconds
                 << ",\"error\":\"" << lane.error << "\"}";

            if (lane.ok && hasCooldown) {
                // Cooldown is a plain rest. The thread stays nominally pinned,
                // but if a hotplug governor unplugs the idle CPU meanwhile
                // (and the kernel breaks the pin), that is expected: the next
                // lane re-pins and, only if needed, wakes the CPU again. 0.9.0
                // aborted the whole suite in this situation.
                const auto cooldownStart = Clock::now();
                const auto cooldownEnd = cooldownStart + std::chrono::milliseconds(interTestCooldown);
                while (Clock::now() < cooldownEnd) {
                    if (g_cancelSingleCoreSuite.load(std::memory_order_acquire)) {
                        cancelled = true;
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
                if (cancelled) stopAfterFailure = true;
                else g_singleCoreSuiteProgressPermille.store(laneProgressBase + 1000, std::memory_order_release);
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

// Multi-core CPU workload: one worker per present CPU, SPECrate style.
std::string run_multi_core_workload_json(int workload, int warmupMs, int durationMs) {
    const char* cpuListSource = "present";
    const std::vector<int> cpus = benchmark_target_cpus(cpuListSource);
    if (cpus.empty()) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
               "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
               "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
               "\"error\":\"no_present_cpus\"}";
    }
    if (cpus.size() > static_cast<size_t>(CPU_SETSIZE)) {
        return "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,"
               "\"threadsUsed\":0,\"executionCpu\":-1,\"targetCpus\":[],"
               "\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[],"
               "\"error\":\"cpu_count_exceeds_cpu_setsize\"}";
    }

    const int threads = static_cast<int>(cpus.size());
    // Hotplug activation budget (same 2.5 s ceiling as 0.9.0). It normally
    // ends after a few milliseconds (every CPU online and pinned at once);
    // only hot-unplugged CPUs extend it, and it ends as soon as they are up.
    constexpr int kActivationBudgetMs = 2500;
    std::atomic<uint64_t> total{0};
    std::atomic<int> ready{0};
    std::atomic<int> warmupReady{0};
    std::atomic<int> stateReady{0};
    std::atomic<bool> beginActivation{false};
    std::atomic<bool> beginWarmup{false};
    std::atomic<bool> beginMeasure{false};
    std::atomic<int> placementEvents{0};
    std::atomic<int> aesImplementation{-1};
    ActivationShared activation;
    std::vector<int> pinState(static_cast<size_t>(threads), kPinPending);
    std::vector<int> observedCpus(static_cast<size_t>(threads), -1);
    std::vector<int> observedCpusEnd(static_cast<size_t>(threads), -1);
    std::vector<int> observedWarmupEnd(static_cast<size_t>(threads), -1);
    std::vector<Clock::time_point> workerStarts(static_cast<size_t>(threads));
    std::vector<Clock::time_point> workerEnds(static_cast<size_t>(threads));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(threads));
    Clock::time_point warmupEnd;
    Clock::time_point end;

    // Keeps a worker on its CPU through warm-up/measurement. If the kernel
    // moves it (thermal core shutdown, cpuset change) it is re-pinned at the
    // next slice; its work still counts, because multi-core throughput is the
    // total work the device actually delivered in the measured window.
    auto runPlaced = [&](CpuSuiteWorkload& prepared, int cpu, Clock::time_point until) -> uint64_t {
        uint64_t done = 0;
        while (Clock::now() < until) {
            done += prepared.runUntil(std::min(until, Clock::now() + std::chrono::milliseconds(kPlacementSliceMs)));
            if (!single_worker_placement_ok(cpu, nullptr, nullptr)) {
                placementEvents.fetch_add(1, std::memory_order_relaxed);
                int err = 0;
                (void)try_pin_exclusive(cpu, err, false);
            }
        }
        return done;
    };

    for (int t = 0; t < threads; ++t) {
        const int requestedCpu = cpus[static_cast<size_t>(t)];
        pool.emplace_back([&, t, requestedCpu]() {
            CpuSuiteWorkload prepared(workload, static_cast<uint64_t>(t + 1));
            if (workload == 2) aesImplementation.store(prepared.aesImplementation(), std::memory_order_relaxed);
            ready.fetch_add(1, std::memory_order_release);
            while (!beginActivation.load(std::memory_order_acquire)) std::this_thread::yield();

            // Activation load is the lightest busy loop that still counts as
            // demand for a hotplug governor (a dependent integer multiply
            // chain, no SIMD/FP/memory traffic). It only runs while some CPU
            // is still offline; the real warm-up follows.
            uint64_t spin = static_cast<uint64_t>(requestedCpu) * 0x2545F4914F6CDD1DULL + 3U;
            const int state = activation_pin(requestedCpu, activation, [&spin](Clock::time_point until) {
                spin = light_spin_until(until, spin);
            });
            publish_sink(spin);
            pinState[static_cast<size_t>(t)] = state;
            stateReady.fetch_add(1, std::memory_order_release);
            while (!beginWarmup.load(std::memory_order_acquire)) std::this_thread::yield();
            if (state != kPinPinned) {
                publish_sink(prepared.sink());
                return;
            }

            (void)runPlaced(prepared, requestedCpu, warmupEnd);
            observedWarmupEnd[static_cast<size_t>(t)] = sched_getcpu();
            warmupReady.fetch_add(1, std::memory_order_release);

            while (!beginMeasure.load(std::memory_order_acquire)) std::this_thread::yield();
            if (!single_worker_placement_ok(requestedCpu, nullptr, nullptr)) {
                placementEvents.fetch_add(1, std::memory_order_relaxed);
                int err = 0;
                (void)try_pin_exclusive(requestedCpu, err, false);
            }
            observedCpus[static_cast<size_t>(t)] = sched_getcpu();
            workerStarts[static_cast<size_t>(t)] = Clock::now();
            total.fetch_add(runPlaced(prepared, requestedCpu, end), std::memory_order_relaxed);
            workerEnds[static_cast<size_t>(t)] = Clock::now();
            observedCpusEnd[static_cast<size_t>(t)] = sched_getcpu();
            publish_sink(prepared.sink());
        });
    }

    while (ready.load(std::memory_order_acquire) < threads) std::this_thread::yield();
    activation.deadline = Clock::now() + std::chrono::milliseconds(kActivationBudgetMs);
    beginActivation.store(true, std::memory_order_release);
    const double activationMs = await_activation(activation, threads);
    while (stateReady.load(std::memory_order_acquire) < threads) std::this_thread::yield();

    std::vector<int> used, unavailable, restricted;
    for (int t = 0; t < threads; ++t) {
        const int cpu = cpus[static_cast<size_t>(t)];
        const int state = pinState[static_cast<size_t>(t)];
        if (state == kPinPinned) used.push_back(t);
        else if (state == kPinRestricted) restricted.push_back(cpu);
        else unavailable.push_back(cpu);
    }
    const int usedCount = static_cast<int>(used.size());
    const int warmup = std::max(0, std::min(4000, warmupMs));
    const int duration = std::max(2000, std::min(15000, durationMs));
    warmupEnd = Clock::now() + std::chrono::milliseconds(warmup);
    beginWarmup.store(true, std::memory_order_release);
    while (warmupReady.load(std::memory_order_acquire) < usedCount) std::this_thread::yield();
    end = Clock::now() + std::chrono::milliseconds(duration);
    beginMeasure.store(true, std::memory_order_release);
    for (auto& worker : pool) worker.join();

    if (usedCount == 0) {
        std::ostringstream failure;
        failure << "{\"ok\":false,\"throughput\":0,\"affinityApplied\":false"
                << ",\"threadsUsed\":0,\"coresExpected\":" << threads
                << ",\"activationMs\":" << activationMs
                << ",\"cpuListSource\":\"" << cpuListSource << "\""
                << ",\"executionCpu\":-1,\"targetCpus\":[],\"requestedCpus\":";
        append_int_array(failure, cpus);
        failure << ",\"executionCpus\":[],\"executionCpusEnd\":[],\"warmupCpusEnd\":[]"
                << ",\"error\":\"no_cpu_could_be_pinned\"}";
        return failure.str();
    }

    std::vector<int> usedCpus, startCpus, endCpus, warmCpus;
    auto firstStart = workerStarts[static_cast<size_t>(used.front())];
    auto lastEnd = workerEnds[static_cast<size_t>(used.front())];
    for (int t : used) {
        usedCpus.push_back(cpus[static_cast<size_t>(t)]);
        startCpus.push_back(observedCpus[static_cast<size_t>(t)]);
        endCpus.push_back(observedCpusEnd[static_cast<size_t>(t)]);
        warmCpus.push_back(observedWarmupEnd[static_cast<size_t>(t)]);
        firstStart = std::min(firstStart, workerStarts[static_cast<size_t>(t)]);
        lastEnd = std::max(lastEnd, workerEnds[static_cast<size_t>(t)]);
    }
    const double seconds = std::chrono::duration<double>(lastEnd - firstStart).count();
    const double throughput = seconds <= 0.0
        ? 0.0 : static_cast<double>(total.load(std::memory_order_relaxed)) / seconds;
    const bool partial = usedCount < threads;

    std::ostringstream json;
    json << std::fixed << std::setprecision(6)
         << "{\"ok\":" << (total.load() > 0 ? "true" : "false")
         << ",\"throughput\":" << throughput
         << ",\"affinityApplied\":true"
         << ",\"tolerantPlacement\":true"
         << ",\"threadsUsed\":" << usedCount
         << ",\"coresExpected\":" << threads
         << ",\"partial\":" << (partial ? "true" : "false")
         << ",\"placementEvents\":" << placementEvents.load()
         << ",\"activationMs\":" << activationMs
         << ",\"cpuListSource\":\"" << cpuListSource << "\""
         << ",\"warmupMs\":" << warmup
         << ",\"measuredDurationMs\":" << duration
         << ",\"executionCpu\":" << startCpus.front()
         << ",\"targetCpus\":";
    append_int_array(json, usedCpus);
    json << ",\"requestedCpus\":";
    append_int_array(json, cpus);
    json << ",\"unavailableCpus\":";
    append_int_array(json, unavailable);
    json << ",\"restrictedCpus\":";
    append_int_array(json, restricted);
    json << ",\"executionCpus\":";
    append_int_array(json, startCpus);
    json << ",\"executionCpusEnd\":";
    append_int_array(json, endCpus);
    json << ",\"warmupCpusEnd\":";
    append_int_array(json, warmCpus);
    if (workload == 2 && aesImplementation.load() >= 0)
        json << ",\"aesImplementation\":\"" << aes_implementation_name(aesImplementation.load()) << "\"";
    json << ",\"elapsedSeconds\":" << seconds << "}";
    return json.str();
}

} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_runWorkload(
    JNIEnv* env, jobject, jint workload, jint requestedThreads, jint warmupMs, jint durationMs, jint targetCpu) {
    (void)requestedThreads; // Multi-core worker count comes from /present.
    if (workload < 0 || workload >= kCpuSuiteWorkloadCount) {
        return env->NewStringUTF("{\"ok\":false,\"throughput\":0,\"affinityApplied\":false,\"error\":\"invalid_workload_id\"}");
    }
    if (targetCpu >= 0) {
        // Single-core requests may target any kernel-possible CPU (Developer
        // settings / Score Builder can select a currently offline CPU).
        const char* cpuListSource = "possible_selected";
        std::vector<int> possibleCpus;
        if (!read_cpu_list_file("/sys/devices/system/cpu/possible", possibleCpus)) {
            possibleCpus = discover_present_cpus().ids;
            cpuListSource = "present_fallback_selected";
        }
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
    const std::string result = run_multi_core_workload_json(workload, warmupMs, durationMs);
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
    // Profile every physically present CPU (hot-unplugged ones included; the
    // activation phase wakes them with the minimum load). 'possible' can list
    // IDs that do not exist on the SoC and is only used as a fallback.
    const char* source = "present";
    const std::vector<int> targetCpus = benchmark_target_cpus(source);
    const std::string result = run_simultaneous_core_prebench_json(
        targetCpus, warmupMs, sampleMs, repetitions, activationMs, source);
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
    jint targetCpu, jlong arrayBytes, jboolean perThreadArrays) {
    // Run on a dedicated native thread so the calling Java executor thread
    // never inherits a per-core affinity mask.
    std::string result;
    std::thread runner([&]() {
        result = run_memory_benchmark_json(
            kernel, requestedThreads, durationMs, targetCpu,
            arrayBytes > 0 ? static_cast<uint64_t>(arrayBytes) : 0ULL,
            perThreadArrays == JNI_TRUE);
    });
    runner.join();
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT jstring JNICALL
Java_dev_nightshot_throughputbench_BenchmarkNative_runLatencyPoint(
    JNIEnv* env, jobject, jint targetCpu, jlong bytes) {
    std::string result;
    std::thread runner([&]() {
        result = run_latency_json(targetCpu, bytes > 0 ? static_cast<uint64_t>(bytes) : 0ULL);
    });
    runner.join();
    return env->NewStringUTF(result.c_str());
}
