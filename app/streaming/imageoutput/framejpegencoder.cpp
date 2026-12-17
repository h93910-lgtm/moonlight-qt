#include "framejpegencoder.h"

#include <cmath>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
}

FrameJpegEncoder::FrameJpegEncoder()
    : m_CodecCtx(nullptr)
    , m_SwsCtx(nullptr)
    , m_YuvFrame(nullptr)
    , m_Packet(nullptr)
    , m_HwSwFrame(nullptr)
    , m_HwSwFormat(AV_PIX_FMT_NONE)
    , m_Quality(5)
{
}

FrameJpegEncoder::~FrameJpegEncoder()
{
    reset();
}

void FrameJpegEncoder::setBitrate(int bitrateKbps)
{
    // Map the streaming bitrate to an mjpeg quantizer value:
    // high bitrates (high quality sources) get low quantizers, and vice
    // versa. 100 Mbps or more maps to the best quality (4), very low
    // bitrates map to 31.
    double mbps = bitrateKbps / 1000.0;
    int q = (int) std::lround(31.0 - mbps * 0.27);
    if (q < 4) {
        q = 4;
    }
    if (q > 31) {
        q = 31;
    }
    m_Quality = q;
}

void FrameJpegEncoder::reset()
{
    if (m_CodecCtx) {
        avcodec_free_context(&m_CodecCtx);
    }
    if (m_SwsCtx) {
        sws_freeContext(m_SwsCtx);
        m_SwsCtx = nullptr;
    }
    if (m_YuvFrame) {
        av_frame_free(&m_YuvFrame);
    }
    if (m_Packet) {
        av_packet_free(&m_Packet);
    }
    if (m_HwSwFrame) {
        av_frame_free(&m_HwSwFrame);
        m_HwSwFrame = nullptr;
    }
    m_HwSwFormat = AV_PIX_FMT_NONE;
}

int FrameJpegEncoder::encode(const AVFrame* frame, std::vector<uint8_t>& outBuffer)
{
    if (!frame || frame->width <= 0 || frame->height <= 0 || frame->format < 0) {
        return -1;
    }

    // Hardware-decoded frames (D3D11VA/DXVA2/CUDA/VAAPI/...) live in GPU
    // memory and cannot be scaled by swscale directly, so transfer them to
    // system memory first. This runs on the image output thread at 10 FPS,
    // so the extra copy does not affect the streaming pipeline.
    const AVFrame* srcFrame = frame;
    if (frame->hw_frames_ctx != nullptr) {
        if (!m_HwSwFrame || m_HwSwFrame->width != frame->width ||
            m_HwSwFrame->height != frame->height) {
            av_frame_free(&m_HwSwFrame);
            m_HwSwFrame = nullptr;
            m_HwSwFormat = AV_PIX_FMT_NONE;

            // Pick a system-memory format for the readback. Prefer NV12 or
            // YUV420P since they convert to JPEG the cheapest.
            enum AVPixelFormat chosenFmt = AV_PIX_FMT_NONE;
            enum AVPixelFormat* formats = nullptr;
            if (av_hwframe_transfer_get_formats(frame->hw_frames_ctx,
                                                AV_HWFRAME_TRANSFER_DIRECTION_FROM,
                                                &formats, 0) >= 0) {
                for (int i = 0; formats[i] != AV_PIX_FMT_NONE; ++i) {
                    if (formats[i] == AV_PIX_FMT_NV12 || formats[i] == AV_PIX_FMT_YUV420P) {
                        chosenFmt = formats[i];
                        break;
                    }
                }
                if (chosenFmt == AV_PIX_FMT_NONE && formats[0] != AV_PIX_FMT_NONE) {
                    chosenFmt = formats[0];
                }
                av_freep(&formats);
            }
            if (chosenFmt == AV_PIX_FMT_NONE) {
                return -1;
            }

            m_HwSwFrame = av_frame_alloc();
            if (!m_HwSwFrame) {
                return -1;
            }
            m_HwSwFrame->format = chosenFmt;
            m_HwSwFrame->width = frame->width;
            m_HwSwFrame->height = frame->height;
            if (av_frame_get_buffer(m_HwSwFrame, 32) < 0) {
                av_frame_free(&m_HwSwFrame);
                m_HwSwFrame = nullptr;
                return -1;
            }
            m_HwSwFormat = chosenFmt;
        }

        if (av_hwframe_transfer_data(m_HwSwFrame, frame, 0) < 0) {
            return -1;
        }
        srcFrame = m_HwSwFrame;
    }

    // Convert the decoded frame (typically NV12 or P010) to YUVJ420P,
    // which the mjpeg encoder expects. sws_getCachedContext reuses the
    // context across frames and handles resolution/format changes.
    m_SwsCtx = sws_getCachedContext(m_SwsCtx,
                                    srcFrame->width, srcFrame->height,
                                    (AVPixelFormat) srcFrame->format,
                                    srcFrame->width, srcFrame->height, AV_PIX_FMT_YUVJ420P,
                                    SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!m_SwsCtx) {
        return -1;
    }

    if (!m_YuvFrame) {
        m_YuvFrame = av_frame_alloc();
        if (!m_YuvFrame) {
            return -1;
        }
    }
    if (m_YuvFrame->width != srcFrame->width || m_YuvFrame->height != srcFrame->height ||
        m_YuvFrame->format != AV_PIX_FMT_YUVJ420P || !m_YuvFrame->data[0]) {
        av_frame_unref(m_YuvFrame);
        m_YuvFrame->format = AV_PIX_FMT_YUVJ420P;
        m_YuvFrame->width = srcFrame->width;
        m_YuvFrame->height = srcFrame->height;
        if (av_frame_get_buffer(m_YuvFrame, 32) < 0) {
            return -1;
        }
    }

    sws_scale(m_SwsCtx, srcFrame->data, srcFrame->linesize, 0, srcFrame->height,
              m_YuvFrame->data, m_YuvFrame->linesize);

    // (Re)create the encoder if the resolution or quality changed.
    bool needsReinit = !m_CodecCtx ||
                       m_CodecCtx->width != srcFrame->width ||
                       m_CodecCtx->height != srcFrame->height ||
                       m_CodecCtx->qmin != m_Quality;
    if (needsReinit) {
        if (m_CodecCtx) {
            avcodec_free_context(&m_CodecCtx);
            m_CodecCtx = nullptr;
        }
        const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
        if (!codec) {
            return -1;
        }
        m_CodecCtx = avcodec_alloc_context3(codec);
        if (!m_CodecCtx) {
            return -1;
        }
        m_CodecCtx->width = srcFrame->width;
        m_CodecCtx->height = srcFrame->height;
        m_CodecCtx->pix_fmt = AV_PIX_FMT_YUVJ420P;
        m_CodecCtx->qmin = m_Quality;
        m_CodecCtx->qmax = m_Quality;
        m_CodecCtx->time_base = av_make_q(1, 1);
        if (avcodec_open2(m_CodecCtx, codec, nullptr) < 0) {
            avcodec_free_context(&m_CodecCtx);
            return -1;
        }
    }

    if (!m_Packet) {
        m_Packet = av_packet_alloc();
        if (!m_Packet) {
            return -1;
        }
    }
    av_packet_unref(m_Packet);

    if (avcodec_send_frame(m_CodecCtx, m_YuvFrame) < 0) {
        return -1;
    }
    int ret = avcodec_receive_packet(m_CodecCtx, m_Packet);
    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        // Flush the encoder in case it buffered the frame internally.
        avcodec_send_frame(m_CodecCtx, nullptr);
        ret = avcodec_receive_packet(m_CodecCtx, m_Packet);
    }
    if (ret < 0 || m_Packet->size <= 0) {
        return -1;
    }

    outBuffer.assign(m_Packet->data, m_Packet->data + m_Packet->size);
    av_packet_unref(m_Packet);
    return (int) outBuffer.size();
}