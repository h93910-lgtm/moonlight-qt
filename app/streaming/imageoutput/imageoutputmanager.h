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
 * of frames at the configured capture rate (1 to 9999 FPS; the newest frame is
 * always sent, older frames are dropped if the client is slow). Each frame is
 * framed as:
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
#define IMAGE_OUTPUT_MIN_FPS 1
#define IMAGE_OUTPUT_MAX_FPS 9999
#define IMAGE_OUTPUT_DEFAULT_FPS 10

/*
 * Singleton that owns an output thread running a TCP server. Decoded video
 * frames are submitted from the render path (Pacer::renderFrame), the newest
 * frame replaces any pending frame, and the output thread encodes and sends
 * it to connected clients at the configured FPS. This never blocks the render
 * thread and never queues up a backlog of frames.
 *
 * When "hide video" (headless) mode is enabled, the manager also tells the
 * Pacer to skip on-screen rendering, and exposes transfer statistics that the
 * QML status window displays.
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
    // fps is clamped to [IMAGE_OUTPUT_MIN_FPS, IMAGE_OUTPUT_MAX_FPS].
    void start(int port, bool allowLan, int bitrateKbps, int fps, bool hideVideo);

    // Stops the service and releases all resources. Idempotent.
    void stop();

    // Submits the latest decoded frame for output. Very cheap (a single
    // av_frame_ref under a mutex) and a no-op when the service is not
    // running, so it is safe to call unconditionally from the render path.
    void submitFrame(AVFrame* frame);

    bool isRunning() const;

    // True when the service is running in headless mode (on-screen video
    // rendering should be skipped by the Pacer to save overhead).
    bool isHideVideoEnabled() const;

    Q_PROPERTY(bool running READ isRunning NOTIFY runningChanged)
    Q_PROPERTY(bool hideVideo READ isHideVideoEnabled NOTIFY hideVideoChanged)
    Q_PROPERTY(bool clientConnected READ isClientConnected NOTIFY clientConnectedChanged)
    Q_PROPERTY(int fps READ fps NOTIFY fpsChanged)
    Q_PROPERTY(qulonglong framesSent READ framesSent NOTIFY framesSentChanged)

    bool isClientConnected() const;
    int fps() const;
    qulonglong framesSent() const;

signals:
    void runningChanged();
    void hideVideoChanged();
    void clientConnectedChanged();
    void fpsChanged();
    void framesSentChanged();

private:
    explicit ImageOutputManager();

    // Called by the worker thread.
    void noteClientConnected(bool connected);
    void noteFrameSent();

    QMutex m_FrameMutex;
    AVFrame* m_PendingFrame;
    std::atomic<bool> m_Running;
    bool m_HideVideo;
    int m_Fps;
    std::atomic<bool> m_ClientConnected;
    std::atomic<qulonglong> m_FramesSent;
    std::atomic<bool> m_FirstFrameLogged;
    QThread* m_Thread;
    ImageOutputWorker* m_Worker;
};