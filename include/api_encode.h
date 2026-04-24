#ifndef API_ENCODE_H
#define API_ENCODE_H

#include <stdint.h>

/* 导出宏：
 * Windows 下区分 dllexport / dllimport，
 * 其它平台默认导出可见符号，方便 Android/Linux 动态库直接被调用。
 */
#if defined(_WIN32) || defined(_WIN64)
    #ifdef BUILDING_FH_DLL
        #define FH_API __declspec(dllexport)
    #else
        #define FH_API __declspec(dllimport)
    #endif
#else
    #define FH_API __attribute__((visibility("default")))
#endif

#ifndef FH_ERROR_CODES_DEFINED
#define FH_ERROR_CODES_DEFINED
/* 通用返回码约定：
 * 0 及以上表示成功，其中 encode/decode 的成功值是“输出长度”；
 * 小于 0 表示失败，失败时返回下面定义的 FH_ERR_* 错误码。
 */
#define FH_SUCCESS                  0   /* 成功 */
#define FH_ERR_INPUT_NULL          -1   /* 输入指针为空 */
#define FH_ERR_OUTPUT_NULL         -2   /* 输出指针为空 */
#define FH_ERR_MODEL_PATH          -3   /* 模型路径为空或无效 */
#define FH_ERR_MODEL_LOAD          -4   /* 模型加载失败 */
#define FH_ERR_MODEL_RUN           -5   /* 模型推理执行失败 */
#define FH_ERR_MEMORY              -6   /* 内存分配失败 */
#define FH_ERR_UNKNOWN             -7   /* 未知异常 */
#define FH_ERR_INVALID_MODEL_NAME  -8   /* 部署包命名不符合正式规范 */
#define FH_ERR_WEIGHTS_MISSING     -9   /* 同名 .weights 文件缺失 */
#define FH_ERR_DECRYPT            -10   /* graph 解密失败 */
#define FH_ERR_TEMP_GRAPH         -11   /* 临时 graph 文件写入/删除失败 */
#define FH_ERR_SESSION_CREATE     -12   /* ONNX Runtime session 创建失败 */
#define FH_ERR_MODEL_KIND         -13   /* 模型方向不匹配，例如把 dec 包传给 encode */
#define FH_ERR_INVALID_ARGUMENT   -14   /* 输入参数非法，例如负长度 */
#define FH_ERR_INVALID_SAMPLE_RATE -15  /* 采样率非法或越界 */
#define FH_ERR_INVALID_FORMAT     -16   /* 路径、扩展名或输入格式非法 */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 使用正式部署包执行编码。
 *
 *
 * @param model_path 编码器部署包路径，例如 speech_enc_bl_fmn_nrt_160.1.0.yxfh
 * @param sample_rate 输入 PCM 采样率；内部需要时会自动重采样到模型工作采样率
 * @param in_pcm 输入 PCM 样本，要求为 16bit 单声道数据
 * @param pcm_len 输入 PCM 的采样点数，不是字节数
 * @param out_bytes 输出比特流缓冲区，由调用方分配
 * @return 成功时返回编码后的字节数；失败时返回负的 FH_ERR_* 错误码
 */
FH_API int encode(const char* model_path, int sample_rate, const int16_t* in_pcm, int pcm_len, uint8_t* out_bytes);

/**
 * @brief 释放已缓存的编码器 session 和对应的临时 graph.onnx。
 *
 * 正常情况下，SDK 会在同一路径下长期复用 encoder session，
 * 只有当调用方明确想释放常驻资源时才需要调用本函数。
 */
FH_API void encode_destroy();

#ifdef __cplusplus
}
#endif

#endif
