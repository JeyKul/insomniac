// ARMv8 Cryptography Extensions AES-256 CTR kernel (AESE/AESMC).
// Built with -march=armv8-a+crypto (arm64-v8a) or
// -march=armv8-a -mfpu=crypto-neon-fp-armv8 (armeabi-v7a). Called only when
// HWCAP_AES (AArch64) / HWCAP2_AES (AArch32) is reported by the kernel.
#include "aes_accel.h"

// Compiles to nothing for other architectures (macOS universal builds run
// the compiler once per slice).
#if defined(__aarch64__) || defined(__arm__)
#include <arm_neon.h>

namespace insomniac {
namespace {

#if defined(__aarch64__)
// 32 NEON registers: 15 round keys + 8 independent blocks stay in registers,
// which keeps the AES pipelines of wide cores busy.
constexpr size_t kLanes = 8;
#else
// AArch32 has 16 quad registers; 4 blocks in flight avoids heavy spilling.
constexpr size_t kLanes = 4;
#endif

inline uint8x16_t counter_block(uint64_t nonce, uint64_t counter) {
    // Lane 0 (bytes 0..7) = nonce little-endian, lane 1 (bytes 8..15) =
    // counter big-endian. Built in registers: no store-to-load forwarding.
    return vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(nonce),
                                             vcreate_u64(__builtin_bswap64(counter))));
}

inline uint8x16_t encrypt_one(uint8x16_t state, const uint8x16_t (&rk)[15]) {
    for (int round = 0; round < 13; ++round)
        state = vaesmcq_u8(vaeseq_u8(state, rk[round]));
    return veorq_u8(vaeseq_u8(state, rk[13]), rk[14]);
}

}  // namespace

void aes256_ctr_xor_hw(const uint8_t roundKeys[240], uint64_t nonce, uint64_t counterBase,
                       const uint8_t* in, uint8_t* out, size_t blocks) {
    uint8x16_t rk[15];
    for (int round = 0; round < 15; ++round) rk[round] = vld1q_u8(roundKeys + 16 * round);

    size_t block = 0;
    for (; block + kLanes <= blocks; block += kLanes) {
        uint8x16_t state[kLanes];
        for (size_t lane = 0; lane < kLanes; ++lane)
            state[lane] = counter_block(nonce, counterBase + block + lane);
        // Round-major order interleaves independent blocks so AESE/AESMC
        // latency is hidden by the other lanes.
        for (int round = 0; round < 13; ++round)
            for (size_t lane = 0; lane < kLanes; ++lane)
                state[lane] = vaesmcq_u8(vaeseq_u8(state[lane], rk[round]));
        for (size_t lane = 0; lane < kLanes; ++lane) {
            const uint8x16_t keystream = veorq_u8(vaeseq_u8(state[lane], rk[13]), rk[14]);
            const size_t offset = (block + lane) * 16U;
            vst1q_u8(out + offset, veorq_u8(vld1q_u8(in + offset), keystream));
        }
    }
    for (; block < blocks; ++block) {
        const uint8x16_t keystream = encrypt_one(counter_block(nonce, counterBase + block), rk);
        const size_t offset = block * 16U;
        vst1q_u8(out + offset, veorq_u8(vld1q_u8(in + offset), keystream));
    }
}

}  // namespace insomniac
#endif
