#pragma once

#if defined(__cplusplus)
#include <cstdint>
#else
#include <stdbool.h>
#include <stdint.h>
#endif

#if defined(_WIN32) && defined(WEBRTC_POSTPROCESS_SHARED)
#if defined(WEBRTC_POSTPROCESS_EXPORTS)
#define WEBRTC_POSTPROCESS_API __declspec(dllexport)
#else
#define WEBRTC_POSTPROCESS_API __declspec(dllimport)
#endif
#elif defined(__GNUC__) && defined(WEBRTC_POSTPROCESS_SHARED)
#define WEBRTC_POSTPROCESS_API __attribute__((visibility("default")))
#else
#define WEBRTC_POSTPROCESS_API
#endif

#if defined(__cplusplus)
extern "C" {
#endif

// WebRTC 后处理入口。
// 这里直接封装 WebRTC 的原生降噪/增益组件，对解码后的 PCM 做可选增强。
// Android 侧只依赖这两个稳定接口，后续调参时不需要改 Kotlin/JNI 调用面。

WEBRTC_POSTPROCESS_API bool is_webrtc_postprocess_available();

WEBRTC_POSTPROCESS_API int run_webrtc_postprocess(
        const int16_t* input_pcm,
        int input_samples,
        int sample_rate,
        int16_t* output_pcm,
        int output_capacity);

#if defined(__cplusplus)
}
#endif
