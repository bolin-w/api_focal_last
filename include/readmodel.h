#ifndef READMODEL_H
#define READMODEL_H

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

/* 解密整个部署包，返回“包内文件名 -> 文件内容”的映射。
 * 该接口更适合调试或离线检查，不建议在正式推理路径里解整个大包。
 */
std::unordered_map<std::string, std::vector<char>> decrypt_package(
    const std::string& enc_file,
    const std::string& password,
    const char* log_tag = "[model-load]");

/* 只解出部署包里的目标文件。
 * 当前运行时只用它来提取小体积的 graph.onnx，
 * 从而避免把大权重整体读入用户态内存。
 */
std::vector<char> decrypt_package_file(
    const std::string& enc_file,
    const std::string& password,
    const std::string& preferred_file,
    std::string* resolved_name = nullptr,
    const char* log_tag = "[model-load]");

#endif
