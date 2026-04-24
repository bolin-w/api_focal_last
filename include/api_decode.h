#ifndef API_DECODE_H
#define API_DECODE_H

#include <stdint.h>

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
/* 解码接口沿用与编码接口同一套错误码*/

 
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
#define FH_ERR_MODEL_KIND         -13   /* 模型方向不匹配，例如把 enc 包传给 decode */
#define FH_ERR_INVALID_ARGUMENT   -14   /* 输入参数非法，例如负长度 */
#define FH_ERR_INVALID_SAMPLE_RATE -15  /* 采样率非法或越界 */
#define FH_ERR_INVALID_FORMAT     -16   /* 路径、扩展名或输入格式非法 */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 使用正式部署包执行解码。
 *
 * 调用时传入编码字节流，函数会自动解析 token、运行 decoder session，
 * 最终输出 16bit PCM。若输出采样率与模型默认采样率不同，会自动重采样。
 *
 * @param model_path 解码器部署包路径，例如 speech_dec_bl_fmn_nrt_160.1.0.yxfh
 * @param sample_rate 输出 PCM 采样率
 * @param in_bytes 输入比特流字节
 * @param in_len 输入字节数
 * @param out_pcm 输出 PCM 缓冲区，由调用方分配
 * @return 成功时返回输出 PCM 采样点数；失败时返回负的 FH_ERR_* 错误码
 */
FH_API int decode(const char* model_path, int sample_rate, const uint8_t* in_bytes, int in_len, int16_t* out_pcm);

/**
 * @brief 释放已缓存的解码器 session 和对应的临时 graph.onnx。
 *
 * 当应用生命周期内需要长期复用 decoder 时不必频繁调用；
 * 只有在切模型或主动回收资源时才建议显式调用。
 */
FH_API void decode_destroy();

#ifdef __cplusplus
}
#endif

#endif
