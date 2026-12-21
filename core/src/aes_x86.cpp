// x86-64 AES-NI AES-256 CTR kernel (desktop PCs, emulators, x86 Android
// devices and Chromebooks). Built with -maes; called only when CPUID reports AES-NI.
#include "aes_accel.h"

// Compiles to nothing for other architectures (macOS universal builds run
// the compiler once per slice).
#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#include <wmmintrin.h>

namespace insomniac {
namespace {

constexpr size_t kLanes = 8;

inline __m128i counter_block(uint64_t nonce, uint64_t counter) {
    // _mm_set_epi64x(high, low): low qword = bytes 0..7 (nonce, little-endian),
    // high qword = bytes 8..15 (counter, big-endian).
    return _mm_set_epi64x(static_cast<long long>(__builtin_bswap64(counter)),
                          static_cast<long long>(nonce));
}

inline __m128i encrypt_one(__m128i state, const __m128i (&rk)[15]) {
    state = _mm_xor_si128(state, rk[0]);
    for (int round = 1; round < 14; ++round) state = _mm_aesenc_si128(state, rk[round]);
    return _mm_aesenclast_si128(state, rk[14]);
}

}  // namespace

void aes256_ctr_xor_hw(const uint8_t roundKeys[240], uint64_t nonce, uint64_t counterBase,
                       const uint8_t* in, uint8_t* out, size_t blocks) {
    __m128i rk[15];
    for (int round = 0; round < 15; ++round)
        rk[round] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(roundKeys + 16 * round));

    size_t block = 0;
    for (; block + kLanes <= blocks; block += kLanes) {
        __m128i state[kLanes];
        for (size_t lane = 0; lane < kLanes; ++lane)
            state[lane] = _mm_xor_si128(counter_block(nonce, counterBase + block + lane), rk[0]);
        for (int round = 1; round < 14; ++round)
            for (size_t lane = 0; lane < kLanes; ++lane)
                state[lane] = _mm_aesenc_si128(state[lane], rk[round]);
        for (size_t lane = 0; lane < kLanes; ++lane) {
            const __m128i keystream = _mm_aesenclast_si128(state[lane], rk[14]);
            const size_t offset = (block + lane) * 16U;
            const __m128i data = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + offset));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + offset), _mm_xor_si128(data, keystream));
        }
    }
    for (; block < blocks; ++block) {
        const __m128i keystream = encrypt_one(counter_block(nonce, counterBase + block), rk);
        const size_t offset = block * 16U;
        const __m128i data = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + offset));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + offset), _mm_xor_si128(data, keystream));
    }
}

}  // namespace insomniac
#endif
