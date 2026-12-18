# Moonlight Qt 6.1 + Image Output

> 🌐 中文介绍请移步：[README_zh-CN.md](README_zh-CN.md)

This repository is a fork of [Moonlight Qt 6.1](https://github.com/moonlight-stream/moonlight-qt) whose **main addition is an "Image Output" feature**: while streaming, every decoded video frame is also published as a JPEG image over TCP, so external programs (Python, OpenCV, AI vision pipelines, recorders, ...) can receive the game screen in real time — with zero impact on streaming performance.

## ✨ Main Feature: Image Output (TCP Image Stream)

### What it does
- Captures decoded video frames directly from the rendering pipeline (`Pacer::renderFrame`), supporting hardware decoding (D3D11VA / DXVA2 / Vulkan) with automatic GPU readback.
- Publishes frames to TCP clients at a fixed **10 FPS** on a **dedicated worker thread** using a *latest-frame-overwrite* policy — encoding never blocks or slows down the streaming pipeline.
- Sends each frame as JPEG over a plain TCP socket. No authentication required.

### Settings (in the Moonlight UI)
Open **Settings → Streaming → Image Output Settings**:
- **Enable image output while streaming** — turns the TCP server on/off (takes effect on the next stream session).
- **Allow access from local network (0.0.0.0)** — when off, only this computer (127.0.0.1) can connect.
- **Listen port** — default **11111**.

The settings UI is available in English and Chinese (select 简体中文 in UI Settings).

### Quality follows the bitrate — prioritized
JPEG quality is derived from **twice** the configured video bitrate. Because the image stream usually travels over a fast local link, the design prioritizes image clarity: even modest video bitrates map to near-maximum JPEG quality (70–97), and only very low bitrates scale quality down to save TCP bandwidth.

### MLIF wire protocol (v1)
Every frame is sent as an **18-byte little-endian header** followed by JPEG bytes:

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | Magic: `MLIF` |
| 4 | 1 | Version (currently `1`) |
| 5 | 1 | Format (`1` = JPEG) |
| 6 | 4 | Width (u32 LE) |
| 10 | 4 | Height (u32 LE) |
| 14 | 4 | JPEG data length (u32 LE) |
| 18 | N | JPEG data |

### Example client
A ready-to-use Python/OpenCV client is included:

```bash
python tools/image_output_client.py            # connects to 127.0.0.1:11111
python tools/image_output_client.py 192.168.1.50 11111
```

Press `q` in the image window to quit. Any language can implement the same protocol — read 18 bytes, check the magic, read `dataLen` bytes, decode the JPEG.

### Implementation notes
- `app/streaming/imageoutput/imageoutputmanager.cpp` — singleton managing the TCP server, client handling, and the 10 FPS capture timer on a dedicated `QThread`.
- `app/streaming/imageoutput/framejpegencoder.cpp` — swscale converts any decoded format (including D3D11 hardware frames via GPU readback) to RGB24, then Qt's built-in JPEG codec compresses it. This deliberately avoids FFmpeg encoders, which the prebuilt FFmpeg libraries do not include.
- Capture point: `app/streaming/video/ffmpeg-renderers/pacer/pacer.cpp` (`Pacer::renderFrame`).

## About Moonlight

[Moonlight PC](https://moonlight-stream.org) is an open source PC client for NVIDIA GameStream and [Sunshine](https://github.com/LizardByte/Sunshine), with hardware-accelerated H.264/HEVC/AV1 decoding, HDR streaming, 7.1 surround sound, gamepad support, and more. See the [upstream repository](https://github.com/moonlight-stream/moonlight-qt) for the full feature list.

## Building

This fork is built for Windows x64 via GitHub Actions:

1. Push to the `6.1.0` branch — the workflow **Build Windows x64 (6.1.0)** (`.github/workflows/build-win64.yml`) builds automatically (Qt 6.7.3, MSVC, ~6–8 minutes).
2. Download the `MoonlightPortable-x64-6.1.0` artifact from the workflow run — the ZIP extracts directly to the program folder (`Moonlight.exe` + DLLs), no nested archive.