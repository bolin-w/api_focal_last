#include "utils.h"

#include <arpa/inet.h>  // for htonl on Linux, Windows 用 Winsock2.h

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <vector>

void write_raw_bits(const int64_t* toks_data, const std::vector<int64_t>& toks_shape, const std::string& path) {
    // 计算总长度 T
    size_t T = 1;
    int64_t max_val = 0;
    for (auto d : toks_shape) T *= d;

    for (size_t i = 0; i < T; ++i)
        if (toks_data[i] > max_val) max_val = toks_data[i];

    uint32_t vocab = static_cast<uint32_t>(max_val + 1);
    int bits = static_cast<int>(std::ceil(std::log2(vocab)));

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) {
        throw std::runtime_error("Failed to open file: " + path);
    }

    // ===== 写 shape 信息 =====
    uint64_t ndim = toks_shape.size();
    ofs.write(reinterpret_cast<const char*>(&ndim), sizeof(uint64_t));
    ofs.write(reinterpret_cast<const char*>(toks_shape.data()), ndim * sizeof(int64_t));

    // ===== 写 header (T, vocab_size) =====
    uint32_t T32 = static_cast<uint32_t>(T);
    uint32_t T_be = htonl(T32);
    uint32_t vocab_be = htonl(vocab);
    ofs.write(reinterpret_cast<const char*>(&T_be), sizeof(uint32_t));
    ofs.write(reinterpret_cast<const char*>(&vocab_be), sizeof(uint32_t));

    // ===== 写 bitstream 数据 =====
    uint8_t buf = 0;
    int nbits = 0;
    for (size_t i = 0; i < T; ++i) {
        uint32_t v = static_cast<uint32_t>(toks_data[i]);
        for (int b = bits - 1; b >= 0; --b) {  // MSB first
            uint8_t bit = (v >> b) & 1;
            buf = (buf << 1) | bit;
            nbits++;
            if (nbits == 8) {
                ofs.put(buf);
                buf = 0;
                nbits = 0;
            }
        }
    }

    // 补齐最后一个字节
    if (nbits > 0) {
        buf <<= (8 - nbits);
        ofs.put(buf);
    }

    ofs.close();
}

// ====================== 读取 ======================
RawBitsTensor read_raw_bits(const std::string& path) {
    RawBitsTensor tensor;

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) throw std::runtime_error("Failed to open file: " + path);

    // ===== 读取 shape =====
    uint64_t ndim = 0;
    ifs.read(reinterpret_cast<char*>(&ndim), sizeof(uint64_t));
    tensor.shape.resize(ndim);
    ifs.read(reinterpret_cast<char*>(tensor.shape.data()), ndim * sizeof(int64_t));

    // ===== 读取 header =====
    uint32_t T_be = 0, vocab_be = 0;
    ifs.read(reinterpret_cast<char*>(&T_be), sizeof(uint32_t));
    ifs.read(reinterpret_cast<char*>(&vocab_be), sizeof(uint32_t));

    uint32_t T = ntohl(T_be);
    tensor.vocab_size = ntohl(vocab_be);

    int bits = static_cast<int>(std::ceil(std::log2(tensor.vocab_size)));

    // ===== 读取 bitstream =====
    tensor.data.resize(T);
    uint32_t buf = 0;
    int nbits = 0;
    size_t i = 0;
    uint8_t byte;

    while (ifs.read(reinterpret_cast<char*>(&byte), 1) && i < T) {
        for (int b = 7; b >= 0; --b) {  // MSB first
            uint8_t bit = (byte >> b) & 1;
            buf = (buf << 1) | bit;
            nbits++;
            if (nbits == bits) {
                tensor.data[i++] = static_cast<int64_t>(buf);
                buf = 0;
                nbits = 0;
            }
        }
    }

    ifs.close();
    if (i != T) throw std::runtime_error("Bitstream ended prematurely");

    return tensor;
}