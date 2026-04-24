#ifndef WEBRTC_AUDIO_ENHANCER_H
#define WEBRTC_AUDIO_ENHANCER_H

#include "log_utils.h"
#include "webrtc_postprocess.h"

#include <cstdint>
#include <vector>

namespace WebRtcAudioEnhancer {

inline bool process(const int16_t* input,
                    int input_samples,
                    int sample_rate,
                    std::vector<int16_t>& output,
                    const char* log_tag) {
    output.clear();
    if (!input || input_samples <= 0 || sample_rate <= 0) {
        return false;
    }

    if (!is_webrtc_postprocess_available()) {
        return false;
    }

    output.resize(static_cast<size_t>(input_samples));
    const int processed_samples =
        run_webrtc_postprocess(input, input_samples, sample_rate, output.data(), input_samples);
    if (processed_samples <= 0) {
        output.clear();
        if (log_tag) {
            log_stream(log_tag, " run_webrtc_postprocess failed, fallback to raw pcm");
        }
        return false;
    }

    output.resize(static_cast<size_t>(processed_samples));
    return true;
}

}  // namespace WebRtcAudioEnhancer

#endif
