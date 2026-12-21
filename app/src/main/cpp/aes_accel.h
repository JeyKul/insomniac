// Insomniac hardware AES-256 CTR kernels.
//
// Each ABI-specific source (aes_armv8.cpp, aes_x86.cpp) is compiled with the
// instruction-set flags it needs and is only *called* after a runtime CPU
// feature check (see detect_aes_implementation() in benchmark_engine.cpp), so
// the rest of the library keeps the baseline ABI and still runs on CPUs
// without AES instructions (for example ARMv7 Krait/Cortex-A15), where the
// portable software path is used instead.
#pragma once

#include <cstddef>
#include <cstdint>

namespace insomniac {

enum AesImplementation : int {
    kAesSoftware = 0,
    kAesArmv8CryptoExtensions = 1,
    kAesX86AesNi = 2,
};

// out[i] = in[i] XOR AES-256-Encrypt(roundKeys, counter_i) for i in [0, blocks),
// where counter_i is the 16-byte block
//   bytes 0..7  : nonce, stored little-endian
//   bytes 8..15 : (counterBase + i), stored big-endian
// roundKeys is the standard FIPS-197 expanded key (15 x 16 bytes).
void aes256_ctr_xor_hw(const uint8_t roundKeys[240], uint64_t nonce, uint64_t counterBase,
                       const uint8_t* in, uint8_t* out, size_t blocks);

}  // namespace insomniac
