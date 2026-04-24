#ifndef AUDIO_RESAMPLER_H
#define AUDIO_RESAMPLER_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace AudioResampler {

inline void resample(const int16_t* input,
                     int input_len,
                     int input_rate,
                     int output_rate,
                     std::vector<int16_t>& output) {
    output.clear();
    if (!input || input_len <= 0 || input_rate <= 0 || output_rate <= 0) {
        return;
    }

    if (input_rate == output_rate) {
        output.assign(input, input + input_len);
        return;
    }

    const double ratio = static_cast<double>(output_rate) / static_cast<double>(input_rate);
    const int output_len = std::max(1, static_cast<int>(std::llround(input_len * ratio)));
    output.resize(output_len);

    for (int i = 0; i < output_len; ++i) {
        const double src_index = static_cast<double>(i) / ratio;
        const int left = std::min(static_cast<int>(src_index), input_len - 1);
        const int right = std::min(left + 1, input_len - 1);
        const double frac = src_index - left;
        const double value =
            static_cast<double>(input[left]) * (1.0 - frac) +
            static_cast<double>(input[right]) * frac;
        output[i] = static_cast<int16_t>(std::lrint(value));
    }
}

}  // namespace AudioResampler

#endif
