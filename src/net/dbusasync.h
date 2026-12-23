#pragma once

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusVariant>
#include <QVariantMap>
#include <QVector>
#include <functional>
#include <memory>

// D-Bus calls that never hold up the main loop. The car gets its answers from the same loop, so a
// frozen player or a slow Bluetooth service must not be waited for (docs/STABILITAET.md, step 2).
namespace DBusAsync {

typedef std::function<void(const QDBusMessage &)> Done;

// done() comes later, exactly once (answer, error or time-out), unless context is deleted before
inline void call(const QDBusConnection &bus, const QDBusMessage &m, int timeoutMs, QObject *context, const Done &done)
{
    auto *w = new QDBusPendingCallWatcher(bus.asyncCall(m, timeoutMs), context);
    QObject::connect(w, &QDBusPendingCallWatcher::finished, context, [done](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        done(w->reply());
    });
}

// All at once; done() gets the answers in the order of the questions when the last one is in
inline void callAll(const QDBusConnection &bus, const QVector<QDBusMessage> &questions, int timeoutMs, QObject *context,
                    const std::function<void(const QVector<QDBusMessage> &)> &done)
{
    if (questions.isEmpty()) {
        done(questions);
        return;
    }
    struct Round { QVector<QDBusMessage> answers; int open; };
    auto round = std::make_shared<Round>(Round{QVector<QDBusMessage>(questions.size()), questions.size()});
    for (int i = 0; i < questions.size(); ++i)
        call(bus, questions[i], timeoutMs, context, [round, i, done](const QDBusMessage &r) {
            round->answers[i] = r;
            if (--round->open == 0) done(round->answers);
        });
}

inline bool ok(const QDBusMessage &r) { return r.type() == QDBusMessage::ReplyMessage; }
// The other side exists but does not answer in time (frozen or overloaded)
inline bool timedOut(const QDBusMessage &r)
{
    return r.errorName() == QLatin1String("org.freedesktop.DBus.Error.NoReply")
        || r.errorName() == QLatin1String("org.freedesktop.DBus.Error.Timeout")
        || r.errorName() == QLatin1String("org.freedesktop.DBus.Error.TimedOut");
}

inline QVariantMap toMap(const QVariant &v)
{
    if (!v.canConvert<QDBusArgument>()) return v.toMap();
    QVariantMap map;
    const QDBusArgument arg = v.value<QDBusArgument>();
    arg >> map;
    return map;
}
inline QVariant first(const QDBusMessage &r) { return ok(r) ? r.arguments().value(0) : QVariant(); }

inline QDBusMessage getAll(const QString &service, const QString &path, const QString &iface)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, path, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("GetAll"));
    m << iface;
    m.setAutoStartService(false); // asking must not start an app
    return m;
}
inline QDBusMessage get(const QString &service, const QString &path, const QString &iface, const QString &name)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, path, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    m << iface << name;
    return m;
}
inline QVariant value(const QDBusMessage &getReply) { return first(getReply).value<QDBusVariant>().variant(); }

} // namespace DBusAsync
