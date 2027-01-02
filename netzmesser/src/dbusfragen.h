#pragma once

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QVariantMap>
#include <QVector>
#include <functional>

// Asking oFono and ConnMan without blocking
namespace Bus {

const int kTimeoutMs = 4000;

QDBusMessage question(const QString &path, const char *iface, const char *method); // to oFono
void askAll(const QDBusConnection &bus, const QVector<QDBusMessage> &questions, QObject *context,
            const std::function<void(const QVector<QDBusMessage> &)> &done);
bool isReply(const QDBusMessage &m, int arguments);
QVariantMap mapOf(const QVariant &v);

struct Modem { QString path; QVariantMap props; };
QVector<Modem> modemsOf(const QDBusMessage &getModems); // only for a reply with one argument

} // namespace Bus
