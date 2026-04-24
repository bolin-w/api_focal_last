#include "api_encode.h"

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

// 当前发布版采用固定口令解密 graph 包；权重文件保持明文路径直载。
constexpr const char* kPackagePassword = "lgz131128";
// 编码前做一个很轻的静音门限，避免极小噪声被当作有效输入放大。
constexpr int16_t kSilenceThreshold = 50;
// 线程数设为 0，表示交给 ORT 使用默认策略。
constexpr int kOrtIntraOpThreads = 0;
constexpr int kOrtInterOpThreads = 0;
constexpr int kMinSupportedSampleRate = 8000;
constexpr int kMaxSupportedSampleRate = 48000;
// 正式部署版只认这一种模式命名，避免运行时兼容过宽导致误加载。
constexpr const char* kExpectedMode = "bl_fmn_nrt";
// .yxfh 包里只允许提取 graph.onnx 作为临时明文结构文件。
constexpr const char* kExpectedGraphName = "graph.onnx";

// 由部署包文件名解析出来的模型画像。
// 编码和解码都依赖这里的 bitrate / stride / token_bits 做运行时行为约束。
struct ModelProfile {
    std::string kind;
    std::string mode;
    std::string version;
    int bitrate = 0;
    int stride = 0;
    int token_bits = 0;
};

// 统一用带错误码的异常在内部传播失败原因，
// 这样最外层 C 接口只需要把异常转换成稳定的 FH_ERR_* 返回值。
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

// 单个方向（这里是 encoder）的常驻运行上下文。
// 它的生命周期与 session 复用策略绑定：首次创建，后续重复使用，显式 destroy 时释放。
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

    // 构造时完成以下所有重操作：
    // 1. 检查模型命名是否合法
    // 2. 检查 sibling .weights 是否存在
    // 3. 仅解密 graph.onnx
    // 4. 落临时明文图文件
    // 5. 创建 ORT session 并缓存输入输出名
    ModelSessionContext(const std::string& expected_kind,
                        const std::string& model_path_in,
                        const std::string& password,
                        const std::string& log_tag_in)
        : model_path(model_path_in),
          log_tag(log_tag_in),
          env(ORT_LOGGING_LEVEL_ERROR, "SpeechEnc") {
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

    // 析构时除了释放 ORT session，还会顺带删除临时解密出的 graph.onnx，
    // 保证运行目录里不会长期残留明文结构文件。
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
        // Windows 下 ORT 需要宽字符路径，Linux/Android 下直接传 UTF-8 即可。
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

    // 不同码率对应固定的 stride/token_bits 组合。
    // 码率由 "每秒帧数 * 每帧 token_bits" 得到：
    // - 12.5 fps  <-> stride 1280
    // - 25 fps    <-> stride 640
    // - 50 fps    <-> stride 320
    // 这里不做兜底兼容，未知码率直接报错，避免把错误模型静默跑起来。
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

    // 运行时只接受正式命名格式：
    // speech_enc_bl_fmn_nrt_<150|160|200|250|300|350|400|450|500|550|600>.<version>.yxfh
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

    // sibling 权重路径规则：与 .yxfh 同目录、同 stem，只改扩展名为 .weights。
    static std::string build_weights_path(const fs::path& model_file) {
        return (model_file.parent_path() / (model_file.stem().string() + ".weights")).string();
    }

    // 临时 graph 文件名中带上进程号和时间戳，尽量避免多进程或快速重建时互相覆盖。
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
        // graph.onnx 很小，这里直接整块落盘，换取后续通过文件路径创建 session。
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
        // 发布版默认保守配置：
        // - 顺序执行
        // - 默认线程策略
        // - 尽量减少 arena / prepacking 带来的额外常驻开销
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

// 当前 SDK 只维护一个全局 encoder context。
// 同一路径重复调用 encode 时直接复用；路径变化时重建。
std::mutex g_encoder_mutex;
std::shared_ptr<ModelSessionContext> g_encoder_context;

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

int validate_common_encode_args(const char* model_path,
                                int sample_rate,
                                const int16_t* in_pcm,
                                int pcm_len,
                                uint8_t* out_bytes) {
    if (!model_path || model_path[0] == '\0') {
        return FH_ERR_MODEL_PATH;
    }
    if (has_illegal_path_chars(model_path) || !has_expected_model_extension(model_path)) {
        return FH_ERR_INVALID_FORMAT;
    }
    if (!in_pcm) {
        return FH_ERR_INPUT_NULL;
    }
    if (!out_bytes) {
        return FH_ERR_OUTPUT_NULL;
    }
    if (pcm_len < 0) {
        return FH_ERR_INVALID_ARGUMENT;
    }
    if (sample_rate < kMinSupportedSampleRate || sample_rate > kMaxSupportedSampleRate) {
        return FH_ERR_INVALID_SAMPLE_RATE;
    }
    return FH_SUCCESS;
}

std::shared_ptr<ModelSessionContext> get_or_create_encoder_context(const char* model_path) {
    if (!model_path || model_path[0] == '\0') {
        throw ModelException(FH_ERR_MODEL_PATH, "Encoder model path is empty");
    }

    std::lock_guard<std::mutex> lock(g_encoder_mutex);
    const std::string requested_path(model_path);
    if (g_encoder_context && g_encoder_context->model_path == requested_path) {
        return g_encoder_context;
    }

    g_encoder_context = std::make_shared<ModelSessionContext>(
        "enc", requested_path, kPackagePassword, "[encode-load]");
    return g_encoder_context;
}

// 整段音频一次性送入 encoder。
// 这里没有做流式分块，是当前部署版的“单次处理一段 PCM”实现。
void infer_whole(const std::shared_ptr<ModelSessionContext>& context,
                 const std::vector<float>& full_data,
                 BitStreamState& bit_state,
                 std::vector<uint8_t>& out_vec) {
    if (full_data.empty()) {
        return;
    }

    const auto infer_start = std::chrono::steady_clock::now();
    std::vector<int64_t> input_shape = {1, static_cast<int64_t>(full_data.size())};
    Ort::MemoryInfo mem_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

    const auto tensor_start = std::chrono::steady_clock::now();
    Ort::Value input_tensor = Ort::Value::CreateTensor<float>(
        mem_info,
        const_cast<float*>(full_data.data()),
        full_data.size(),
        input_shape.data(),
        input_shape.size());
    const auto tensor_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] input tensor build: ", elapsed_ms(tensor_start, tensor_end), " ms");

    const char* input_names[] = {context->input_name.c_str()};
    const char* output_names[] = {context->output_name.c_str()};

    const auto run_start = std::chrono::steady_clock::now();
    auto outputs = context->session->Run(
        Ort::RunOptions{nullptr}, input_names, &input_tensor, 1, output_names, 1);
    const auto run_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] session run: ", elapsed_ms(run_start, run_end), " ms");

    int64_t* tokens = outputs[0].GetTensorMutableData<int64_t>();
    const size_t token_count = outputs[0].GetTensorTypeAndShapeInfo().GetElementCount();

    // 把模型输出 token 继续按 profile.token_bits 打包成紧凑字节流。
    const auto pack_start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < token_count; ++i) {
        BitUtils::put_token(bit_state, tokens[i], context->profile.token_bits, out_vec);
    }
    const auto pack_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] token packing: ", elapsed_ms(pack_start, pack_end), " ms");
    log_stream("[encode-time] infer_whole total: ", elapsed_ms(infer_start, pack_end), " ms");
}

// 编码主流程：
// 1. 输入重采样
// 2. PCM -> float
// 3. 直接按真实长度跑 encoder
// 4. token 打包并冲刷到输出字节流
int process_encode_oneshot(const std::shared_ptr<ModelSessionContext>& context,
                           int sample_rate,
                           const int16_t* in_pcm,
                           int pcm_len,
                           uint8_t* out_bytes) {
    if (!in_pcm || pcm_len <= 0) {
        return 0;
    }

    const auto total_start = std::chrono::steady_clock::now();
    BitStreamState bit_state{};

    const int16_t* process_ptr = in_pcm;
    int process_len = pcm_len;
    std::vector<int16_t> resampled_pcm;
    std::vector<int16_t> enhanced_pcm;

    if (sample_rate != 16000) {
        // 编码模型固定按 16k 工作，外部输入采样率不同则先转换。
        const auto resample_start = std::chrono::steady_clock::now();
        AudioResampler::resample(process_ptr, process_len, sample_rate, 16000, resampled_pcm);
        const auto resample_end = std::chrono::steady_clock::now();
        process_ptr = resampled_pcm.data();
        process_len = static_cast<int>(resampled_pcm.size());
        log_stream("[encode-time] resample to 16k: ", elapsed_ms(resample_start, resample_end), " ms");
    }

    // 编码前只做轻处理：在 16k PCM 上跑一遍 WebRTC 后处理封装，
    // 失败时直接回退到原始重采样结果，不阻断主链路。
    const auto enhance_start = std::chrono::steady_clock::now();
    if (WebRtcAudioEnhancer::process(process_ptr, process_len, 16000, enhanced_pcm, "[encode-apm]")) {
        process_ptr = enhanced_pcm.data();
        process_len = static_cast<int>(enhanced_pcm.size());
    }
    const auto enhance_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] light preprocess: ", elapsed_ms(enhance_start, enhance_end), " ms");

    std::vector<float> input_floats;
    input_floats.reserve(static_cast<size_t>(process_len) + static_cast<size_t>(context->profile.stride));

    const auto convert_start = std::chrono::steady_clock::now();
    for (int i = 0; i < process_len; ++i) {
        const int16_t sample = process_ptr[i];
        if (std::abs(sample) < kSilenceThreshold) {
            input_floats.push_back(0.0f);
        } else {
            input_floats.push_back(static_cast<float>(sample) / 32768.0f);
        }
    }
    const auto convert_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] pcm->float convert: ", elapsed_ms(convert_start, convert_end), " ms");

    std::vector<uint8_t> temp_out;
    const auto infer_start = std::chrono::steady_clock::now();
    infer_whole(context, input_floats, bit_state, temp_out);
    const auto infer_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] infer+pack pipeline: ", elapsed_ms(infer_start, infer_end), " ms");

    const auto flush_start = std::chrono::steady_clock::now();
    BitUtils::flush_writer(bit_state, temp_out);
    const auto flush_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] flush writer: ", elapsed_ms(flush_start, flush_end), " ms");

    if (temp_out.empty()) {
        const auto total_end = std::chrono::steady_clock::now();
        log_stream("[encode-time] process_oneshot total: ", elapsed_ms(total_start, total_end), " ms");
        return 0;
    }

    const auto copy_start = std::chrono::steady_clock::now();
    std::memcpy(out_bytes, temp_out.data(), temp_out.size());
    const auto copy_end = std::chrono::steady_clock::now();
    log_stream("[encode-time] output copy: ", elapsed_ms(copy_start, copy_end), " ms");
    log_stream("[encode-time] process_oneshot total: ", elapsed_ms(total_start, copy_end), " ms");
    return static_cast<int>(temp_out.size());
}

}  // namespace

extern "C" {

// C 风格导出接口，供 Android JNI / 其它宿主语言稳定调用。
int encode(const char* model_path,
           int sample_rate,
           const int16_t* in_pcm,
           int pcm_len,
           uint8_t* out_bytes) {
    const int validation_code =
        validate_common_encode_args(model_path, sample_rate, in_pcm, pcm_len, out_bytes);
    if (validation_code != FH_SUCCESS) {
        return validation_code;
    }
    if (pcm_len == 0) {
        return 0;
    }

    try {
        auto context = get_or_create_encoder_context(model_path);
        return process_encode_oneshot(context, sample_rate, in_pcm, pcm_len, out_bytes);
    } catch (const ModelException& e) {
        log_stream("[encode-error] ", e.what());
        return e.code();
    } catch (const Ort::Exception& e) {
        log_stream("[encode-error] Ort::Exception: ", e.what());
        return FH_ERR_MODEL_RUN;
    } catch (const std::bad_alloc&) {
        log_line("[encode-error] bad_alloc");
        return FH_ERR_MEMORY;
    } catch (const std::exception& e) {
        log_stream("[encode-error] std::exception: ", e.what());
        return FH_ERR_UNKNOWN;
    } catch (...) {
        log_line("[encode-error] unknown exception");
        return FH_ERR_UNKNOWN;
    }
}

FH_API void encode_destroy() {
    // destroy 后下次 encode 会重新走一次“加载 + 建 session”流程。
    std::lock_guard<std::mutex> lock(g_encoder_mutex);
    g_encoder_context.reset();
}

}  // extern "C"
