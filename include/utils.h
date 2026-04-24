#ifndef UTILS_H
#define UTILS_H

#include <iostream>
#include <fstream>
#include <vector>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <arpa/inet.h>

struct RawBitsTensor {
    std::vector<int64_t> shape;  // tensor 形状
    std::vector<int64_t> data;   // token 数据
    uint32_t vocab_size;         // vocab_size
};

void write_raw_bits(const int64_t* toks_data, const std::vector<int64_t>& toks_shape, const std::string& path);
RawBitsTensor read_raw_bits(const std::string& path);

#endif