#include "framejpegencoder.h"

#include <QBuffer>
#include <QByteArray>
#include <QDebug>
#include <QImage>
#include <cmath>
#include <map>

extern "C" {
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace {

// Rate-limited failure logging: report the first occurrence of each failure
// stage and then every 100th, so the log stays readable at 10 FPS.
void logFail(const char* stage, int err)
{
    static std::map<const char*, int> counts;
    int& count = counts[stage];
    if (count == 0 || count % 100 == 0) {
        char buf[AV_ERROR_MAX_STRING_SIZE] = { 0 };
        av_strerror(err, buf, sizeof(buf));
        qWarning() << "ImageOutput: encode failure at stage" << stage
                   << "(x" << count << "):" << buf;
    }
    count++;
}

const char* fmtName(int fmt)
{
    const char* name = av_get_pix_fmt_name((AVPixelFormat) fmt);
    return name ? name : "?";
}

} // namespace

FrameJpegEncoder::FrameJpegEncoder()
    : m_SwsCtx(nullptr)
    , m_RgbFrame(nullptr)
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
    // Map the streaming bitrate to a quality quantizer: high bitrates
    // (high quality sources) get low quantizers, and vice versa. 100 Mbps
    // or more maps to the best quality (4), very low bitrates map to 31.
    // The quantizer is translated to a Qt JPEG quality (0..100) at save
    // time in encode().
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
    if (m_SwsCtx) {
        sws_freeContext(m_SwsCtx);
        m_SwsCtx = nullptr;
    }
    if (m_RgbFrame) {
        av_frame_free(&m_RgbFrame);
    }
    if (m_HwSwFrame) {
        av_frame_free(&m_HwSwFrame);
        m_HwSwFrame = nullptr;
    }
    m_HwSwFormat = AV_PIX_FMT_NONE;
}

int FrameJpegEncoder::encode(const AVFrame* frame, std::vector<uint8_t>& outBuffer)
{
    static bool loggedFirstFrame = false;
    static bool loggedFirstSuccess = false;
    static bool loggedHwAnomaly = false;

    if (!frame || frame->width <= 0 || frame->height <= 0 || frame->format < 0) {
        logFail("validate", frame ? -1 : AVERROR(EINVAL));
        return -1;
    }

    if (!loggedFirstFrame) {
        loggedFirstFrame = true;
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get((AVPixelFormat) frame->format);
        bool hwFlag = desc && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL);
        qInfo() << "ImageOutput: first frame:" << frame->width << "x" << frame->height
                << "format" << (int) frame->format << fmtName(frame->format)
                << "hw_frames_ctx" << (frame->hw_frames_ctx ? "yes" : "no")
                << "hw-accel-flag" << (hwFlag ? "yes" : "no");
        if (hwFlag && !frame->hw_frames_ctx && !loggedHwAnomaly) {
            loggedHwAnomaly = true;
            qWarning() << "ImageOutput: frame has hardware pixel format but no "
                         "hw_frames_ctx; swscale may fail on it";
        }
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
            // YUV420P since they convert to RGB the cheapest.
            enum AVPixelFormat chosenFmt = AV_PIX_FMT_NONE;
            enum AVPixelFormat* formats = nullptr;
            int fmtRet = av_hwframe_transfer_get_formats(frame->hw_frames_ctx,
                                                         AV_HWFRAME_TRANSFER_DIRECTION_FROM,
                                                         &formats, 0);
            if (fmtRet >= 0) {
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
                logFail("hw-transfer-formats", fmtRet < 0 ? fmtRet : AVERROR(ENOSYS));
                return -1;
            }
            qInfo() << "ImageOutput: hw readback format:" << (int) chosenFmt
                    << fmtName(chosenFmt);

            m_HwSwFrame = av_frame_alloc();
            if (!m_HwSwFrame) {
                logFail("hw-frame-alloc", AVERROR(ENOMEM));
                return -1;
            }
            m_HwSwFrame->format = chosenFmt;
            m_HwSwFrame->width = frame->width;
            m_HwSwFrame->height = frame->height;
            int bufRet = av_frame_get_buffer(m_HwSwFrame, 32);
            if (bufRet < 0) {
                av_frame_free(&m_HwSwFrame);
                m_HwSwFrame = nullptr;
                logFail("hw-frame-get-buffer", bufRet);
                return -1;
            }
            m_HwSwFormat = chosenFmt;
        }

        int xferRet = av_hwframe_transfer_data(m_HwSwFrame, frame, 0);
        if (xferRet < 0) {
            logFail("hw-transfer-data", xferRet);
            return -1;
        }
        srcFrame = m_HwSwFrame;
    }

    // Convert the decoded frame (typically NV12 or P010) to RGB24, which
    // QImage can encode directly. sws_getCachedContext reuses the context
    // across frames and handles resolution/format changes. RGB24 also
    // avoids the deprecated YUV pixel format warnings from swscale.
    m_SwsCtx = sws_getCachedContext(m_SwsCtx,
                                    srcFrame->width, srcFrame->height,
                                    (AVPixelFormat) srcFrame->format,
                                    srcFrame->width, srcFrame->height, AV_PIX_FMT_RGB24,
                                    SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!m_SwsCtx) {
        logFail("sws-get-context", AVERROR(ENOSYS));
        return -1;
    }

    if (!m_RgbFrame) {
        m_RgbFrame = av_frame_alloc();
        if (!m_RgbFrame) {
            logFail("rgb-frame-alloc", AVERROR(ENOMEM));
            return -1;
        }
    }
    if (m_RgbFrame->width != srcFrame->width || m_RgbFrame->height != srcFrame->height ||
        m_RgbFrame->format != AV_PIX_FMT_RGB24 || !m_RgbFrame->data[0]) {
        av_frame_unref(m_RgbFrame);
        m_RgbFrame->format = AV_PIX_FMT_RGB24;
        m_RgbFrame->width = srcFrame->width;
        m_RgbFrame->height = srcFrame->height;
        int bufRet = av_frame_get_buffer(m_RgbFrame, 32);
        if (bufRet < 0) {
            logFail("rgb-frame-get-buffer", bufRet);
            return -1;
        }
    }

    sws_scale(m_SwsCtx, srcFrame->data, srcFrame->linesize, 0, srcFrame->height,
              m_RgbFrame->data, m_RgbFrame->linesize);

    // Compress with Qt's built-in JPEG codec (libjpeg bundled with QtGui),
    // which is always available regardless of how FFmpeg was built.
    int jpegQuality = 100 - (int) std::lround((m_Quality - 4) * 95.0 / 27.0);
    if (jpegQuality < 5) {
        jpegQuality = 5;
    }
    if (jpegQuality > 100) {
        jpegQuality = 100;
    }

    QImage rgbImage(m_RgbFrame->data[0], m_RgbFrame->width, m_RgbFrame->height,
                    m_RgbFrame->linesize[0], QImage::Format_RGB888);
    QByteArray jpegData;
    QBuffer buffer(&jpegData);
    buffer.open(QIODevice::WriteOnly);
    if (!rgbImage.save(&buffer, "JPEG", jpegQuality)) {
        logFail("jpeg-save", AVERROR(EIO));
        return -1;
    }
    if (jpegData.isEmpty()) {
        logFail("empty-jpeg", AVERROR(EIO));
        return -1;
    }

    if (!loggedFirstSuccess) {
        loggedFirstSuccess = true;
        qInfo() << "ImageOutput: first JPEG encoded successfully:" << jpegData.size()
                << "bytes, quality" << jpegQuality;
    }

    outBuffer.assign(jpegData.begin(), jpegData.end());
    return (int) outBuffer.size();
}