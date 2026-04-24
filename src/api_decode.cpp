#include "api_decode.h"

#include "audio_resampler.h"
#include "codec_def.h"
#include "log_utils.h"
#include "readmodel.h"
#include "webrtc_audio_enhancer.h"

#include <onnxruntime_cxx_api.h>
#include <onnxruntime_session_options_config_keys.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <limits>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

// 解码侧沿用与编码侧一致的部署规则：小图结构解密，权重走明文 sibling 文件。
constexpr const char* kPackagePassword = "lgz131128";
// 如果输出浮点整体能量低到接近静音，则直接清零，避免底噪被错误抬高。
constexpr float kOutputSilenceThreshold = 0.01f;
// 当模型输出浮点值处于常规 [-1, 1] 附近时，按标准 int16 PCM 量纲缩放。
constexpr float kNormalizedPcmScale = 32767.0f;
// 线程数设为 0，表示发布版解码默认沿用 ORT 自身线程策略。
constexpr int kOrtIntraOpThreads = 0;
constexpr int kOrtInterOpThreads = 0;
constexpr int kMinSupportedSampleRate = 8000;
constexpr int kMaxSupportedSampleRate = 48000;
constexpr const char* kExpectedMode = "bl_fmn_nrt";
constexpr const char* kExpectedGraphName = "graph.onnx";

// 由部署包文件名解析出的解码模型画像。
struct ModelProfile {
    std::string kind;
    std::string mode;
    std::string version;
    int bitrate = 0;
    int stride = 0;
    int token_bits = 0;
};

// 内部统一用异常携带错误码，最后在 C 接口出口转回稳定的负值返回。
class ModelException : public std::runtime_error {
public:
    ModelException(int code, const std::string& message)
        : std::runtime_error(message), code_(code) {
    }

    int code() const noexcept {
        return code_;
    }

private:
    int code_;
};

// 解码器方向的长期 session 上下文。
// 它缓存模型画像、输入输出名、weights 路径和临时 graph 文件路径。
struct ModelSessionContext {
    ModelProfile profile;
    std::string model_path;
    std::string weights_path;
    std::string temp_graph_path;
    std::string input_name;
    std::string output_name;
    std::string log_tag;

    Ort::Env env;
    Ort::SessionOptions session_options;
    std::unique_ptr<Ort::Session> session;

    // 构造函数中完成正式部署路径所需的全部准备工作：
    // - 校验 .yxfh 文件名
    // - 查找 sibling .weights
    // - 解密 graph.onnx
    // - 建立 ORT session
    ModelSessionContext(const std::string& expected_kind,
                        const std::string& model_path_in,
                        const std::string& password,
                        const std::string& log_tag_in)
        : model_path(model_path_in),
          log_tag(log_tag_in),
          env(ORT_LOGGING_LEVEL_ERROR, "SpeechDec") {
        const auto total_start = std::chrono::steady_clock::now();
        log_stream(log_tag, " create session begin: ", model_path);

        const fs::path model_file = fs::u8path(model_path);
        if (!fs::exists(model_file)) {
            throw ModelException(FH_ERR_MODEL_PATH, "Model package file does not exist");
        }

        profile = parse_profile_from_filename(model_file, expected_kind);
        weights_path = build_weights_path(model_file);
        if (!fs::exists(fs::u8path(weights_path))) {
            throw ModelException(FH_ERR_WEIGHTS_MISSING, "Sibling .weights file is missing");
        }

        log_stream(log_tag, " resolved profile: bitrate=", profile.bitrate,
                   ", stride=", profile.stride,
                   ", token_bits=", profile.token_bits,
                   ", version=", profile.version);
        log_stream(log_tag, " resolved weights path: ", weights_path);

        std::string resolved_name;
        std::vector<char> graph_bytes;
        try {
            const auto decrypt_start = std::chrono::steady_clock::now();
            graph_bytes = decrypt_package_file(model_path, password, kExpectedGraphName, &resolved_name, log_tag.c_str());
            const auto decrypt_end = std::chrono::steady_clock::now();
            log_stream(log_tag, " decrypt graph package: ",
                       std::chrono::duration<double, std::milli>(decrypt_end - decrypt_start).count(),
                       " ms, resolved=", resolved_name, ", bytes=", graph_bytes.size());
        } catch (const ModelException&) {
            throw;
        } catch (const std::exception& e) {
            throw ModelException(FH_ERR_DECRYPT, std::string("Failed to decrypt graph package: ") + e.what());
        }

        if (resolved_name != kExpectedGraphName) {
            throw ModelException(FH_ERR_DECRYPT, "Deployment package does not contain graph.onnx");
        }

        temp_graph_path = build_temp_graph_path(model_file, expected_kind);
        write_binary_file(temp_graph_path, graph_bytes);

        apply_common_session_options(session_options);
        log_stream(log_tag, " session options: intra_op=", kOrtIntraOpThreads,
                   ", inter_op=", kOrtInterOpThreads,
                   ", cpu_arena=disabled, prepacking=disabled");

        try {
            const auto session_start = std::chrono::steady_clock::now();
            auto ort_path = to_ort_path(temp_graph_path);
            session = std::make_unique<Ort::Session>(env, ort_path.c_str(), session_options);
            const auto session_end = std::chrono::steady_clock::now();
            log_stream(log_tag, " create Ort::Session(from file): ",
                       std::chrono::duration<double, std::milli>(session_end - session_start).count(),
                       " ms");
        } catch (const Ort::Exception& e) {
            throw ModelException(FH_ERR_SESSION_CREATE, std::string("Failed to create Ort::Session: ") + e.what());
        }

        try {
            const auto io_start = std::chrono::steady_clock::now();
            Ort::AllocatorWithDefaultOptions allocator;
            input_name = session->GetInputNameAllocated(0, allocator).get();
            output_name = session->GetOutputNameAllocated(0, allocator).get();
            const auto io_end = std::chrono::steady_clock::now();
            log_stream(log_tag, " fetch io names: ",
                       std::chrono::duration<double, std::milli>(io_end - io_start).count(),
                       " ms, input=", input_name, ", output=", output_name);
        } catch (const Ort::Exception& e) {
            throw ModelException(FH_ERR_SESSION_CREATE, std::string("Failed to fetch model IO names: ") + e.what());
        }

        const auto total_end = std::chrono::steady_clock::now();
        log_stream(log_tag, " create session total: ",
                   std::chrono::duration<double, std::milli>(total_end - total_start).count(),
                   " ms");
    }

    // 生命周期结束时删除临时 graph，避免明文结构在磁盘上残留。
    ~ModelSessionContext() {
        session.reset();

        if (!temp_graph_path.empty()) {
            std::error_code ec;
            fs::remove(fs::u8path(temp_graph_path), ec);
            if (ec) {
                log_stream(log_tag, " remove temp graph failed: ", temp_graph_path, ", error=", ec.message());
            } else {
                log_stream(log_tag, " remove temp graph: ", temp_graph_path);
            }
        }
    }

private:
    static std::basic_string<ORTCHAR_T> to_ort_path(const std::string& path) {
#if defined(_WIN32)
        // Windows 需要 UTF-16 宽字符路径；Linux/Android 直接走 UTF-8。
        int wide_len = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        if (wide_len <= 0) {
            throw ModelException(FH_ERR_MODEL_PATH, "Model path UTF-8 to UTF-16 conversion failed");
        }

        std::wstring wpath(static_cast<size_t>(wide_len), L'\0');
        if (MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wpath[0], wide_len) <= 0) {
            throw ModelException(FH_ERR_MODEL_PATH, "Model path UTF-8 to UTF-16 conversion failed");
        }

        if (!wpath.empty() && wpath.back() == L'\0') {
            wpath.pop_back();
        }

        return wpath;
#else
        return path;
#endif
    }

    // 码率到 token_bits/stride 的映射在编解码两侧必须严格一致，
    // 否则会出现 token 拆包错误、解码结果严重失真等问题。
    // 码率由 "每秒帧数 * 每帧 token_bits" 得到：
    // - 12.5 fps  <-> stride 1280
    // - 25 fps    <-> stride 640
    // - 50 fps    <-> stride 320
    static ModelProfile profile_from_bitrate(const std::string& kind,
                                             int bitrate,
                                             const std::string& version) {
        ModelProfile profile;
        profile.kind = kind;
        profile.mode = kExpectedMode;
        profile.version = version;
        profile.bitrate = bitrate;

        switch (bitrate) {
            case 150:
                profile.stride = 1280;
                profile.token_bits = 12;
                return profile;
            case 160:
                profile.stride = 1280;
                profile.token_bits = 13;
                return profile;
            case 200:
                profile.stride = 1280;
                profile.token_bits = 16;
                return profile;
            case 250:
                profile.stride = 640;
                profile.token_bits = 10;
                return profile;
            case 300:
                profile.stride = 640;
                profile.token_bits = 12;
                return profile;
            case 350:
                profile.stride = 640;
                profile.token_bits = 14;
                return profile;
            case 400:
                profile.stride = 320;
                profile.token_bits = 8;
                return profile;
            case 450:
                profile.stride = 320;
                profile.token_bits = 9;
                return profile;
            case 500:
                profile.stride = 320;
                profile.token_bits = 10;
                return profile;
            case 550:
                profile.stride = 320;
                profile.token_bits = 11;
                return profile;
            case 600:
                profile.stride = 320;
                profile.token_bits = 12;
                return profile;
            default:
                throw ModelException(FH_ERR_INVALID_MODEL_NAME, "Unsupported bitrate in model name");
        }
    }

    // 正式部署版只接受受控命名格式，避免把其它调试模型误当成正式包加载。
    static ModelProfile parse_profile_from_filename(const fs::path& model_file,
                                                    const std::string& expected_kind) {
        static const std::regex kNameRegex(
            R"(^speech_(enc|dec)_bl_fmn_nrt_(150|160|200|250|300|350|400|450|500|550|600)\.([0-9]+(?:\.[0-9]+)*)\.yxfh$)");

        const std::string filename = model_file.filename().string();
        std::smatch match;
        if (!std::regex_match(filename, match, kNameRegex)) {
            throw ModelException(
                FH_ERR_INVALID_MODEL_NAME,
                "Invalid deployment model name: expected speech_{enc|dec}_bl_fmn_nrt_<150|160|200|250|300|350|400|450|500|550|600>.<version>.yxfh");
        }

        const std::string actual_kind = match[1].str();
        if (actual_kind != expected_kind) {
            std::ostringstream oss;
            oss << "Model kind mismatch: expected " << expected_kind << ", got " << actual_kind;
            throw ModelException(FH_ERR_MODEL_KIND, oss.str());
        }

        return profile_from_bitrate(actual_kind, std::stoi(match[2].str()), match[3].str());
    }

    // 权重文件不加密，直接按 sibling 规则推导路径。
    static std::string build_weights_path(const fs::path& model_file) {
        return (model_file.parent_path() / (model_file.stem().string() + ".weights")).string();
    }

    // 临时 graph 文件名附带进程号和时间戳，降低重名覆盖风险。
    static std::string build_temp_graph_path(const fs::path& model_file, const std::string& expected_kind) {
        const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count();
        const std::string filename = "." + model_file.stem().string() + "." + expected_kind + "." +
                                     std::to_string(current_process_id()) + "." +
                                     std::to_string(timestamp) + ".graph.onnx";
        return (model_file.parent_path() / filename).string();
    }

    static int current_process_id() {
#if defined(_WIN32)
        return static_cast<int>(GetCurrentProcessId());
#else
        return static_cast<int>(getpid());
#endif
    }

    void write_binary_file(const std::string& path, const std::vector<char>& bytes) const {
        // graph 很小，直接整体写出，换取 ORT 从文件路径加载 external data 权重。
        const auto write_start = std::chrono::steady_clock::now();
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) {
            throw ModelException(FH_ERR_TEMP_GRAPH, "Failed to open temporary graph file for writing");
        }

        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        if (!output) {
            throw ModelException(FH_ERR_TEMP_GRAPH, "Failed to write decrypted graph file");
        }

        const auto write_end = std::chrono::steady_clock::now();
        log_stream(log_tag, " write temp graph: ",
                   std::chrono::duration<double, std::milli>(write_end - write_start).count(),
                   " ms, path=", path, ", bytes=", bytes.size());
    }

    static void apply_common_session_options(Ort::SessionOptions& options) {
        // 为移动端部署保守配置运行时参数，优先保证启动/常驻行为可控。
        options.SetExecutionMode(ORT_SEQUENTIAL);
        options.SetIntraOpNumThreads(kOrtIntraOpThreads);
        options.SetInterOpNumThreads(kOrtInterOpThreads);
        options.DisableCpuMemArena();
        options.AddConfigEntry(kOrtSessionOptionsConfigAllowInterOpSpinning, "0");
        options.AddConfigEntry(kOrtSessionOptionsConfigAllowIntraOpSpinning, "0");
        options.AddConfigEntry(kOrtSessionOptionsConfigDisablePrepacking, "1");
        options.AddConfigEntry(kOrtSessionOptionsConfigForceSpinningStop, "1");
    }
};

// 当前进程只保留一个 decoder context。
std::mutex g_decoder_mutex;
std::shared_ptr<ModelSessionContext> g_decoder_context;

inline double elapsed_ms(const std::chrono::steady_clock::time_point& start,
                         const std::chrono::steady_clock::time_point& end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

bool has_illegal_path_chars(const char* path) {
    if (!path) {
        return true;
    }

    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(path); *p != '\0'; ++p) {
        if (*p < 32U) {
            return true;
        }
    }
    return false;
}

bool has_expected_model_extension(const char* path) {
    return path && fs::u8path(path).extension() == ".yxfh";
}

int validate_common_decode_args(const char* model_path,
                                int sample_rate,
                                const uint8_t* in_bytes,
                                int in_len,
                                int16_t* out_pcm) {
    if (!model_path || model_path[0] == '\0') {
        return FH_ERR_MODEL_PATH;
    }
    if (has_illegal_path_chars(model_path) || !has_expected_model_extension(model_path)) {
        return FH_ERR_INVALID_FORMAT;
    }
    if (!in_bytes) {
        return FH_ERR_INPUT_NULL;
    }
    if (!out_pcm) {
        return FH_ERR_OUTPUT_NULL;
    }
    if (in_len < 0) {
        return FH_ERR_INVALID_ARGUMENT;
    }
    if (sample_rate < kMinSupportedSampleRate || sample_rate > kMaxSupportedSampleRate) {
        return FH_ERR_INVALID_SAMPLE_RATE;
    }
    return FH_SUCCESS;
}

std::shared_ptr<ModelSessionContext> get_or_create_decoder_context(const char* model_path) {
    if (!model_path || model_path[0] == '\0') {
        throw ModelException(FH_ERR_MODEL_PATH, "Decoder model path is empty");
    }

    std::lock_guard<std::mutex> lock(g_decoder_mutex);
    const std::string requested_path(model_path);
    if (g_decoder_context && g_decoder_context->model_path == requested_path) {
        return g_decoder_context;
    }

    g_decoder_context = std::make_shared<ModelSessionContext>(
        "dec", requested_path, kPackagePassword, "[decode-load]");
    return g_decoder_context;
}

// 把 decoder 输出的 float 波形转换为 16bit PCM。
// 这里不再做“每段音频自动拉满”的归一化，避免把底噪和电音一起抬高。
void process_audio_float_to_int16(const float* input, size_t count, int16_t* output) {
    float max_value = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const float value = std::abs(input[i]);
        if (value > max_value) {
            max_value = value;
        }
    }

    if (max_value < kOutputSilenceThreshold) {
        std::memset(output, 0, count * sizeof(int16_t));
        return;
    }

    float scale = 1.0f;
    if (max_value <= 1.5f) {
        scale = kNormalizedPcmScale;
    } else if (max_value > 32767.0f) {
        scale = 32767.0f / max_value;
    }

    for (size_t i = 0; i < count; ++i) {
        float value = input[i] * scale;
        if (value > 32767.0f) {
            value = 32767.0f;
        }
        if (value < -32768.0f) {
            value = -32768.0f;
        }
        output[i] = static_cast<int16_t>(value);
    }
}

// 解码主流程：
// 1. 从压缩比特流中逐个拆出 token
// 2. 送入 decoder session 推理
// 3. float 波形转 int16
// 4. 如有需要再重采样到宿主要求的输出采样率
int process_decode_oneshot(const std::shared_ptr<ModelSessionContext>& context,
                           int sample_rate,
                           const uint8_t* in_bytes,
                           int in_len,
                           int16_t* out_pcm) {
    if (!in_bytes || in_len <= 0) {
        return 0;
    }

    const auto infer_start = std::chrono::steady_clock::now();
    BitStreamState bit_state{};

    const uint8_t* current_ptr = in_bytes;
    int current_len = in_len;
    int64_t token = 0;

    // 这里的 token_bits 必须严格匹配部署包码率画像，否则会直接拆错 token。
    std::vector<int64_t> all_tokens;
    all_tokens.reserve(static_cast<size_t>(in_len) * 2);

    const auto parse_start = std::chrono::steady_clock::now();
    while (BitUtils::get_token(bit_state, &current_ptr, &current_len, context->profile.token_bits, &token)) {
        all_tokens.push_back(token);
    }
    const auto parse_end = std::chrono::steady_clock::now();
    if (all_tokens.empty()) {
        return 0;
    }
    log_stream("[decode-time] token parse: ", elapsed_ms(parse_start, parse_end), " ms");

    std::vector<int64_t> input_shape = {1, static_cast<int64_t>(all_tokens.size())};
    Ort::MemoryInfo mem_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

    const auto tensor_start = std::chrono::steady_clock::now();
    Ort::Value input_tensor = Ort::Value::CreateTensor<int64_t>(
        mem_info, all_tokens.data(), all_tokens.size(), input_shape.data(), input_shape.size());
    const auto tensor_end = std::chrono::steady_clock::now();
    log_stream("[decode-time] input tensor build: ", elapsed_ms(tensor_start, tensor_end), " ms");

    const char* input_names[] = {context->input_name.c_str()};
    const char* output_names[] = {context->output_name.c_str()};

    const auto run_start = std::chrono::steady_clock::now();
    auto outputs = context->session->Run(
        Ort::RunOptions{nullptr}, input_names, &input_tensor, 1, output_names, 1);
    const auto run_end = std::chrono::steady_clock::now();
    log_stream("[decode-time] session run: ", elapsed_ms(run_start, run_end), " ms");

    const size_t total_samples = outputs[0].GetTensorTypeAndShapeInfo().GetElementCount();
    float* output_raw = outputs[0].GetTensorMutableData<float>();

    std::vector<int16_t> pcm_16k(total_samples);
    std::vector<int16_t> enhanced_pcm_16k;
    const auto convert_start = std::chrono::steady_clock::now();
    process_audio_float_to_int16(output_raw, total_samples, pcm_16k.data());
    const auto convert_end = std::chrono::steady_clock::now();
    log_stream("[decode-time] float->int16: ", elapsed_ms(convert_start, convert_end), " ms");

    const int16_t* output_ptr = pcm_16k.data();
    size_t output_samples = total_samples;
    const auto enhance_start = std::chrono::steady_clock::now();
    if (WebRtcAudioEnhancer::process(pcm_16k.data(),
                                     static_cast<int>(total_samples),
                                     16000,
                                     enhanced_pcm_16k,
                                     "[decode-apm]")) {
        output_ptr = enhanced_pcm_16k.data();
        output_samples = enhanced_pcm_16k.size();
    }
    const auto enhance_end = std::chrono::steady_clock::now();
    log_stream("[decode-time] postprocess enhance: ", elapsed_ms(enhance_start, enhance_end), " ms");

    if (sample_rate != 16000) {
        // 解码模型默认输出 16k，如宿主要求不同采样率则在最后一步转换。
        std::vector<int16_t> resampled_pcm;
        const auto resample_start = std::chrono::steady_clock::now();
        AudioResampler::resample(
            output_ptr, static_cast<int>(output_samples), 16000, sample_rate, resampled_pcm);
        const auto resample_end = std::chrono::steady_clock::now();
        std::memcpy(out_pcm, resampled_pcm.data(), resampled_pcm.size() * sizeof(int16_t));
        log_stream("[decode-time] resample from 16k: ", elapsed_ms(resample_start, resample_end), " ms");
        log_stream("[decode-time] infer_oneshot total: ", elapsed_ms(infer_start, resample_end), " ms");
        return static_cast<int>(resampled_pcm.size());
    }

    const auto copy_start = std::chrono::steady_clock::now();
    std::memcpy(out_pcm, output_ptr, output_samples * sizeof(int16_t));
    const auto copy_end = std::chrono::steady_clock::now();
    log_stream("[decode-time] output copy: ", elapsed_ms(copy_start, copy_end), " ms");
    log_stream("[decode-time] infer_oneshot total: ", elapsed_ms(infer_start, copy_end), " ms");
    return static_cast<int>(output_samples);
}

}  // namespace

extern "C" {

// C 风格稳定导出接口，供 JNI 或其它宿主直接调用。
int decode(const char* model_path,
           int sample_rate,
           const uint8_t* in_bytes,
           int in_len,
           int16_t* out_pcm) {
    const int validation_code =
        validate_common_decode_args(model_path, sample_rate, in_bytes, in_len, out_pcm);
    if (validation_code != FH_SUCCESS) {
        return validation_code;
    }
    if (in_len == 0) {
        return 0;
    }

    try {
        auto context = get_or_create_decoder_context(model_path);
        return process_decode_oneshot(context, sample_rate, in_bytes, in_len, out_pcm);
    } catch (const ModelException& e) {
        log_stream("[decode-error] ", e.what());
        return e.code();
    } catch (const Ort::Exception& e) {
        log_stream("[decode-error] Ort::Exception: ", e.what());
        return FH_ERR_MODEL_RUN;
    } catch (const std::bad_alloc&) {
        log_line("[decode-error] bad_alloc");
        return FH_ERR_MEMORY;
    } catch (const std::exception& e) {
        log_stream("[decode-error] std::exception: ", e.what());
        return FH_ERR_UNKNOWN;
    } catch (...) {
        log_line("[decode-error] unknown exception");
        return FH_ERR_UNKNOWN;
    }
}

FH_API void decode_destroy() {
    // 主动释放 decoder session；下次 decode 会重新建 session。
    std::lock_guard<std::mutex> lock(g_decoder_mutex);
    g_decoder_context.reset();
}

}  // extern "C"
