// readmodel.cpp
// 负责 .yxfh 包的解密与目标文件提取。
// 当前正式部署路径只会解密 graph.onnx，不会整体把权重拉进内存。
#include "log_utils.h"
#include "readmodel.h"

#include <openssl/evp.h>
#include <openssl/sha.h>

#include <chrono>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
static size_t get_current_memory() {
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<size_t>(pmc.WorkingSetSize);
    }
    return 0;
}
static size_t get_peak_memory() {
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<size_t>(pmc.PeakWorkingSetSize);
    }
    return 0;
}
#else
#include <sys/resource.h>
#include <unistd.h>
static size_t get_current_memory() {
    std::ifstream statm("/proc/self/statm");
    long total_pages = 0;
    long rss_pages = 0;
    if (statm >> total_pages >> rss_pages) {
        long page_size = sysconf(_SC_PAGESIZE);
        return static_cast<size_t>(rss_pages) * static_cast<size_t>(page_size);
    }
    return 0;
}
static size_t get_peak_memory() {
    struct rusage r_usage;
    getrusage(RUSAGE_SELF, &r_usage);
#ifdef __APPLE__
    return static_cast<size_t>(r_usage.ru_maxrss);
#else
    return static_cast<size_t>(r_usage.ru_maxrss) * 1024;
#endif
}
#endif

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

// 统一的毫秒耗时计算工具，方便和其它模块保持相同日志口径。
static inline double elapsed_ms(const std::chrono::steady_clock::time_point& start,
                                const std::chrono::steady_clock::time_point& end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

static double bytes_to_mb(size_t bytes) {
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

// 调试诊断用的内存打点，正式流程里保留实现，日志是否输出由 log_utils 控制。
static void log_memory_checkpoint(const std::string& stage, const char* log_tag) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2)
        << log_tag << " " << stage
        << ": rss=" << bytes_to_mb(get_current_memory())
        << " MB, peak=" << bytes_to_mb(get_peak_memory()) << " MB";
    log_line(oss.str());
}

// 读取包内自定义头时统一按小端解析。
static u32 read_u32_le_local(const char *&p) {
    u32 v = (uint8_t)p[0] | ((uint8_t)p[1] << 8) | ((uint8_t)p[2] << 16) | ((uint8_t)p[3] << 24);
    p += 4;
    return v;
}
static u64 read_u64_le_local(const char *&p) {
    u64 v = 0;
    for (int i = 0; i < 8; i++) v |= (u64)(uint8_t)p[i] << (8 * i);
    p += 8;
    return v;
}

// 对内存区块做 AES-128-CBC 解密。
// 这里处理的是部署包的“加密负载区”，不是单个 onnx 权重文件。
static std::vector<u8> aes128_cbc_decrypt_span(const u8* cipher_ptr, size_t cipher_len,
                                               const u8 key[16], const u8 iv[16]) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) throw std::runtime_error("EVP_CIPHER_CTX_new failed");
    if (1 != EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, key, iv)) {
        EVP_CIPHER_CTX_free(ctx);
        throw std::runtime_error("DecryptInit failed");
    }
    std::vector<u8> out(cipher_len + EVP_CIPHER_block_size(EVP_aes_128_cbc()));
    int outl = 0;
    if (1 != EVP_DecryptUpdate(ctx, out.data(), &outl, cipher_ptr, (int)cipher_len)) {
        EVP_CIPHER_CTX_free(ctx);
        throw std::runtime_error("DecryptUpdate failed");
    }
    int outl2 = 0;
    if (1 != EVP_DecryptFinal_ex(ctx, out.data() + outl, &outl2)) {
        EVP_CIPHER_CTX_free(ctx);
        throw std::runtime_error("DecryptFinal failed");
    }
    out.resize(outl + outl2);
    EVP_CIPHER_CTX_free(ctx);
    return out;
}

// 读取整个 .yxfh 文件，并完成：
// 1. 头部校验
// 2. PBKDF2 派生密钥
// 3. AES 解密整个负载区
static std::vector<u8> read_and_decrypt_package(const std::string& enc_file,
                                                const std::string& password,
                                                const char* log_tag) {
    const auto total_start = std::chrono::steady_clock::now();
    log_memory_checkpoint("before package read", log_tag);

    const auto read_start = std::chrono::steady_clock::now();
    std::ifstream ifs(enc_file, std::ios::binary | std::ios::ate);
    if (!ifs) throw std::runtime_error("Cannot open enc file: " + enc_file);
    std::streamsize sz = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::vector<u8> all((size_t)sz);
    if (!ifs.read(reinterpret_cast<char *>(all.data()), sz)) throw std::runtime_error("read enc failed");
    ifs.close();
    const auto read_end = std::chrono::steady_clock::now();
    log_stream(log_tag, " package read: ", elapsed_ms(read_start, read_end),
               " ms, size=", sz, " bytes");
    log_memory_checkpoint("after package read", log_tag);

    if (all.size() < 8 + 16 + 16 + 8) throw std::runtime_error("enc file too small");
    const char *p = reinterpret_cast<const char *>(all.data());
    const char magic_ref[8] = {'E', 'N', 'C', 'D', 'I', 'R', '1', '\0'};
    if (std::memcmp(p, magic_ref, 8) != 0) throw std::runtime_error("magic mismatch");
    p += 8;

    u8 salt[16], iv[16];
    std::memcpy(salt, p, 16);
    p += 16;
    std::memcpy(iv, p, 16);
    p += 16;
    u64 cipher_len = read_u64_le_local(p);

    size_t header_consumed = (p - reinterpret_cast<const char *>(all.data()));
    if (header_consumed + cipher_len > all.size()) {
        throw std::runtime_error("cipher_len inconsistent with file size");
    }

    const u8 *cipher_ptr = all.data() + header_consumed;

    u8 key[16];
    // 口令学派生固定走 PBKDF2-HMAC-SHA256，迭代次数与打包侧保持一致。
    const auto kdf_start = std::chrono::steady_clock::now();
    if (1 != PKCS5_PBKDF2_HMAC(
                 password.c_str(), (int)password.size(), salt, sizeof(salt), 10000, EVP_sha256(), sizeof(key), key)) {
        throw std::runtime_error("PBKDF2 failed");
    }
    const auto kdf_end = std::chrono::steady_clock::now();
    log_stream(log_tag, " PBKDF2: ", elapsed_ms(kdf_start, kdf_end), " ms");
    log_memory_checkpoint("after PBKDF2", log_tag);

    const auto decrypt_start = std::chrono::steady_clock::now();
    auto plain = aes128_cbc_decrypt_span(cipher_ptr, static_cast<size_t>(cipher_len), key, iv);
    const auto decrypt_end = std::chrono::steady_clock::now();
    log_stream(log_tag, " AES decrypt: ", elapsed_ms(decrypt_start, decrypt_end),
               " ms, plain_size=", plain.size(), " bytes");
    log_stream(log_tag, " decrypt payload total: ",
               elapsed_ms(total_start, decrypt_end), " ms");
    log_memory_checkpoint("after AES decrypt", log_tag);

    return plain;
}

// 解包整个负载，适合调试查看包内内容。
std::unordered_map<std::string, std::vector<char>> decrypt_package(const std::string& enc_file,
                                                                   const std::string& password,
                                                                   const char* log_tag) {
    const auto total_start = std::chrono::steady_clock::now();
    auto plain = read_and_decrypt_package(enc_file, password, log_tag);

    const auto parse_start = std::chrono::steady_clock::now();
    const char *q = reinterpret_cast<const char *>(plain.data());
    u32 file_count = read_u32_le_local(q);
    std::unordered_map<std::string, std::vector<char>> files;

    for (u32 i = 0; i < file_count; i++) {
        u32 path_len = read_u32_le_local(q);
        if ((size_t)(plain.data() + plain.size() - reinterpret_cast<const u8 *>(q)) < path_len)
            throw std::runtime_error("overflow path_len");
        std::string path(q, path_len);
        q += path_len;
        u64 data_len = read_u64_le_local(q);
        if ((size_t)(plain.data() + plain.size() - reinterpret_cast<const u8 *>(q)) < data_len)
            throw std::runtime_error("overflow data_len");
        std::vector<char> dat(reinterpret_cast<const char *>(q), reinterpret_cast<const char *>(q + data_len));
        q += data_len;
        files.emplace(std::move(path), std::move(dat));
    }
    const auto parse_end = std::chrono::steady_clock::now();
    log_stream(log_tag, " package parse: ", elapsed_ms(parse_start, parse_end),
               " ms, file_count=", file_count);
    log_stream(log_tag, " decrypt_package total: ",
               elapsed_ms(total_start, parse_end), " ms");
    log_memory_checkpoint("after package parse", log_tag);
    return files;
}

// 只抽取一个目标文件。
// 正式运行时用它只解出 graph.onnx，避免把不需要的内容全部留在内存中。
std::vector<char> decrypt_package_file(const std::string& enc_file,
                                       const std::string& password,
                                       const std::string& preferred_file,
                                       std::string* resolved_name,
                                       const char* log_tag) {
    const auto total_start = std::chrono::steady_clock::now();
    auto plain = read_and_decrypt_package(enc_file, password, log_tag);

    const auto scan_start = std::chrono::steady_clock::now();
    const char* q = reinterpret_cast<const char*>(plain.data());
    u32 file_count = read_u32_le_local(q);

    std::string fallback_name;
    const char* fallback_ptr = nullptr;
    u64 fallback_len = 0;

    // 优先精确命中 preferred_file；
    // 如果包内命名有差异，则退化到第一个 .onnx 文件，方便调试阶段排障。
    for (u32 i = 0; i < file_count; ++i) {
        u32 path_len = read_u32_le_local(q);
        if ((size_t)(plain.data() + plain.size() - reinterpret_cast<const u8 *>(q)) < path_len) {
            throw std::runtime_error("overflow path_len");
        }

        std::string path(q, path_len);
        q += path_len;

        u64 data_len = read_u64_le_local(q);
        if ((size_t)(plain.data() + plain.size() - reinterpret_cast<const u8 *>(q)) < data_len) {
            throw std::runtime_error("overflow data_len");
        }

        const char* data_ptr = reinterpret_cast<const char*>(q);
        bool is_preferred = (path == preferred_file);
        bool is_onnx = path.find(".onnx") != std::string::npos;

        if (is_preferred || (fallback_ptr == nullptr && is_onnx)) {
            fallback_name = path;
            fallback_ptr = data_ptr;
            fallback_len = data_len;
            if (is_preferred) {
                q += data_len;
                break;
            }
        }

        q += data_len;
    }

    const auto scan_end = std::chrono::steady_clock::now();
    log_stream(log_tag, " package scan target: ", elapsed_ms(scan_start, scan_end),
               " ms, preferred=", preferred_file,
               ", resolved=", (fallback_ptr ? fallback_name : std::string("<none>")),
               ", file_count=", file_count);
    log_memory_checkpoint("after package scan target", log_tag);

    if (!fallback_ptr) {
        throw std::runtime_error("Invalid model package");
    }

    // 这里只复制目标文件对应的字节块，避免不必要的二次分配。
    const auto extract_start = std::chrono::steady_clock::now();
    std::vector<char> target(fallback_ptr, fallback_ptr + fallback_len);
    const auto extract_end = std::chrono::steady_clock::now();
    log_stream(log_tag, " extract target file: ",
               elapsed_ms(extract_start, extract_end),
               " ms, bytes=", fallback_len);
    log_memory_checkpoint("after extract target file", log_tag);

    if (resolved_name) {
        *resolved_name = fallback_name;
    }

    const auto total_end = std::chrono::steady_clock::now();
    log_stream(log_tag, " decrypt_package_file total: ",
               elapsed_ms(total_start, total_end), " ms");
    log_memory_checkpoint("after decrypt_package_file total", log_tag);
    return target;
}
