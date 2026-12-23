#include "smssender.h"
#include "../diag/watchdog.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDBusVariant>
#include <QTimer>

namespace {
const char kAmService[] = "org.freedesktop.Telepathy.AccountManager";
const char kAmPath[] = "/org/freedesktop/Telepathy/AccountManager";
const char kCdService[] = "org.freedesktop.Telepathy.ChannelDispatcher";
const char kCdPath[] = "/org/freedesktop/Telepathy/ChannelDispatcher";
const char kReqIface[] = "org.freedesktop.Telepathy.ChannelRequest";
const char kTp[] = "org.freedesktop.Telepathy.";

QVariant dbusProperty(const QString &service, const QString &path, const QString &iface, const QString &name)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, path, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    m << iface << name;
    const Watchdog::Task watch("SMS: Dienst abfragen");
    const QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 5000);
    if (r.type() != QDBusMessage::ReplyMessage || r.arguments().isEmpty()) return QVariant();
    return r.arguments().first().value<QDBusVariant>().variant();
}

QList<QDBusObjectPath> paths(const QVariant &v)
{
    QList<QDBusObjectPath> out;
    if (v.canConvert<QDBusArgument>()) {
        const QDBusArgument a = v.value<QDBusArgument>();
        a.beginArray();
        while (!a.atEnd()) {
            QDBusObjectPath p;
            a >> p;
            out.append(p);
        }
        a.endArray();
    } else {
        out = qdbus_cast<QList<QDBusObjectPath>>(v);
    }
    return out;
}
} // namespace

SmsSender::SmsSender(QObject *parent) : QObject(parent) {}

QString SmsSender::ringAccount(QString *error) const
{
    const QList<QDBusObjectPath> accounts = paths(dbusProperty(QString::fromLatin1(kAmService), QString::fromLatin1(kAmPath),
                                                           QString::fromLatin1(kAmService), QStringLiteral("ValidAccounts")));
    if (accounts.isEmpty()) {
        *error = QStringLiteral("kein Telepathy-Konto");
        return QString();
    }
    for (const QDBusObjectPath &a : accounts) {
        if (!a.path().contains(QStringLiteral("/ring/tel/"))) continue; // the SIM, not XMPP & co
        const QVariant en = dbusProperty(QString::fromLatin1(kAmService), a.path(), QStringLiteral("org.freedesktop.Telepathy.Account"), QStringLiteral("Enabled"));
        if (en.isValid() && !en.toBool()) continue;
        return a.path();
    }
    *error = QStringLiteral("kein SIM-Konto (ring)");
    return QString();
}

void SmsSender::send(const QString &number, const QString &text)
{
    if (busy()) {
        emit done(number, false, QStringLiteral("es wird schon gesendet"));
        return;
    }
    QString err;
    const QString account = ringAccount(&err);
    if (account.isEmpty()) {
        emit log(QStringLiteral("SMS: nicht gesendet (%1)").arg(err));
        emit done(number, false, err);
        return;
    }
    m_number = number;
    m_text = text;
    QVariantMap req;
    req.insert(QString::fromLatin1(kTp) + QStringLiteral("Channel.ChannelType"), QString::fromLatin1(kTp) + QStringLiteral("Channel.Type.Text"));
    req.insert(QString::fromLatin1(kTp) + QStringLiteral("Channel.TargetHandleType"), QVariant::fromValue<uint>(1)); // contact
    req.insert(QString::fromLatin1(kTp) + QStringLiteral("Channel.TargetID"), number);
    QDBusMessage m = QDBusMessage::createMethodCall(QString::fromLatin1(kCdService), QString::fromLatin1(kCdPath),
                                                    QStringLiteral("org.freedesktop.Telepathy.ChannelDispatcher"), QStringLiteral("EnsureChannel"));
    // User_Action_Time 0: no user action on the phone, so no window pops up there
    m << QVariant::fromValue(QDBusObjectPath(account)) << req << QVariant::fromValue<qint64>(0) << QString();
    QDBusPendingCallWatcher *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m, 10000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (!busy() || !m_request.isEmpty()) return; // this send already ended
        QDBusPendingReply<QDBusObjectPath> r = *w;
        if (r.isError()) {
            finish(false, r.error().message());
            return;
        }
        m_request = r.value().path();
        QDBusConnection bus = QDBusConnection::sessionBus();
        bus.connect(QString::fromLatin1(kCdService), m_request, QString::fromLatin1(kReqIface), QStringLiteral("SucceededWithChannel"),
                    this, SLOT(onSucceeded(QDBusObjectPath, QVariantMap, QDBusObjectPath, QVariantMap)));
        bus.connect(QString::fromLatin1(kCdService), m_request, QString::fromLatin1(kReqIface), QStringLiteral("Failed"),
                    this, SLOT(onFailed(QString, QString)));
        QDBusMessage p = QDBusMessage::createMethodCall(QString::fromLatin1(kCdService), m_request, QString::fromLatin1(kReqIface),
                                                        QStringLiteral("Proceed"));
        bus.asyncCall(p);
        const QString req = m_request;
        QTimer::singleShot(20000, this, [this, req]() { // no answer at all
            if (busy() && m_request == req) finish(false, QStringLiteral("keine Antwort von Telepathy"));
        });
    });
}

void SmsSender::onSucceeded(const QDBusObjectPath &connection, const QVariantMap &, const QDBusObjectPath &channel, const QVariantMap &)
{
    if (!busy()) return;
    sendOn(connection.path(), channel.path());
}

void SmsSender::onFailed(const QString &error, const QString &message)
{
    if (!busy()) return;
    finish(false, message.isEmpty() ? error : message);
}

void SmsSender::sendOn(const QString &connection, const QString &channel)
{
    // The connection's bus name is its object path with dots
    QString busName = connection.mid(1);
    busName.replace(QLatin1Char('/'), QLatin1Char('.'));
    // Message: header part + one text part (aa{sv})
    QDBusArgument parts;
    parts.beginArray(qMetaTypeId<QVariantMap>());
    QVariantMap header;
    header.insert(QStringLiteral("message-type"), QVariant::fromValue<uint>(0)); // normal
    parts << header;
    QVariantMap body;
    body.insert(QStringLiteral("content-type"), QStringLiteral("text/plain"));
    body.insert(QStringLiteral("content"), m_text);
    parts << body;
    parts.endArray();
    QDBusMessage m = QDBusMessage::createMethodCall(busName, channel, QString::fromLatin1(kTp) + QStringLiteral("Channel.Interface.Messages"),
                                                    QStringLiteral("SendMessage"));
    m << QVariant::fromValue(parts) << QVariant::fromValue<uint>(0);
    QDBusPendingCallWatcher *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m, 15000), this);
    const QString req = m_request; // answers after a timeout must not end a newer message
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, busName, channel, req](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (!busy() || m_request != req) return;
        const QDBusPendingReply<QString> r = *w;
        if (!r.isError()) {
            finish(true, QString());
            return;
        }
        // Older interface as a fallback: Channel.Type.Text.Send(u type, s text)
        QDBusMessage t = QDBusMessage::createMethodCall(busName, channel, QString::fromLatin1(kTp) + QStringLiteral("Channel.Type.Text"),
                                                        QStringLiteral("Send"));
        t << QVariant::fromValue<uint>(0) << m_text;
        const QString first = r.error().message();
        QDBusPendingCallWatcher *w2 = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(t, 15000), this);
        connect(w2, &QDBusPendingCallWatcher::finished, this, [this, first, req](QDBusPendingCallWatcher *w2) {
            w2->deleteLater();
            if (!busy() || m_request != req) return;
            const QDBusPendingReply<> r2 = *w2;
            finish(!r2.isError(), r2.isError() ? first : QString());
        });
    });
}

void SmsSender::finish(bool ok, const QString &error)
{
    const QString number = m_number;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!m_request.isEmpty()) {
        bus.disconnect(QString::fromLatin1(kCdService), m_request, QString::fromLatin1(kReqIface), QStringLiteral("SucceededWithChannel"),
                       this, SLOT(onSucceeded(QDBusObjectPath, QVariantMap, QDBusObjectPath, QVariantMap)));
        bus.disconnect(QString::fromLatin1(kCdService), m_request, QString::fromLatin1(kReqIface), QStringLiteral("Failed"),
                       this, SLOT(onFailed(QString, QString)));
    }
    m_number.clear();
    m_text.clear();
    m_request.clear();
    // The log never gets the number or the text: it may be shared for diagnosis.
    emit log(ok ? QStringLiteral("SMS: gesendet") : QStringLiteral("SMS: nicht gesendet (%1)").arg(error));
    emit done(number, ok, error);
}
