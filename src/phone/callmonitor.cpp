#include "callmonitor.h"
#include "../net/dbusasync.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QUrl>
#include <QVariantMap>


namespace {
QString numberKey(const QString &n)
{
    QString d;
    for (const QChar ch : n)
        if (ch.isDigit()) d += ch;
    return d.right(8); // ignores +49 / 0 prefixes
}

const char kService[] = "org.nemomobile.voicecall";
const char kManagerIface[] = "org.nemomobile.voicecall.VoiceCallManager";
const char kCallIface[] = "org.nemomobile.voicecall.VoiceCall";
const int kAnswerMs = 2000;

// voicecall AbstractVoiceCallHandler::VoiceCallStatus
enum { StNull, StActive, StHeld, StDialing, StAlerting, StIncoming, StWaiting, StDisconnected, StRejected, StIgnored };

} // namespace

CallMonitor::CallMonitor(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(500);
    connect(&m_timer, &QTimer::timeout, this, &CallMonitor::poll);
}

void CallMonitor::start()
{
    m_timer.start();
    poll();
}

void CallMonitor::stop()
{
    m_timer.stop();
}

void CallMonitor::poll()
{
    if (m_polling || !m_timer.isActive()) return;
    m_polling = true;
    const QDBusConnection bus = QDBusConnection::sessionBus();
    DBusAsync::call(bus, DBusAsync::getAll(QLatin1String(kService), QStringLiteral("/"), QLatin1String(kManagerIface)), kAnswerMs, this,
                    [this, bus](const QDBusMessage &r) {
        const QVariantMap mgr = DBusAsync::toMap(DBusAsync::first(r));
        if (mgr.isEmpty()) {
            m_polling = false;
            if (!m_serviceErrorLogged) {
                m_serviceErrorLogged = true;
                emit log(QStringLiteral("Anrufe: voicecall-Dienst nicht erreichbar (%1)").arg(r.errorMessage()));
            }
            // slow for a moment: the call is still there. For good: do not show it for ever
            if (DBusAsync::timedOut(r) && ++m_silentPolls < 3) return;
            if (m_timer.isActive()) evaluate(QStringList(), QVector<QVariantMap>());
            return;
        }
        m_serviceErrorLogged = false;
        m_silentPolls = 0;
        const QStringList ids = mgr.value(QStringLiteral("voiceCalls")).toStringList();
        QVector<QDBusMessage> questions;
        for (const QString &id : ids)
            questions << DBusAsync::getAll(QLatin1String(kService), QStringLiteral("/calls/") + id, QLatin1String(kCallIface));
        DBusAsync::callAll(bus, questions, kAnswerMs, this, [this, ids](const QVector<QDBusMessage> &answers) {
            m_polling = false;
            if (!m_timer.isActive()) return;
            QVector<QVariantMap> calls;
            for (const QDBusMessage &a : answers) {
                if (DBusAsync::timedOut(a)) return; // half a picture would end the call on the car screen
                calls << DBusAsync::toMap(DBusAsync::first(a));
            }
            evaluate(ids, calls);
        });
    });
}

void CallMonitor::evaluate(const QStringList &ids, const QVector<QVariantMap> &calls)
{
    // Pick the call that matters most: ringing > active > outgoing > held.
    CallInfo best;
    int bestRank = 0;
    for (int i = 0; i < ids.size(); ++i) {
        const QString &id = ids[i];
        const QVariantMap &c = calls[i];
        const int st = c.value(QStringLiteral("status")).toInt();
        CallInfo ci;
        int rank = 0;
        switch (st) {
        case StIncoming: case StWaiting: ci.state = CallInfo::Incoming; rank = 4; break;
        case StActive: ci.state = CallInfo::Active; rank = 3; break;
        case StDialing: case StAlerting: ci.state = CallInfo::Outgoing; rank = 2; break;
        case StHeld: ci.state = CallInfo::Held; rank = 1; break;
        default: break;
        }
        if (rank <= bestRank) continue;
        ci.id = id;
        ci.number = c.value(QStringLiteral("lineId")).toString();
        ci.startedAt = c.value(QStringLiteral("startedAt")).toDateTime();
        best = ci;
        bestRank = rank;
    }
    if (best.state != CallInfo::None) {
        if (best.number == m_call.number && best.id == m_call.id) {
            best.name = m_call.name;
            best.photo = m_call.photo;
        } else if (!m_dialKey.isEmpty() && numberKey(best.number) == m_dialKey) {
            best.name = m_dialName;
            best.photo = m_dialPhoto;
        } else {
            lookupContact(best.number, &best.name, &best.photo);
        }
        if (best.state == CallInfo::Active && !best.startedAt.isValid())
            best.startedAt = m_call.state == CallInfo::Active ? m_call.startedAt : QDateTime::currentDateTime();
    }
    if (!(best == m_call)) {
        m_call = best;
        emit changed();
    }
}

void CallMonitor::control(const QString &path, const char *iface, const char *method, const QVariantList &args,
                          const QString &good, const QString &bad)
{
    QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kService), path, QLatin1String(iface), QLatin1String(method));
    m.setArguments(args);
    DBusAsync::call(QDBusConnection::sessionBus(), m, 5000, this, [this, good, bad](const QDBusMessage &r) {
        const QVariant v = DBusAsync::first(r); // answer(), hangup(), dial() return bool
        if (!DBusAsync::ok(r)) emit log(bad.arg(r.errorMessage()));
        else if (v.type() == QVariant::Bool && !v.toBool()) emit log(bad.arg(QStringLiteral("abgelehnt")));
        else emit log(good);
        QTimer::singleShot(200, this, &CallMonitor::poll);
    });
}

void CallMonitor::answer()
{
    if (m_call.id.isEmpty()) return;
    control(QStringLiteral("/calls/") + m_call.id, kCallIface, "answer", QVariantList(),
            QStringLiteral("Anruf: angenommen"), QStringLiteral("Anruf: Annehmen fehlgeschlagen (%1)"));
}

void CallMonitor::hangup()
{
    if (m_call.id.isEmpty()) return;
    control(QStringLiteral("/calls/") + m_call.id, kCallIface, "hangup", QVariantList(),
            QStringLiteral("Anruf: aufgelegt/abgelehnt"), QStringLiteral("Anruf: Auflegen fehlgeschlagen (%1)"));
}

void CallMonitor::silenceRingtone()
{
    control(QStringLiteral("/"), kManagerIface, "silenceRingtone", QVariantList(),
            QStringLiteral("Anruf: Klingelton stumm"), QStringLiteral("Anruf: Stumm fehlgeschlagen (%1)"));
}

void CallMonitor::dial(const QString &number, const QString &name, const QImage &photo)
{
    m_dialKey = numberKey(number);
    m_dialName = name;
    m_dialPhoto = photo;
    DBusAsync::call(QDBusConnection::sessionBus(), DBusAsync::getAll(QLatin1String(kService), QStringLiteral("/"), QLatin1String(kManagerIface)),
                    5000, this, [this, number](const QDBusMessage &r) {
        // providers: "providerId:providerType", e.g. "ril_0:cellular"
        const QStringList providers = DBusAsync::toMap(DBusAsync::first(r)).value(QStringLiteral("providers")).toStringList();
        QString provider;
        for (const QString &pr : providers)
            if (pr.endsWith(QLatin1String(":cellular"))) { provider = pr.section(QLatin1Char(':'), 0, -2); break; }
        if (provider.isEmpty() && !providers.isEmpty()) provider = providers.first().section(QLatin1Char(':'), 0, -2);
        if (provider.isEmpty()) {
            emit log(QStringLiteral("Anruf: kein Anbieter/SIM gefunden (%1)")
                         .arg(DBusAsync::ok(r) ? providers.join(QLatin1Char(',')) : r.errorMessage()));
            return;
        }
        control(QStringLiteral("/"), kManagerIface, "dial", {provider, number},
                QStringLiteral("Anruf: wähle (über %1)").arg(provider), QStringLiteral("Anruf: Wählen fehlgeschlagen (%1)"));
    });
}

void CallMonitor::setContacts(const QVector<PhoneContact> &contacts)
{
    m_contacts = contacts;
    m_byNumber.clear();
    for (int i = 0; i < m_contacts.size(); ++i)
        for (const QString &n : m_contacts[i].numbers) {
            const QString k = numberKey(n);
            if (k.size() >= 6) m_byNumber.insert(k, i);
        }
}

void CallMonitor::lookupContact(const QString &number, QString *name, QImage *photo)
{
    const int i = m_byNumber.value(numberKey(number), -1);
    if (i < 0) return;
    *name = m_contacts[i].name;
    *photo = m_contacts[i].photo;
}
