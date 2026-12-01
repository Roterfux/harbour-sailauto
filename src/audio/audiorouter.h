// Sends the phone's own sound (music apps, navigation voice, ...) to the car.
//
// While running:
//  - a PulseAudio pipe sink "sailauto_car" exists and is the default sink,
//  - every playing stream (sink input) is moved onto it, new ones too,
//  - PulseAudio writes its mix into a FIFO which we read (48 kHz, s16le,
//    stereo, 20 ms chunks) and hand out through chunk(). No recording stream:
//    on Sailfish the policy rerouted a monitor recording to the microphone,
//    which howled in the car.
// stop() moves the streams back and restores the old default sink.
// Everything that happens is reported through log(), including streams the
// Sailfish audio policy moves back to the phone.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <QString>
#include <atomic>

struct pa_threaded_mainloop;
struct pa_context;

class AudioRouter : public QObject
{
    Q_OBJECT
public:
    explicit AudioRouter(QObject *parent = nullptr);
    ~AudioRouter() override;

    bool start(QString *error);
    void stop();
    bool running() const { return m_running; }
    // Look at all streams again and bring the ones elsewhere into the car
    // (after a call the phone's policy may keep music on its speaker a while)
    void sweep();
    // Logs all sinks, playing streams and recorders (diagnosis).
    void dumpNow(const QString &when);
    // Streams stuck on Sailfish's placeholder "sink.null" (silent) go back to
    // the real output. Works without start(); returns how many were moved.
    int repairSilentStreams();

    static constexpr int Rate = 48000;
    static constexpr int Channels = 2;

    // --- called from the PulseAudio thread (public for the C callbacks)
    void paLog(const QString &line);
    void onSinkInput(uint32_t index, uint32_t sink, const QString &name, const QString &app, const QString &role, bool isNew);
    void onSubscription(int facility, int type, uint32_t index);


    uint32_t carSink() const { return m_carSink; }
    int lastVolume() const { return m_lastVolume; }
    void setLastVolume(int v) { m_lastVolume = v; }

signals:
    void log(const QString &line);
    // Volume (percent) of the stream playing in the car changed
    void volumeChanged(int percent);
    void chunk(const QByteArray &pcm); // delivered in the main thread

private:
    bool waitOperation(struct pa_operation *op);
    void moveToCar(uint32_t index);
    void restoreAll();
    // Mainloop locked: sinks by index -> name; the real output to fall back to.
    QHash<uint32_t, QString> listSinks();
    uint32_t realSink(const QHash<uint32_t, QString> &sinks) const;
    int moveStuckStreams(const QHash<uint32_t, QString> &sinks, uint32_t target);
    void dumpState(const QString &when);

    pa_threaded_mainloop *m_loop = nullptr;
    pa_context *m_ctx = nullptr;
    bool m_running = false;
    QString m_oldDefault;
    uint32_t m_module = 0xffffffffu;
    uint32_t m_carSink = 0xffffffffu;
    QHash<uint32_t, uint32_t> m_origSink;  // sink input -> sink before we moved it
    QHash<uint32_t, int> m_moveCount;      // to stop fighting the policy
    QHash<uint32_t, qint64> m_gaveUpAt;    // ... but only for a while (ms since epoch)
    QTimer m_sweepTimer;
    QSet<uint32_t> m_seen;                 // streams already reported
    bool startCapture(QString *error);
    void readPipe();
    uint32_t m_carMonitor = 0xffffffffu;
    QString m_fifoPath;
    int m_fd = -1;
    bool m_selfPaced = false;   // PulseAudio paces the pipe (use_system_clock_for_timing)
    QTimer m_readTimer;
    QElapsedTimer m_readClock;
    qint64 m_bytesOut = 0;      // read + silence filled in
    bool m_filling = false;
    bool m_fillLogged = false;
    int m_lastVolume = -1;
    QSet<QString> m_loggedApps;
    QByteArray m_pending;
};
