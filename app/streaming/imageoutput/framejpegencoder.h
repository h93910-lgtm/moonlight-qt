#pragma once

#include <cstdint>
#include <vector>

extern "C" {
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;
}

#include <libavutil/avutil.h>

/*
 * Encodes decoded video frames (NV12/P010/etc.) to JPEG using FFmpeg's
 * swscale and mjpeg encoder. No new dependencies are introduced; both
 * libraries are already linked by the app.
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

    // Releases all FFmpeg resources.
    void reset();

private:
    AVCodecContext* m_CodecCtx;
    SwsContext* m_SwsCtx;
    AVFrame* m_YuvFrame;
    AVPacket* m_Packet;
    AVFrame* m_HwSwFrame; // system-memory copy of hardware-decoded frames
    enum AVPixelFormat m_HwSwFormat;
    int m_Quality; // mjpeg quantizer, 2 (best) .. 31 (worst)
};