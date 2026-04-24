#ifndef CODEC_DEF_H
#define CODEC_DEF_H

#include <cstdint>
#include <vector>

struct BitStreamState {
    uint64_t accumulator = 0;
    int bits_held = 0;
};

namespace BitUtils {

inline void put_token(BitStreamState& state,
                      int64_t token,
                      int token_bits,
                      std::vector<uint8_t>& output) {
    for (int bit = token_bits - 1; bit >= 0; --bit) {
        state.accumulator = (state.accumulator << 1) | ((static_cast<uint64_t>(token) >> bit) & 1ULL);
        ++state.bits_held;
        if (state.bits_held == 8) {
            output.push_back(static_cast<uint8_t>(state.accumulator & 0xFFU));
            state.accumulator = 0;
            state.bits_held = 0;
        }
    }
}

inline void flush_writer(BitStreamState& state, std::vector<uint8_t>& output) {
    if (state.bits_held <= 0) {
        return;
    }

    state.accumulator <<= (8 - state.bits_held);
    output.push_back(static_cast<uint8_t>(state.accumulator & 0xFFU));
    state.accumulator = 0;
    state.bits_held = 0;
}

inline bool get_token(BitStreamState& state,
                      const uint8_t** input,
                      int* input_len,
                      int token_bits,
                      int64_t* token) {
    if (!input || !*input || !input_len || !token || token_bits <= 0) {
        return false;
    }

    while (state.bits_held < token_bits) {
        if (*input_len <= 0) {
            return false;
        }
        state.accumulator = (state.accumulator << 8) | static_cast<uint64_t>(**input);
        ++(*input);
        --(*input_len);
        state.bits_held += 8;
    }

    const int shift = state.bits_held - token_bits;
    const uint64_t mask = (token_bits >= 64) ? ~0ULL : ((1ULL << token_bits) - 1ULL);
    *token = static_cast<int64_t>((state.accumulator >> shift) & mask);

    if (shift == 0) {
        state.accumulator = 0;
    } else {
        state.accumulator &= ((1ULL << shift) - 1ULL);
    }
    state.bits_held = shift;
    return true;
}

}  // namespace BitUtils

#endif
