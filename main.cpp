#include "api_decode.h"
#include "api_encode.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct EncodeResult {
    int encoded_len = 0;
};

struct DecodeResult {
    int sample_count = 0;
};

constexpr int kDefaultSampleRate = 16000;
constexpr int kMinSupportedSampleRate = 8000;
constexpr int kMaxSupportedSampleRate = 48000;

struct FileRunResult {
    std::string relative_name;
    size_t input_samples = 0;
    int encoded_len = 0;
    size_t bit_file_bytes = 0;
    int decoded_samples = 0;
    size_t expected_decoded_samples = 0;
    fs::path bit_path;
    fs::path pcm_path;
};

static bool write_bit_file(const fs::path& bit_path, const uint8_t* data, size_t nbytes) {
    std::ofstream output(bit_path, std::ios::binary);
    if (!output) {
        return false;
    }
    output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(nbytes));
    return static_cast<bool>(output);
}

static bool write_pcm_file(const fs::path& pcm_path, const int16_t* data, size_t sample_count) {
    std::ofstream output(pcm_path, std::ios::binary);
    if (!output) {
        return false;
    }
    output.write(reinterpret_cast<const char*>(data),
                 static_cast<std::streamsize>(sample_count * sizeof(int16_t)));
    return static_cast<bool>(output);
}

static std::vector<int16_t> read_pcm_file(const fs::path& pcm_path) {
    std::ifstream input(pcm_path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("Failed to open PCM file: " + pcm_path.string());
    }

    const std::streamsize file_size = input.tellg();
    input.seekg(0, std::ios::beg);
    if (file_size <= 0 || (file_size % static_cast<std::streamsize>(sizeof(int16_t))) != 0) {
        throw std::runtime_error("Invalid PCM file size: " + pcm_path.string());
    }

    std::vector<int16_t> pcm(static_cast<size_t>(file_size / sizeof(int16_t)));
    if (!input.read(reinterpret_cast<char*>(pcm.data()), file_size)) {
        throw std::runtime_error("Failed to read PCM file: " + pcm_path.string());
    }

    return pcm;
}

static bool has_illegal_path_chars(const std::string& value) {
    for (unsigned char ch : value) {
        if (ch < 32U) {
            return true;
        }
    }
    return false;
}

static bool is_valid_model_path_arg(const char* value) {
    if (!value || value[0] == '\0') {
        return false;
    }

    const std::string path_str(value);
    return !has_illegal_path_chars(path_str) && fs::path(path_str).extension() == ".yxfh";
}

static int parse_sample_rate_or_default(const char* value,
                                        int fallback,
                                        const char* arg_name) {
    if (!value || value[0] == '\0') {
        return fallback;
    }

    try {
        size_t pos = 0;
        const int parsed = std::stoi(value, &pos);
        if (pos != std::string(value).size() ||
            parsed < kMinSupportedSampleRate ||
            parsed > kMaxSupportedSampleRate) {
            std::cerr << "Warning: invalid " << arg_name
                      << "=\"" << value << "\", fallback to " << fallback << std::endl;
            return fallback;
        }
        return parsed;
    } catch (const std::exception&) {
        std::cerr << "Warning: failed to parse " << arg_name
                  << "=\"" << value << "\", fallback to " << fallback << std::endl;
        return fallback;
    }
}

static bool is_under_directory(const fs::path& candidate, const fs::path& root) {
    if (root.empty()) {
        return false;
    }

    const fs::path normalized_candidate = fs::weakly_canonical(candidate);
    const fs::path normalized_root = fs::weakly_canonical(root);
    const auto root_it = normalized_root.begin();
    auto cand_it = normalized_candidate.begin();

    for (auto it = root_it; it != normalized_root.end(); ++it, ++cand_it) {
        if (cand_it == normalized_candidate.end() || *cand_it != *it) {
            return false;
        }
    }
    return true;
}

static bool has_suffix(const std::string& value, const std::string& suffix) {
    if (value.size() < suffix.size()) {
        return false;
    }
    return value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static std::vector<fs::path> collect_pcm_files(const fs::path& input_dir, const fs::path& output_dir) {
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(input_dir)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        if (is_under_directory(entry.path(), output_dir)) {
            continue;
        }
        if (entry.path().extension() == ".pcm" &&
            !has_suffix(entry.path().filename().string(), ".decoded.pcm")) {
            files.push_back(entry.path());
        }
    }

    std::sort(files.begin(), files.end());
    return files;
}

static EncodeResult run_encode_once(const char* model_path,
                                    int sample_rate,
                                    const std::vector<int16_t>& pcm,
                                    std::vector<uint8_t>& encoded_bytes) {
    const int encoded_len =
        encode(model_path, sample_rate, pcm.data(), static_cast<int>(pcm.size()), encoded_bytes.data());

    if (encoded_len < 0) {
        throw std::runtime_error("Encode failed with error code: " + std::to_string(encoded_len));
    }

    return {encoded_len};
}

static DecodeResult run_decode_once(const char* model_path,
                                    int sample_rate,
                                    const std::vector<uint8_t>& encoded_bytes,
                                    int encoded_len,
                                    std::vector<int16_t>& decoded_pcm) {
    const int sample_count =
        decode(model_path, sample_rate, encoded_bytes.data(), encoded_len, decoded_pcm.data());

    if (sample_count < 0) {
        throw std::runtime_error("Decode failed with error code: " + std::to_string(sample_count));
    }

    return {sample_count};
}

static FileRunResult process_one_file(const fs::path& input_path,
                                      const fs::path& input_root,
                                      const fs::path& output_root,
                                      const char* enc_model,
                                      const char* dec_model,
                                      int input_sr,
                                      int output_sr) {
    const std::vector<int16_t> input_pcm = read_pcm_file(input_path);

    std::vector<uint8_t> encoded_bytes(input_pcm.size() * sizeof(int16_t));
    const size_t estimated_samples =
        static_cast<size_t>(std::ceil(static_cast<double>(input_pcm.size()) *
                                      static_cast<double>(output_sr) /
                                      static_cast<double>(input_sr) * 1.3)) +
        4096;
    std::vector<int16_t> decoded_pcm(estimated_samples);

    const EncodeResult enc = run_encode_once(enc_model, input_sr, input_pcm, encoded_bytes);
    const DecodeResult dec =
        run_decode_once(dec_model, output_sr, encoded_bytes, enc.encoded_len, decoded_pcm);

    const fs::path relative_path = fs::relative(input_path, input_root);
    const fs::path file_output_dir = output_root / relative_path.parent_path();
    fs::create_directories(file_output_dir);

    const std::string stem = relative_path.stem().string();
    const fs::path bit_path = file_output_dir / (stem + ".bit");
    const fs::path pcm_path = file_output_dir / (stem + ".decoded.pcm");

    if (!write_bit_file(bit_path, encoded_bytes.data(), static_cast<size_t>(enc.encoded_len))) {
        throw std::runtime_error("Failed to write bit output: " + bit_path.string());
    }
    if (!write_pcm_file(pcm_path, decoded_pcm.data(), static_cast<size_t>(dec.sample_count))) {
        throw std::runtime_error("Failed to write PCM output: " + pcm_path.string());
    }

    const size_t expected_decoded_samples =
        static_cast<size_t>(std::llround(static_cast<double>(input_pcm.size()) *
                                         static_cast<double>(output_sr) /
                                         static_cast<double>(input_sr)));

    return {
        relative_path.string(),
        input_pcm.size(),
        enc.encoded_len,
        fs::file_size(bit_path),
        dec.sample_count,
        expected_decoded_samples,
        bit_path,
        pcm_path,
    };
}

static void print_summary(const std::vector<FileRunResult>& results) {
    long long total_encoded_bytes = 0;
    long long total_decoded_samples = 0;
    size_t encoded_bytes_match_count = 0;
    size_t decoded_length_match_count = 0;

    std::cout << "------------------------------------------------" << std::endl;
    std::cout << "Per-file Size Check" << std::endl;
    for (const auto& result : results) {
        total_encoded_bytes += result.encoded_len;
        total_decoded_samples += result.decoded_samples;
        const bool encoded_bytes_match = result.bit_file_bytes == static_cast<size_t>(result.encoded_len);
        const bool decoded_length_match = result.decoded_samples == static_cast<int>(result.expected_decoded_samples);
        encoded_bytes_match_count += encoded_bytes_match ? 1 : 0;
        decoded_length_match_count += decoded_length_match ? 1 : 0;

        std::cout << result.relative_name
                  << " | encoded_bytes=" << result.encoded_len
                  << " | bit_file_bytes=" << result.bit_file_bytes
                  << " | bytes_ok=" << (encoded_bytes_match ? "YES" : "NO")
                  << " | decoded_samples=" << result.decoded_samples
                  << " | expected_samples=" << result.expected_decoded_samples
                  << " | length_ok=" << (decoded_length_match ? "YES" : "NO")
                  << std::endl;
    }

    std::cout << "------------------------------------------------" << std::endl;
    std::cout << "Files: " << results.size() << std::endl;
    std::cout << "Encoded bytes total: " << total_encoded_bytes
              << " | bytes_ok=" << encoded_bytes_match_count << "/" << results.size() << std::endl;
    std::cout << "Decoded samples total: " << total_decoded_samples
              << " | length_ok=" << decoded_length_match_count << "/" << results.size() << std::endl;
    std::cout << "------------------------------------------------" << std::endl;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc < 5) {
        std::cout << "Usage: ./app <enc_model.yxfh> <dec_model.yxfh> <pcm_dir> <out_dir> [in_sr] [out_sr]" << std::endl;
        std::cout << "Example: ./app model/enc.yxfh model/dec.yxfh test batch_out 16000 16000" << std::endl;
        return -1;
    }

    const char* enc_model = argv[1];
    const char* dec_model = argv[2];
    const fs::path input_dir = argv[3];
    const fs::path output_dir = argv[4];

    const int input_sr = (argc >= 6)
                             ? parse_sample_rate_or_default(argv[5], kDefaultSampleRate, "in_sr")
                             : kDefaultSampleRate;
    const int output_sr = (argc >= 7)
                              ? parse_sample_rate_or_default(argv[6], kDefaultSampleRate, "out_sr")
                              : kDefaultSampleRate;

    try {
        if (!is_valid_model_path_arg(enc_model)) {
            throw std::runtime_error("Invalid encoder model path or extension: " + std::string(enc_model ? enc_model : ""));
        }
        if (!is_valid_model_path_arg(dec_model)) {
            throw std::runtime_error("Invalid decoder model path or extension: " + std::string(dec_model ? dec_model : ""));
        }
        if (!fs::exists(enc_model) || !fs::is_regular_file(enc_model)) {
            throw std::runtime_error("Encoder model does not exist: " + std::string(enc_model));
        }
        if (!fs::exists(dec_model) || !fs::is_regular_file(dec_model)) {
            throw std::runtime_error("Decoder model does not exist: " + std::string(dec_model));
        }
        if (!fs::exists(input_dir) || !fs::is_directory(input_dir)) {
            throw std::runtime_error("Input directory does not exist: " + input_dir.string());
        }
        if (output_dir.empty()) {
            throw std::runtime_error("Output directory is empty");
        }

        fs::create_directories(output_dir);
        const std::vector<fs::path> pcm_files = collect_pcm_files(input_dir, output_dir);
        if (pcm_files.empty()) {
            throw std::runtime_error("No .pcm files found under: " + input_dir.string());
        }

        std::cout << "------------------------------------------------" << std::endl;
        std::cout << "Input Dir : " << input_dir << std::endl;
        std::cout << "Output Dir: " << output_dir << std::endl;
        std::cout << "PCM Files : " << pcm_files.size() << std::endl;
        std::cout << "Input SR  : " << input_sr << " | Output SR: " << output_sr << std::endl;
        std::cout << "Session behavior: first file loads session, later files reuse it until process exit." << std::endl;
        std::cout << "------------------------------------------------" << std::endl;

        std::vector<FileRunResult> results;
        results.reserve(pcm_files.size());

        for (size_t i = 0; i < pcm_files.size(); ++i) {
            const fs::path& pcm_path = pcm_files[i];
            std::cout << "[" << (i + 1) << "/" << pcm_files.size() << "] "
                      << fs::relative(pcm_path, input_dir).string() << std::endl;

            const FileRunResult result =
                process_one_file(pcm_path, input_dir, output_dir, enc_model, dec_model, input_sr, output_sr);

            const bool encoded_bytes_match = result.bit_file_bytes == static_cast<size_t>(result.encoded_len);
            const bool decoded_length_match = result.decoded_samples == static_cast<int>(result.expected_decoded_samples);

            std::cout << "  encoded_bytes=" << result.encoded_len
                      << " | bit_file_bytes=" << result.bit_file_bytes
                      << " | bytes_ok=" << (encoded_bytes_match ? "YES" : "NO")
                      << " | decoded_samples=" << result.decoded_samples
                      << " | expected_samples=" << result.expected_decoded_samples
                      << " | length_ok=" << (decoded_length_match ? "YES" : "NO")
                      << " | bit=" << result.bit_path.string()
                      << " | pcm=" << result.pcm_path.string()
                      << std::endl;

            results.push_back(result);
        }

        print_summary(results);

        encode_destroy();
        decode_destroy();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << std::endl;
        encode_destroy();
        decode_destroy();
        return -1;
    }
}
