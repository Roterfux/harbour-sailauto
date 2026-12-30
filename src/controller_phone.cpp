// Controller: calls and notifications
#include "controller.h"
#include "net/services.h"

#include <QLatin1Char>
#include <QLatin1String>
#include <QRegularExpression>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTime>
#include <QTimer>

bool Controller::callBlocksAudio() const
{
    const CallInfo &c = m_calls.call();
    return (c.state == CallInfo::Incoming && !m_callSilenced) || c.state == CallInfo::Active
           || c.state == CallInfo::Outgoing || c.state == CallInfo::Held;
}

void Controller::onCallChanged()
{
    const CallInfo c = m_calls.call();
    const QString who = c.name.isEmpty() ? (c.number.isEmpty() ? QStringLiteral("Unbekannt") : c.number) : c.name;
    if (c.state != m_lastCall.state || c.id != m_lastCall.id) {
        static const char *names[] = {"keiner", "eingehend", "aktiv", "ausgehend", "gehalten"};
        // Log the state, not the number (the log may be shared).
        appendLog(QStringLiteral("Anruf: %1%2").arg(QLatin1String(names[c.state]))
                      .arg(c.state == CallInfo::Incoming ? (c.name.isEmpty() ? QStringLiteral(" (unbekannt)") : QStringLiteral(" (Kontakt)"))
                                                         : QString()));
    }
    if (c.state == CallInfo::Incoming && (m_lastCall.state != CallInfo::Incoming || c.id != m_lastCall.id)) {
        // New ringing call: music off, speakers free for the car's phone.
        m_callSilenced = false;
        m_callHandled = false;
        if (m_mpris.playing()) {
            m_mpris.pause();
            m_pausedForCall = true;
        }
        stopCarAudio(QStringLiteral("Anruf"));
    }
    if ((c.state == CallInfo::Active || c.state == CallInfo::Outgoing) && m_carAudioOn)
        stopCarAudio(QStringLiteral("Gespräch"));
    if (c.state == CallInfo::None && m_lastCall.state != CallInfo::None) {
        QTimer::singleShot(3000, &m_phonebook, &PhoneBook::load); // refresh "Zuletzt"
        if (m_lastCall.state == CallInfo::Incoming && !m_callHandled) {
            const QString lastWho = m_lastCall.name.isEmpty() ? m_lastCall.number : m_lastCall.name;
            m_screen.showNotification(QStringLiteral("Telefon"), QStringLiteral("Verpasster Anruf"), lastWho);
        }
        if (m_pausedForCall) {
            m_pausedForCall = false;
            QTimer::singleShot(4500, this, [this]() { m_mpris.play(); }); // after the sound redirect is back
            appendLog(QStringLiteral("Anruf vorbei: Musik läuft weiter"));
        }
        m_callSilenced = false;
    }
    Q_UNUSED(who)
    m_lastCall = c;
    m_screen.setCall(c, m_callSilenced);
    syncRouterForCall();
    updateVideoHold();
}

void Controller::syncRouterForCall()
{
    // While a call rings or runs, the phone's sound must not go to our
    // virtual car output: Sailfish would route the call audio there too
    // (silence in the car). Paused, the call goes the normal way: Bluetooth
    // hands-free of the car.
    if (callBlocksAudio()) {
        if (m_router.running()) {
            stopRouter();
            m_routerPausedForCall = true;
            const PhoneState &ps = m_phoneStatus.state();
            appendLog(ps.btConnected ? QStringLiteral("Anruf: Ton-Umleitung pausiert, Gespräch über Bluetooth (%1)").arg(ps.btDevice)
                                     : QStringLiteral("Anruf: Ton-Umleitung pausiert, aber kein Bluetooth verbunden – Gespräch am Telefon"));
        }
    } else if (m_routerPausedForCall && !m_routerRetrying) {
        // The phone needs a moment to leave call mode (it moves streams
        // around, PulseAudio may even refuse for a while): try for ~40 s
        m_routerRetrying = true;
        restartRouterAfterCall(0);
    }
}

void Controller::restartRouterAfterCall(int attempt)
{
    static const int delays[] = {3000, 3000, 4000, 5000, 10000, 15000};
    const int tries = int(sizeof(delays) / sizeof(delays[0]));
    QTimer::singleShot(delays[attempt], this, [this, attempt, tries]() {
        if (!m_session || !m_routerPausedForCall) { m_routerRetrying = false; return; }
        if (callBlocksAudio()) { m_routerRetrying = false; return; } // next call: its end tries again
        startRouter();
        if (m_router.running()) {
            m_routerPausedForCall = false;
            m_routerRetrying = false;
            appendLog(attempt == 0 ? QStringLiteral("Anruf vorbei: Ton-Umleitung wieder an")
                                   : QStringLiteral("Anruf vorbei: Ton-Umleitung wieder an (Versuch %1)").arg(attempt + 1));
            for (int ms : {3000, 8000}) QTimer::singleShot(ms, &m_router, &AudioRouter::sweep);
            return;
        }
        if (attempt + 1 < tries) {
            restartRouterAfterCall(attempt + 1);
            return;
        }
        m_routerRetrying = false;
        m_routerPausedForCall = false;
        appendLog(QStringLiteral("Anruf vorbei: Ton-Umleitung NICHT wieder an (%1 Versuche in 40 s)").arg(tries));
    });
}

void Controller::onCallAction(const QString &action)
{
    if (action == QLatin1String("answer")) {
        m_callHandled = true;
        m_calls.answer();
    } else if (action == QLatin1String("decline") || action == QLatin1String("hangup")) {
        m_callHandled = true;
        m_calls.hangup();
    } else if (action == QLatin1String("silence") || action == QLatin1String("silence_music")) {
        m_calls.silenceRingtone();
        m_callSilenced = true;
        if (action == QLatin1String("silence_music") && m_pausedForCall) {
            m_pausedForCall = false;
            m_mpris.play();
            appendLog(QStringLiteral("Anruf stumm: Musik läuft weiter"));
        }
        m_screen.setCall(m_calls.call(), true);
        syncRouterForCall();
    }
}

void Controller::setNotifyToCar(bool on)
{
    if (on == m_notifyToCar) return;
    m_notifyToCar = on;
    QSettings().setValue(QStringLiteral("notifyToCar"), on);
    emit notifyToCarChanged();
    if (!on) m_notify.stop();
    else if (m_encoder.running()) m_notify.start();
    refreshCarSettings();
}

bool Controller::readAloudOn() const
{
    return Speaker::installed() && QSettings().value(QStringLiteral("notify/read"), true).toBool();
}

void Controller::updateUnreadUi()
{
    m_screen.setUnread(readAloudOn() ? m_unread.size() : 0, m_speaker.busy());
}

// Voice key / bell: the new notifications aloud (again: stop)
void Controller::readUnread()
{
    if (!readAloudOn()) return;
    if (m_speaker.busy()) {
        m_speaker.stop();
        appendLog(QStringLiteral("Vorlesen: gestoppt"));
        if (m_readPausedMusic) { m_readPausedMusic = false; m_mpris.play(); }
        updateUnreadUi();
        return;
    }
    QStringList parts;
    if (m_unread.isEmpty()) {
        parts << QStringLiteral("Keine neuen Nachrichten.");
    } else {
        parts << (m_unread.size() == 1 ? QStringLiteral("Eine neue Nachricht.") : QStringLiteral("%1 neue Nachrichten.").arg(m_unread.size()));
        for (const Unread &u : m_unread)
            parts << QStringLiteral("%1. %2. %3").arg(u.app, u.title, u.body.left(400));
    }
    // Log only how many (the log may be shared)
    appendLog(QStringLiteral("Vorlesen: %1 Nachricht(en)").arg(m_unread.size()));
    m_unread.clear();
    m_speaker.say(parts);
    updateUnreadUi();
}

CarScreen::Note *Controller::findNote(int id)
{
    for (CarScreen::Note &n : m_notes)
        if (n.id == id) return &n;
    return nullptr;
}

void Controller::pushNotes()
{
    m_screen.setNotes(m_notes, readAloudOn());
    m_screen.setQuickReplies(quickReplies());
}

// Quick replies: own list (app, Dienste page; one per line) and, with a
// route running, one with the arrival time first.
QStringList Controller::quickReplies() const
{
    QStringList out;
    if (m_ownNav.active() && m_ownNav.state().destSeconds > 0) {
        const QTime eta = QTime::currentTime().addSecs(int(m_ownNav.state().destSeconds));
        out << QStringLiteral("Bin unterwegs, Ankunft ca. %1.").arg(eta.toString(QStringLiteral("HH:mm")));
    }
    const QString own = QSettings().value(QStringLiteral("notify/replies")).toString();
    const QStringList lines = own.trimmed().isEmpty()
        ? QStringList{QStringLiteral("Bin am Fahren, melde mich später."), QStringLiteral("Ok, passt."),
                      QStringLiteral("Rufe gleich zurück."), QStringLiteral("Bin gleich da."), QStringLiteral("Danke!")}
        : own.split(QLatin1Char('\n'));
    for (const QString &l : lines)
        if (!l.trimmed().isEmpty() && out.size() < 6) out << l.trimmed();
    return out;
}

// Reply possible: SMS notifications whose title is a number or a contact's name
QString Controller::smsNumberFor(const QString &app, const QString &title, const QString &category) const
{
    const bool sms = category.startsWith(QStringLiteral("x-nemo.messaging.sms")) || category.startsWith(QStringLiteral("x-nemo.messaging.mms"))
                     || (category.isEmpty() && (app == QLatin1String("Nachrichten") || app == QLatin1String("Messages")));
    if (!sms) return QString();
    const QString t = title.trimmed();
    static const QRegularExpression numRe(QStringLiteral("^\\+?[0-9][0-9 ()/-]{3,}$"));
    if (numRe.match(t).hasMatch()) {
        QString n = t;
        n.remove(QRegularExpression(QStringLiteral("[ ()/-]")));
        return n;
    }
    for (const PhoneContact &k : m_phonebook.contacts()) {
        if (k.name.compare(t, Qt::CaseInsensitive) != 0 || k.numbers.isEmpty()) continue;
        for (int i = 0; i < k.numbers.size(); ++i) // a mobile number first
            if (k.labels.value(i).contains(QStringLiteral("Mobil"), Qt::CaseInsensitive)) return QString(k.numbers[i]).remove(QRegularExpression(QStringLiteral("[ ()/-]")));
        return QString(k.numbers.first()).remove(QRegularExpression(QStringLiteral("[ ()/-]")));
    }
    return QString();
}
