#include "speaker.h"

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFile>
#include <QProcess>

namespace {
const char *kService = "org.mkiol.Speech";
const char *kPath = "/";
const char *kIface = "org.mkiol.Speech";
}

Speaker::Speaker(QObject *parent) : QObject(parent)
{
    QDBusConnection::sessionBus().connect(QLatin1String(kService), QLatin1String(kPath), QLatin1String(kIface),
                                          QStringLiteral("TtsPlaySpeechFinished"), this, SLOT(onFinished(int)));
    // Speech Note's service quits when nobody keeps it alive
    m_keepAlive.setInterval(20000);
    connect(&m_keepAlive, &QTimer::timeout, this, []() {
        QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kService), QLatin1String(kPath), QLatin1String(kIface),
                                                        QStringLiteral("KeepAliveService"));
        QDBusConnection::sessionBus().asyncCall(m);
    });
    // A part that never reports "finished" (voice missing, service gone): go on
    m_watchdog.setSingleShot(true);
    connect(&m_watchdog, &QTimer::timeout, this, [this]() {
        emit log(QStringLiteral("Vorlesen: Speech Note meldet kein Ende, weiter"));
        m_task = -1;
        if (!m_queue.isEmpty()) m_queue.removeFirst(); // this part is done (else it repeats forever)
        next();
    });
}

bool Speaker::installed()
{
    return QFile::exists(QStringLiteral("/usr/bin/harbour-dsnote")) || qEnvironmentVariableIsSet("SAILAUTO_FAKE_DSNOTE"); // tests
}

void Speaker::say(const QStringList &parts, const QString &lang)
{
    stop();
    m_queue = parts;
    m_lang = lang;
    m_tries = 0;
    m_fallbackLang = false;
    if (m_queue.isEmpty()) return;
    m_keepAlive.start();
    emit started();
    next();
}

void Speaker::stop()
{
    ++m_gen; // replies still on the way belong to the old texts
    m_queue.clear();
    m_watchdog.stop();
    if (m_task >= 0) {
        QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kService), QLatin1String(kPath), QLatin1String(kIface),
                                                        QStringLiteral("TtsStopSpeech"));
        m << m_task;
        QDBusConnection::sessionBus().asyncCall(m);
        m_task = -1;
    }
    m_keepAlive.stop();
}

void Speaker::next()
{
    if (m_queue.isEmpty()) {
        m_keepAlive.stop();
        m_watchdog.stop();
        emit finished();
        return;
    }
    call(m_queue.first());
}

void Speaker::call(const QString &text)
{
    QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kService), QLatin1String(kPath), QLatin1String(kIface),
                                                    QStringLiteral("TtsPlaySpeech"));
    m << text << (m_fallbackLang ? QString() : m_lang);
    auto *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m, 20000), this);
    const int gen = m_gen;
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, w, text, gen]() {
        w->deleteLater();
        QDBusPendingReply<int> r = *w;
        if (gen != m_gen) { // stopped or new text meanwhile
            if (!r.isError() && r.value() >= 0) {
                QDBusMessage s = QDBusMessage::createMethodCall(QLatin1String(kService), QLatin1String(kPath), QLatin1String(kIface),
                                                                QStringLiteral("TtsStopSpeech"));
                s << r.value();
                QDBusConnection::sessionBus().asyncCall(s);
            }
            return;
        }
        if (r.isError()) {
            // Service not running: start it once, then try again
            if (++m_tries <= 2) {
                if (m_tries == 1) {
                    emit log(QStringLiteral("Vorlesen: starte Speech Note (%1)").arg(r.error().name()));
                    QProcess::startDetached(QStringLiteral("/usr/bin/harbour-dsnote"), {QStringLiteral("--service")});
                }
                QTimer::singleShot(4000, this, [this, text, gen]() { if (gen == m_gen && !m_queue.isEmpty()) call(text); });
                return;
            }
            emit log(QStringLiteral("Vorlesen: Speech Note nicht erreichbar (%1)").arg(r.error().message()));
            m_queue.clear();
            next();
            return;
        }
        if (r.value() < 0) {
            if (!m_fallbackLang) { // no voice for this language: the default voice
                m_fallbackLang = true;
                emit log(QStringLiteral("Vorlesen: keine Stimme für \"%1\" in Speech Note, nehme die Standardstimme").arg(m_lang));
                call(text);
                return;
            }
            emit log(QStringLiteral("Vorlesen: Speech Note kann nicht sprechen (keine Stimme geladen?)"));
            m_queue.clear();
            next();
            return;
        }
        m_task = r.value();
        m_watchdog.start(qBound(8000, int(text.size()) * 150, 90000));
    });
}

void Speaker::onFinished(int task)
{
    if (task != m_task) return;
    m_task = -1;
    m_watchdog.stop();
    if (!m_queue.isEmpty()) m_queue.removeFirst();
    QTimer::singleShot(300, this, &Speaker::next); // short pause between messages
}
