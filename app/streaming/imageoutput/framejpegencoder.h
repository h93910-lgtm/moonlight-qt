#pragma once

#include <cstdint>
#include <vector>

extern "C" {
struct AVFrame;
struct SwsContext;

#include <libavutil/avutil.h>
}

/*
 * Encodes decoded video frames (NV12/P010/D3D11/...) to JPEG. swscale
 * converts the frame to RGB24 (including hardware readback for GPU
 * frames), and Qt's built-in JPEG codec (QImage::save) performs the
 * actual compression. No FFmpeg encoder is required, which matters
 * because the prebuilt FFmpeg libraries ship without any encoders.
 */
class FrameJpegEncoder
{
public:
    FrameJpegEncoder();
    ~FrameJpegEncoder();

    // Sets the JPEG quality based on the configured streaming bitrate (kbps).
    // Higher bitrates produce higher quality JPEGs.
    void setBitrate(int bitrateKbps);

    // Encodes one frame into outBuffer. Returns the JPEG size in bytes,
    // or -1 if the frame could not be encoded (e.g. unsupported format).
    int encode(const AVFrame* frame, std::vector<uint8_t>& outBuffer);

    // Releases all resources.
    void reset();

private:
    SwsContext* m_SwsCtx;
    AVFrame* m_RgbFrame; // system-memory RGB24 conversion buffer
    AVFrame* m_HwSwFrame; // system-memory copy of hardware-decoded frames
    enum AVPixelFormat m_HwSwFormat;
    int m_Quality; // Qt JPEG quality, 70..97 (derived from 2x streaming bitrate)
};