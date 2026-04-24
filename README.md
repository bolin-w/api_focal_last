# FHSpeechCodec

`FHSpeechCodec` is a deployment-oriented speech codec SDK for encoder/decoder inference on Linux and Android.

## Release Scope

- Input model package format:
  - `speech_enc_bl_fmn_nrt_<bitrate>.<version>.yxfh`
  - `speech_dec_bl_fmn_nrt_<bitrate>.<version>.yxfh`
- Required sibling weights file:
  - same basename with `.weights`
- Runtime behavior:
  - decrypts only the small graph package
  - loads weights by filesystem path through ONNX Runtime
  - reuses encoder and decoder sessions until explicit release

## Public Headers

Only these two headers are part of the public SDK surface:

- `api_encode.h`
- `api_decode.h`

Primary APIs:

```c
int encode(const char* model_path, int sample_rate, const int16_t* in_pcm, int pcm_len, uint8_t* out_bytes);
int decode(const char* model_path, int sample_rate, const uint8_t* in_bytes, int in_len, int16_t* out_pcm);
void encode_destroy(void);
void decode_destroy(void);
```

## Build

### Linux

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

### Android arm64-v8a

```bash
cmake -S . -B build-android \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-29

cmake --build build-android -j
```

## Demo Build

The batch demo is disabled by default in release builds.

```bash
cmake -S . -B build -DFH_CODEC_BUILD_DEMO=ON
cmake --build build -j
```

Demo usage:

```bash
./bin/fh_codec_demo <enc_model.yxfh> <dec_model.yxfh> <pcm_dir> <out_dir> [in_sr] [out_sr]
```

## Install

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --install build --prefix <install_root>
```

Installed layout:

- `include/fh_codec/api_encode.h`
- `include/fh_codec/api_decode.h`
- `lib/libspeech_bl_fmn.so` or platform equivalent

## Model Placement

Runtime requires:

- encrypted graph package: `.yxfh`
- plain weights: sibling `.weights`

Example:

```text
model/
  speech_enc_bl_fmn_nrt_160.1.0.yxfh
  speech_enc_bl_fmn_nrt_160.1.0.weights
  speech_dec_bl_fmn_nrt_160.1.0.yxfh
  speech_dec_bl_fmn_nrt_160.1.0.weights
```

## Error Handling

All negative return values map to `FH_ERR_*` codes declared in the two public headers.
