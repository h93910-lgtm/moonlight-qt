#include "imageoutputmanager.h"

#include "framejpegencoder.h"
#include "streaming/imageoutput/imageoutputmanager.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
}

#include <QDebug>
#include <QHostAddress>
#include <QTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>

/*
 * Runs on the image output thread. Owns the TCP server, the connected
 * client socket and the capture timer. All JPEG encoding happens
 * here so the render thread is never blocked.
 */
class ImageOutputWorker : public QObject
{
    Q_OBJECT

public:
    ImageOutputWorker(ImageOutputManager* manager, int port, bool allowLan, int bitrateKbps,
                      int fps);
    ~ImageOutputWorker();

public slots:
    void run();
    void stop();

private slots:
    void onAccept();
    void onCaptureTick();

private:
    void closeClient();

    ImageOutputManager* m_Manager;
    int m_Port;
    int m_Fps;
    bool m_AllowLan;
    QTcpServer* m_Server;
    QTcpSocket* m_Client;
    QTimer* m_Timer;
    FrameJpegEncoder m_Encoder;
    AVFrame* m_GrabFrame;
    std::vector<uint8_t> m_JpegBuffer;
    int m_EncodeFailures;
};

ImageOutputWorker::ImageOutputWorker(ImageOutputManager* manager, int port, bool allowLan,
                                     int bitrateKbps, int fps)
    : m_Manager(manager)
    , m_Port(port)
    , m_Fps(fps)
    , m_AllowLan(allowLan)
    , m_Server(nullptr)
    , m_Client(nullptr)
    , m_Timer(nullptr)
    , m_GrabFrame(nullptr)
    , m_EncodeFailures(0)
{
    m_Encoder.setBitrate(bitrateKbps);
    m_GrabFrame = av_frame_alloc();
}

ImageOutputWorker::~ImageOutputWorker()
{
    av_frame_free(&m_GrabFrame);
}

void ImageOutputWorker::run()
{
    m_Server = new QTcpServer(this);
    QHostAddress address = m_AllowLan ? QHostAddress::Any : QHostAddress::LocalHost;
    if (!m_Server->listen(address, quint16(m_Port))) {
        qWarning() << "ImageOutput: failed to listen on port" << m_Port << "-"
                   << m_Server->errorString();
        m_Server->deleteLater();
        m_Server = nullptr;
        return;
    }

    connect(m_Server, &QTcpServer::newConnection, this, &ImageOutputWorker::onAccept);

    m_Timer = new QTimer(this);
    m_Timer->setInterval(1000 / m_Fps);
    connect(m_Timer, &QTimer::timeout, this, &ImageOutputWorker::onCaptureTick);
    m_Timer->start();

    qDebug() << "ImageOutput: listening on" << (m_AllowLan ? "0.0.0.0" : "127.0.0.1") << ":"
             << m_Port;
}

void ImageOutputWorker::stop()
{
    if (m_Timer) {
        m_Timer->stop();
    }
    if (m_Server) {
        m_Server->close();
    }
    closeClient();
    m_Encoder.reset();
    qDebug() << "ImageOutput: stopped";
}

void ImageOutputWorker::onAccept()
{
    QTcpSocket* socket = m_Server->nextPendingConnection();
    if (!socket) {
        return;
    }

    // Only serve the most recent client; drop any previous one.
    if (m_Client) {
        m_Client->disconnect(this);
        m_Client->abort();
        m_Client->deleteLater();
    }

    m_Client = socket;
    m_Manager->noteClientConnected(true);
    connect(socket, &QTcpSocket::disconnected, this, [this]() {
        qDebug() << "ImageOutput: client disconnected";
        closeClient();
    });
    qDebug() << "ImageOutput: client connected from"
             << m_Client->peerAddress().toString() << ":" << m_Client->peerPort();
}

void ImageOutputWorker::closeClient()
{
    if (m_Client) {
        m_Client->disconnect(this);
        m_Client->close();
        m_Client->deleteLater();
        m_Client = nullptr;
        m_Manager->noteClientConnected(false);
    }
}

void ImageOutputWorker::onCaptureTick()
{
    if (!m_Client) {
        return;
    }
    if (m_Client->state() != QAbstractSocket::ConnectedState) {
        if (m_Client->state() == QAbstractSocket::UnconnectedState) {
            closeClient();
        }
        return;
    }

    // Grab the newest pending frame (if any) so encoding can proceed without
    // holding the mutex. The frame is simply overwritten by newer frames, so
    // no backlog can build up.
    {
        QMutexLocker locker(&m_Manager->m_FrameMutex);
        if (!m_Manager->m_PendingFrame || !m_GrabFrame) {
            return;
        }
        av_frame_unref(m_GrabFrame);
        if (av_frame_ref(m_GrabFrame, m_Manager->m_PendingFrame) < 0) {
            return;
        }
    }

    int size = m_Encoder.encode(m_GrabFrame, m_JpegBuffer);
    if (size < 0) {
        // Log the first failure (and then every 100th) so encoding problems
        // are visible without flooding the log.
        if (m_EncodeFailures == 0 || m_EncodeFailures % 100 == 0) {
            const char* fmtName = av_get_pix_fmt_name((AVPixelFormat) m_GrabFrame->format);
            qWarning() << "ImageOutput: JPEG encoding failed for frame" << m_EncodeFailures
                       << "(format" << m_GrabFrame->format
                       << (fmtName ? fmtName : "?") << m_GrabFrame->width << "x"
                       << m_GrabFrame->height
                       << "hw_frames_ctx" << (m_GrabFrame->hw_frames_ctx ? "yes" : "no")
                       << ")";
        }
        m_EncodeFailures++;
        return;
    }
    m_EncodeFailures = 0;

    // Frame header: magic + version + format + width + height + data length.
    char header[IMAGE_OUTPUT_HEADER_SIZE];
    header[0] = IMAGE_OUTPUT_MAGIC_0;
    header[1] = IMAGE_OUTPUT_MAGIC_1;
    header[2] = IMAGE_OUTPUT_MAGIC_2;
    header[3] = IMAGE_OUTPUT_MAGIC_3;
    header[4] = IMAGE_OUTPUT_VERSION;
    header[5] = IMAGE_OUTPUT_FORMAT_JPEG;
    quint32 width = (quint32) m_GrabFrame->width;
    quint32 height = (quint32) m_GrabFrame->height;
    quint32 dataLen = (quint32) size;
    header[6] = (char) (width & 0xFF);
    header[7] = (char) ((width >> 8) & 0xFF);
    header[8] = (char) ((width >> 16) & 0xFF);
    header[9] = (char) ((width >> 24) & 0xFF);
    header[10] = (char) (height & 0xFF);
    header[11] = (char) ((height >> 8) & 0xFF);
    header[12] = (char) ((height >> 16) & 0xFF);
    header[13] = (char) ((height >> 24) & 0xFF);
    header[14] = (char) (dataLen & 0xFF);
    header[15] = (char) ((dataLen >> 8) & 0xFF);
    header[16] = (char) ((dataLen >> 16) & 0xFF);
    header[17] = (char) ((dataLen >> 24) & 0xFF);

    qint64 written = m_Client->write(header, IMAGE_OUTPUT_HEADER_SIZE);
    if (written >= 0) {
        written += m_Client->write((const char*) m_JpegBuffer.data(), m_JpegBuffer.size());
    }
    if (written < 0) {
        qWarning() << "ImageOutput: failed to send frame:" << m_Client->errorString();
        closeClient();
        return;
    }
    m_Client->flush();
    m_Manager->noteFrameSent();

    if (m_Manager->m_FramesSent == 1) {
        qDebug() << "ImageOutput: first frame sent to client" << m_JpegBuffer.size() << "bytes";
    }
}

ImageOutputManager& ImageOutputManager::get()
{
    static ImageOutputManager instance;
    return instance;
}

ImageOutputManager::ImageOutputManager()
    : m_PendingFrame(nullptr)
    , m_Running(false)
    , m_HideVideo(false)
    , m_Fps(IMAGE_OUTPUT_DEFAULT_FPS)
    , m_ClientConnected(false)
    , m_FramesSent(0)
    , m_FirstFrameLogged(false)
    , m_Thread(nullptr)
    , m_Worker(nullptr)
{
}

ImageOutputManager::~ImageOutputManager()
{
    stop();
}

bool ImageOutputManager::isRunning() const
{
    return m_Running;
}

void ImageOutputManager::start(int port, bool allowLan, int bitrateKbps, int fps,
    bool hideVideo)
{
    stop();

    if (fps < IMAGE_OUTPUT_MIN_FPS) {
        fps = IMAGE_OUTPUT_MIN_FPS;
    }
    if (fps > IMAGE_OUTPUT_MAX_FPS) {
        fps = IMAGE_OUTPUT_MAX_FPS;
    }
    m_Fps = fps;
    m_HideVideo = hideVideo;
    m_ClientConnected = false;
    m_FramesSent = 0;
    m_FirstFrameLogged = false;

    m_Running = true;
    m_PendingFrame = av_frame_alloc();

    m_Worker = new ImageOutputWorker(this, port, allowLan, bitrateKbps, m_Fps);
    m_Thread = new QThread();
    m_Thread->setObjectName("ImageOutputThread");
    m_Worker->moveToThread(m_Thread);
    m_Thread->start();
    QMetaObject::invokeMethod(m_Worker, "run", Qt::QueuedConnection);

    emit runningChanged();
    emit hideVideoChanged();
    emit clientConnectedChanged();
    emit fpsChanged();
    emit framesSentChanged();
}

void ImageOutputManager::stop()
{
    bool wasRunning = m_Running.exchange(false);
    if (!wasRunning) {
        return;
    }

    if (m_Worker && m_Thread) {
        // Clean up server/sockets on the worker thread itself.
        QMetaObject::invokeMethod(m_Worker, "stop", Qt::BlockingQueuedConnection);
        m_Thread->quit();
        if (!m_Thread->wait(5000)) {
            qWarning() << "ImageOutput: thread did not stop in time, terminating";
            m_Thread->terminate();
            m_Thread->wait();
        }
        delete m_Worker;
        m_Worker = nullptr;
        delete m_Thread;
        m_Thread = nullptr;
    }

    // Free the pending frame last; submitFrame() null-checks under the lock,
    // so a late submitter racing with stop() is harmless.
    m_FrameMutex.lock();
    av_frame_free(&m_PendingFrame);
    m_FrameMutex.unlock();

    m_ClientConnected = false;
    m_FramesSent = 0;
    m_FirstFrameLogged = false;

    emit runningChanged();
    emit hideVideoChanged();
    emit clientConnectedChanged();
    emit framesSentChanged();
}

void ImageOutputManager::submitFrame(AVFrame* frame)
{
    if (!m_Running || !frame) {
        return;
    }

    m_FrameMutex.lock();
    if (m_PendingFrame) {
        av_frame_unref(m_PendingFrame);
        av_frame_ref(m_PendingFrame, frame);
    }
    m_FrameMutex.unlock();

    if (!m_FirstFrameLogged.exchange(true)) {
        qDebug() << "ImageOutput: first decoded frame received by manager";
    }
}

bool ImageOutputManager::isHideVideoEnabled() const
{
    return m_Running && m_HideVideo;
}

bool ImageOutputManager::isClientConnected() const
{
    return m_ClientConnected;
}

int ImageOutputManager::fps() const
{
    return m_Fps;
}

qulonglong ImageOutputManager::framesSent() const
{
    return m_FramesSent;
}

void ImageOutputManager::noteClientConnected(bool connected)
{
    if (m_ClientConnected.exchange(connected) != connected) {
        emit clientConnectedChanged();
    }
}

void ImageOutputManager::noteFrameSent()
{
    qulonglong count = ++m_FramesSent;
    // Throttle notifications so QML is not flooded at high FPS.
    if (count % 10 == 1) {
        emit framesSentChanged();
    }
}

#include "imageoutputmanager.moc"