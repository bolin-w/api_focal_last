# 版本记录

## 1.0.3

- 引入 `webrtc_postprocess` 动态库与头文件，将 APM 音频处理能力集成到当前工程。
- `CMakeLists.txt` 增加 `libwebrtc_postprocess.so` 链接配置，Linux 构建可直接加载 WebRTC 后处理库。
- 新增 `include/webrtc_audio_enhancer.h` 作为轻量封装层，统一 WebRTC 后处理调用、失败回退与日志行为。
- `encode` 前增加轻处理链路：重采样后先执行一轮轻量 WebRTC 处理，失败时自动回退到原始 PCM，不中断编码流程。
- `decode` 后增加增强链路：decoder 输出 PCM 后先执行 WebRTC 后处理，再进入可选重采样与最终输出。
- 完成一轮批量验证：`fh_codec_demo` 可正常编解码，随后已将 `batch_out` 下 `12` 个 `.decoded.pcm` 批量转换为 WAV。

## 1.0.2

- 增加 `encode` / `decode` 入口参数鲁棒性校验：空值、负长度、采样率范围、模型路径控制字符与 `.yxfh` 扩展名检查。
- 增加新的错误码：`FH_ERR_INVALID_ARGUMENT`、`FH_ERR_INVALID_SAMPLE_RATE`、`FH_ERR_INVALID_FORMAT`。
- `encode` 移除按 `stride` 对输入末尾补零对齐后再送 ONNX 的逻辑，改为直接按真实输入长度执行推理。
- `main` 的命令行参数解析补充默认值与回退逻辑：`in_sr` / `out_sr` 缺失时默认 `16000`，格式非法或越界时告警并回退。
- `main` 启动前补充模型文件存在性、模型扩展名和输出目录有效性检查，避免因非法输入直接崩溃。

## 1.0.1

- 修复模型名读取时的校验逻辑，使其能够适配 case 中不同码率的模型文件。
- 本版本是在现有 `encode` / `decode` 基础版本之上补的一个 debug 修复版本。

## 1.0.0

- 作为当前 `encode` / `decode` 代码的基础历史版本。
- 增加编码器与解码器的 `ModelSessionContext` 常驻复用，避免每次调用都重新创建 ORT session。
- 模型加载逻辑调整为：`.yxfh` 包内只解密 `graph.onnx`，权重从同目录明文 `.weights` 文件直接加载。
- 增加 `encode_destroy()` 与 `decode_destroy()`，供宿主主动释放缓存的 session。
- `encode` 流程补充了重采样、静音门限、按 `stride` 补齐、token 打包以及详细耗时日志。
- `decode` 流程补充了按码率画像拆 token、float 转 int16、按需重采样以及详细耗时日志。
