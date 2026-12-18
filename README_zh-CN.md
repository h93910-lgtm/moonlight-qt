# Moonlight Qt 6.1 + 图像输出（Image Output）

> 🌐 English version: [README.md](README.md)

本仓库是 [Moonlight Qt 6.1](https://github.com/moonlight-stream/moonlight-qt) 的 Fork，**核心新增功能为"图像输出"（Image Output）**：串流进行时，每一个解码后的视频帧还会以 JPEG 图片形式通过 TCP 实时推送，方便外部程序（Python、OpenCV、AI 视觉处理、录屏分析等）直接获取游戏画面，且**完全不影响串流性能**。

## ✨ 核心功能：图像输出（TCP 图像流）

### 功能说明
- 直接从渲染管线（`Pacer::renderFrame`）截取解码后的视频帧，支持硬件解码（D3D11VA / DXVA2 / Vulkan），自动完成显存回读。
- 以固定 **10 FPS** 通过 TCP 推送给客户端，运行在**独立工作线程**上，采用"最新帧覆盖"策略——编码过程绝不阻塞、不拖慢串流管线。
- 每帧以 JPEG 格式通过普通 TCP socket 发送，无需认证。

### 设置项（Moonlight 界面内）
打开 **设置 → 串流 → 图像输出设置**（界面支持英文和中文）：
- **串流时启用图像输出** —— 开启/关闭 TCP 服务（下次串流会话生效）。
- **允许局域网访问 (0.0.0.0)** —— 关闭后仅本机 (127.0.0.1) 可连接。
- **监听端口** —— 默认 **11111**。

### 画质优先：质量按码率的两倍计算
JPEG 质量按**视频码率设置的两倍**计算。由于图像流通常走更快的本地链路，该设计优先保证画面清晰度：即使是较低的码率也会映射到接近最高的 JPEG 质量（70–97），只有极低的码率才会降低质量以节省 TCP 带宽。

### MLIF 通信协议（v1）
每帧由 **18 字节小端序文件头** + JPEG 数据组成：

| 偏移 | 大小 | 字段 |
|------|------|------|
| 0 | 4 | 魔数：`MLIF` |
| 4 | 1 | 版本（当前为 `1`） |
| 5 | 1 | 格式（`1` = JPEG） |
| 6 | 4 | 宽度（u32 小端） |
| 10 | 4 | 高度（u32 小端） |
| 14 | 4 | JPEG 数据长度（u32 小端） |
| 18 | N | JPEG 数据 |

### 示例客户端
仓库内置 Python/OpenCV 客户端：

```bash
python tools/image_output_client.py            # 连接 127.0.0.1:11111
python tools/image_output_client.py 192.168.1.50 11111
```

在图片窗口按 `q` 退出。任何语言都可以实现同一协议：读取 18 字节头、校验魔数、按长度读取 JPEG 数据、解码即可。

### 实现要点
- `app/streaming/imageoutput/imageoutputmanager.cpp` —— 单例，管理 TCP 服务器、客户端连接与 10 FPS 采集定时器，运行于独立 `QThread`。
- `app/streaming/imageoutput/framejpegencoder.cpp` —— 用 swscale 将任意解码格式（含 D3D11 硬件帧，经显存回读）转为 RGB24，再用 Qt 内置 JPEG 编码器压缩。刻意不依赖 FFmpeg 编码器（预编译的 FFmpeg 库不含任何编码器）。
- 采集点：`app/streaming/video/ffmpeg-renderers/pacer/pacer.cpp`（`Pacer::renderFrame`）。

## 关于 Moonlight

[Moonlight PC](https://moonlight-stream.org) 是 NVIDIA GameStream 与 [Sunshine](https://github.com/LizardByte/Sunshine) 的开源 PC 客户端，支持硬件加速的 H.264/HEVC/AV1 解码、HDR 串流、7.1 环绕声、手柄支持等。完整特性列表见[上游仓库](https://github.com/moonlight-stream/moonlight-qt)。

## 编译构建

本 Fork 通过 GitHub Actions 构建 Windows x64 版本：

1. 推送到 `6.1.0` 分支 —— 工作流 **Build Windows x64 (6.1.0)**（`.github/workflows/build-win64.yml`）自动构建（Qt 6.7.3 + MSVC，约 6–8 分钟）。
2. 从工作流运行页面下载 `MoonlightPortable-x64-6.1.0` artifact —— ZIP 解压后直接就是程序目录（`Moonlight.exe` + 全部 DLL），无需二次解压。