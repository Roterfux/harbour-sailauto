#include "audiotest.h"
#include "../aap/session.h"

#include <QtEndian>
#include <QtMath>
#include <cmath>

namespace {
// C major arpeggio, a quarter second each (Hz).
const double kNotes[] = {523.25, 659.25, 783.99, 1046.50, 783.99, 659.25};
const int kNoteCount = 6;
const double kNoteLen = 0.25;

double beepAt(double t, double hz) // every 0.3 s one of 0.15 s
{
    const double in = std::fmod(t, 0.3);
    return in < 0.15 ? 0.3 * qMin(1.0, in / 0.005) * qMin(1.0, (0.15 - in) / 0.02) * qSin(2 * M_PI * hz * t) : 0;
}
}

AudioTest::AudioTest(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(10);
    connect(&m_timer, &QTimer::timeout, this, &AudioTest::tick);
}

bool AudioTest::beep(aap::Session *session, int count, double hz, int restoreFocus, QString *error)
{
    if (running() && m_kind == Sound && session == m_session) { // the warning goes before a vehicle's sound
        QVector<float> s(int(m_rate * 0.3 * qBound(1, count, 5)));
        for (int i = 0; i < s.size(); ++i) s[i] = float(beepAt(double(i) / m_rate, hz));
        takeOver(s, true);
        return true;
    }
    stop();
    m_beeps = qBound(1, count, 5);
    m_hz = hz;
    m_restoreFocus = restoreFocus;
    return start(session, Beeps, error);
}

bool AudioTest::play(aap::Session *session, const std::function<QVector<float>(int)> &make, int restoreFocus, QString *error)
{
    if (running() && m_kind == Sound && session == m_session) {
        takeOver(make(m_rate), false);
        return true;
    }
    stop();
    m_make = make;
    m_restoreFocus = restoreFocus;
    return start(session, Sound, error);
}

// Another sound on the open channel. Closing and opening it again does not work:
// the car's answer to the closing comes late and would end the new sound.
void AudioTest::takeOver(QVector<float> next, bool warns)
{
    const int pos = int(m_framesSent - m_soundAt), blend = qMin(m_rate / 50, next.size());
    for (int i = 0; i < blend; ++i) next[i] += m_sound.value(pos + i) * (1 - float(i) / blend); // no click
    m_sound = next;
    m_soundAt = m_framesSent;
    m_soundWarns = warns;
    m_maxFrames = m_framesSent + next.size();
}

bool AudioTest::start(aap::Session *session, Kind kind, QString *error)
{
    if (kind != Beeps && kind != Sound) {
        stop();
        m_beeps = 3;
        m_hz = 880;
        m_restoreFocus = 0;
    }
    if (!session) {
        if (error) *error = QStringLiteral("keine Verbindung zum Auto");
        return false;
    }
    const int streamType = kind == Media ? 3 : 1;
    const int ch = session->audioChannel(streamType);
    if (ch < 0) {
        if (error) *error = QStringLiteral("Auto hat keinen eingerichteten %1-Kanal")
                                .arg(kind == Media ? QStringLiteral("Medien") : QStringLiteral("Ansage"));
        return false;
    }
    m_session = session;
    m_kind = kind;
    session->audioFormat(ch, &m_rate, &m_channels);
    m_rate = qBound(8000, m_rate, 48000);
    m_channels = qBound(1, m_channels, 2);
    // media: 60 s max; beeps: 0.3 s each (guidance test: 3)
    m_maxFrames = kind == Media ? static_cast<qint64>(m_rate) * 60 : static_cast<qint64>(m_rate * 0.3 * m_beeps);
    if (kind == Sound) {
        m_sound = m_make(m_rate);
        m_soundAt = 0;
        m_soundWarns = false;
        m_maxFrames = m_sound.size();
    }

    session->requestAudioFocus(kind == Media ? 1 /*GAIN*/ : 3 /*GAIN_TRANSIENT_MAY_DUCK*/);
    if (!session->startAudio(ch)) {
        if (error) *error = QStringLiteral("START auf Kanal %1 nicht möglich").arg(ch);
        return false;
    }
    m_channel = ch;
    m_framesSent = 0;
    m_blocked = 0;
    m_clock.start();
    m_timer.start();
    if (kind == Media || kind == Guidance) emit log(QStringLiteral("Tontest %1 auf Kanal %2: %3 Hz, %4 Kanal/Kanäle")
                 .arg(kind == Media ? QStringLiteral("Musik") : QStringLiteral("Ansage"))
                 .arg(ch).arg(m_rate).arg(m_channels));
    return true;
}

void AudioTest::stop()
{
    if (m_channel < 0) return;
    m_timer.stop();
    if (m_session) {
        m_session->stopAudio(m_channel);
        m_session->requestAudioFocus((m_kind == Beeps || m_kind == Sound) && m_restoreFocus > 0 ? m_restoreFocus : 4 /*RELEASE*/);
    }
    if (m_kind == Media || m_kind == Guidance) emit log(QStringLiteral("Tontest gestoppt nach %1 s Ton").arg(double(m_framesSent) / m_rate, 0, 'f', 1));
    m_channel = -1;
    emit finished();
}

void AudioTest::onFocus(int state)
{
    // LOSS (3) or LOSS_TRANSIENT (5): the car wants the speakers back.
    if (running() && (state == 3 || state == 5)) {
        if (m_kind == Media || m_kind == Guidance) emit log(QStringLiteral("Auto nimmt Audio-Fokus weg, Tontest endet"));
        stop();
    }
}

QByteArray AudioTest::generate(qint64 firstFrame, int frames) const
{
    QByteArray out(frames * m_channels * 2, Qt::Uninitialized);
    qint16 *dst = reinterpret_cast<qint16 *>(out.data());
    for (int i = 0; i < frames; ++i) {
        const double t = double(firstFrame + i) / m_rate;
        double v = 0, left = 1, right = 1;
        if (m_kind == Media) {
            const int n = static_cast<int>(t / kNoteLen);
            const double inNote = t - n * kNoteLen;
            const double env = qMin(1.0, inNote / 0.01) * qMin(1.0, (kNoteLen - inNote) / 0.04);
            v = 0.25 * env * qSin(2 * M_PI * kNotes[n % kNoteCount] * t);
            // Stereo check every 12 notes: one note left only, next right only.
            if (n % 12 == 0) right = 0;
            else if (n % 12 == 1) left = 0;
        } else if (m_kind == Sound) {
            v = m_sound.value(int(firstFrame + i - m_soundAt));
        } else {
            v = beepAt(t, m_hz);
        }
        // little-endian signed 16 bit
        if (m_channels == 2) {
            *dst++ = qToLittleEndian(static_cast<qint16>(v * left * 32767));
            *dst++ = qToLittleEndian(static_cast<qint16>(v * right * 32767));
        } else {
            *dst++ = qToLittleEndian(static_cast<qint16>(v * 32767));
        }
    }
    return out;
}

void AudioTest::tick()
{
    if (!m_session || m_session->state() != aap::Session::Streaming) {
        stop();
        return;
    }
    // Stay ahead of real time: media in 20 ms packets. For announcements the
    // car (VW) allows only 4 open packets: 20 ms each would be a reserve of 80 ms,
    // torn by every small delay (it crackles). So 1024 frames as Android sends them.
    const bool media = m_kind == Media;
    const qint64 target = static_cast<qint64>((m_clock.nsecsElapsed() / 1e9 + (media ? 0.15 : 0.3)) * m_rate);
    const int chunk = media ? m_rate / 50 : m_rate <= 16000 ? 1024 : 2048;
    while (m_framesSent < target && m_framesSent < m_maxFrames) {
        if (!m_session->canSendAudio(m_channel)) {
            if (++m_blocked == 100) emit log(QStringLiteral("Tontest: Auto bestätigt keine Audiopakete (ACK fehlt)"));
            return;
        }
        const int n = static_cast<int>(qMin<qint64>(chunk, m_maxFrames - m_framesSent));
        const quint64 ts = static_cast<quint64>(m_framesSent * 1000000 / m_rate);
        m_session->sendAudio(m_channel, generate(m_framesSent, n), ts);
        m_framesSent += n;
    }
    // Let the last packet play out before STOP.
    if (m_framesSent >= m_maxFrames && m_clock.elapsed() > m_maxFrames * 1000 / m_rate + 400)
        stop();
}
