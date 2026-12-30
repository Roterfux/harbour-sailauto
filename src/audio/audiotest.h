// Sound test: plays generated tones on the car's audio channels.
//   media:    a looping arpeggio on the media channel (48 kHz stereo),
//             first note left only, second right only (stereo check)
//   guidance: three short beeps on the navigation-voice channel; the car
//             should lower ("duck") its radio meanwhile
// Follows the Android Auto order: audio focus -> START -> PCM (paced in real
// time, within the car's ack window) -> STOP -> release focus.
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVector>

#include <functional>

namespace aap { class Session; }

class AudioTest : public QObject
{
    Q_OBJECT
public:
    enum Kind { Media, Guidance, Beeps, Sound };
    explicit AudioTest(QObject *parent = nullptr);

    bool start(aap::Session *session, Kind kind, QString *error);
    // Warning beeps on the guidance channel (the car lowers the radio). After
    // them the focus goes back to restoreFocus (1 = media keeps playing), else
    // released.
    bool beep(aap::Session *session, int count, double hz, int restoreFocus, QString *error);
    // A ready sound the same way; make(rate) gives it in the rate of the channel
    bool play(aap::Session *session, const std::function<QVector<float>(int)> &make, int restoreFocus, QString *error);
    void stop();
    bool running() const { return m_channel >= 0; }
    bool warning() const { return running() && (m_kind == Beeps || m_soundWarns); }
    void onFocus(int state);

signals:
    void log(const QString &line);
    void finished();

private:
    void tick();
    QByteArray generate(qint64 firstFrame, int frames) const;

    QPointer<aap::Session> m_session;
    Kind m_kind = Media;
    int m_channel = -1;
    int m_rate = 48000, m_channels = 2;
    qint64 m_framesSent = 0;
    qint64 m_maxFrames = 0;
    int m_blocked = 0;
    int m_beeps = 3, m_restoreFocus = 0;
    double m_hz = 880;
    std::function<QVector<float>(int)> m_make;
    QVector<float> m_sound;
    qint64 m_soundAt = 0;      // frame at which m_sound begins
    bool m_soundWarns = false; // it is a warning that took over
    void takeOver(QVector<float> next, bool warns);
    QElapsedTimer m_clock;
    QTimer m_timer;
};
