// Video for the car screen (test): GStreamer playbin decodes (on the phone
// with the hardware decoder when it is there); the picture goes to an appsink
// in 640x360 (borders keep the shape) and is drawn into the car screen like
// everything else; the sound goes the normal way (PulseAudio -> car).
// The car plays sound a little late (Bluetooth / USB audio buffers), so the
// picture is held back by "delay" (appsink ts-offset) to stay in sync.
#pragma once

#include <QImage>
#include <QMutex>
#include <QObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QTimer>
#include <atomic>

typedef struct _GstElement GstElement;
typedef struct _GstAppSink GstAppSink;
typedef struct _GstPad GstPad;

class VideoPlayer : public QObject
{
    Q_OBJECT
public:
    explicit VideoPlayer(QObject *parent = nullptr);
    ~VideoPlayer() override;

    // audioUrl: separate sound track (then two sources, as FinTube); headers: for both requests
    void play(const QString &url, const QString &title, const QString &audioUrl = QString(),
              const QList<QPair<QByteArray, QByteArray>> &headers = {});
    // Called on the GStreamer thread
    void onSourceSetup(GstElement *source);
    void onPadAdded(GstElement *decoder, GstPad *pad);
    void pause();
    void resume();
    void toggle() { if (m_playing) pause(); else resume(); }
    void seekBy(int seconds);
    void seekTo(qint64 ms);
    void stop();
    void setDelayMs(int ms);
    int delayMs() const { return m_delayMs; }

    bool active() const { return m_pipe != nullptr; }
    bool playing() const { return m_playing; }
    bool buffering() const { return m_buffering; }
    qint64 positionMs() const;
    qint64 durationMs() const { return m_durationMs; }
    QString title() const { return m_title; }
    // Newest picture (and a counter that changes with each new one)
    QImage frame() const;
    quint64 frameSerial() const { return m_serial.load(); }

    // Called on the GStreamer thread
    void onSample(GstAppSink *sink);

signals:
    void stateChanged();
    void finished();
    void error(const QString &text);
    void log(const QString &line);

private:
    void pollBus();
    GstElement *m_pipe = nullptr;
    GstElement *m_sink = nullptr;
    GstElement *m_vbin = nullptr, *m_abin = nullptr, *m_vdec = nullptr; // two-source pipeline
    QList<QPair<QByteArray, QByteArray>> m_headers;
    QTimer m_busTimer;
    bool m_playing = false, m_buffering = false, m_decoderLogged = false;
    qint64 m_durationMs = 0;
    int m_delayMs = 250;
    QString m_title;
    mutable QMutex m_lock;
    QImage m_frame;
    std::atomic<quint64> m_serial{0};
};
