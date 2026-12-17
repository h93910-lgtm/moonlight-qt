#pragma once

#include <atomic>

#include <QMutex>
#include <QObject>

struct AVFrame;
class QThread;
class ImageOutputWorker;

/*
 * Image output protocol (v1)
 *
 * Clients connect to the configured TCP port and receive a continuous stream
 * of frames, 10 frames per second (at most; frames are dropped if the client
 * is slow). Each frame is framed as:
 *
 *   Offset  Size  Description
 *   0       4     Magic: "MLIF" (0x4D 0x4C 0x49 0x46)
 *   4       1     Version: 1
 *   5       1     Format: 1 = JPEG
 *   6       4     Width in pixels (uint32, little endian)
 *   10      4     Height in pixels (uint32, little endian)
 *   14      4     Data length in bytes (uint32, little endian)
 *   18      N     JPEG image data
 *
 * See tools/image_output_client.py for a Python/OpenCV example client.
 */
#define IMAGE_OUTPUT_MAGIC_0 'M'
#define IMAGE_OUTPUT_MAGIC_1 'L'
#define IMAGE_OUTPUT_MAGIC_2 'I'
#define IMAGE_OUTPUT_MAGIC_3 'F'
#define IMAGE_OUTPUT_VERSION 1
#define IMAGE_OUTPUT_FORMAT_JPEG 1
#define IMAGE_OUTPUT_HEADER_SIZE 18
#define IMAGE_OUTPUT_INTERVAL_MS 100 // 10 FPS

/*
 * Singleton that owns an output thread running a TCP server. Decoded video
 * frames are submitted from the render path (Pacer::renderFrame), the newest
 * frame replaces any pending frame, and the output thread encodes and sends
 * it to connected clients at 10 FPS. This never blocks the render thread and
 * never queues up a backlog of frames.
 */
class ImageOutputWorker;

class ImageOutputManager : public QObject
{
    friend class ImageOutputWorker;
    Q_OBJECT

public:
    static ImageOutputManager& get();
    ~ImageOutputManager();

    // Starts the image output service. Safe to call repeatedly; calling it
    // while already running restarts the service with the new parameters.
    void start(int port, bool allowLan, int bitrateKbps);

    // Stops the service and releases all resources. Idempotent.
    void stop();

    // Submits the latest decoded frame for output. Very cheap (a single
    // av_frame_ref under a mutex) and a no-op when the service is not
    // running, so it is safe to call unconditionally from the render path.
    void submitFrame(AVFrame* frame);

    bool isRunning() const;

private:
    explicit ImageOutputManager();

    QMutex m_FrameMutex;
    AVFrame* m_PendingFrame;
    std::atomic<bool> m_Running;
    QThread* m_Thread;
    ImageOutputWorker* m_Worker;
};