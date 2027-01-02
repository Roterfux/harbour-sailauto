#include "modemreset.h"
#include "dbusfragen.h"

#include <QDBusArgument>
#include <QDBusError>
#include <QDBusVariant>
#include <QThread>

using namespace Bus;

ModemReset::Result ModemReset::run(QDBusConnection bus, const QString &path, int pauseMs)
{
    const auto ask = [&bus](const QDBusMessage &m, int ms) { return bus.call(m, QDBus::Block, ms); };
    const auto online = [&](bool on) {
        QDBusMessage m = question(path, "org.ofono.Modem", "SetProperty");
        m << QStringLiteral("Online") << QVariant::fromValue(QDBusVariant(on));
        return ask(m, 35000); // oFono itself gives up earlier
    };

    QDBusMessage flight = QDBusMessage::createMethodCall(QStringLiteral("net.connman"), QStringLiteral("/"),
                                                         QStringLiteral("net.connman.Manager"), QStringLiteral("GetProperties"));
    flight.setAutoStartService(false);
    const QDBusMessage f = ask(flight, kTimeoutMs);
    // Without a clear answer hands off: switching on could end a flight mode
    if (!isReply(f, 1)) return Failed;
    if (mapOf(f.arguments().first()).value(QStringLiteral("OfflineMode")).toBool()) return NotNeeded;

    const QDBusMessage modems = ask(question(QStringLiteral("/"), "org.ofono.Manager", "GetModems"), kTimeoutMs);
    if (!isReply(modems, 1)) return Failed;
    bool known = false;
    for (const Modem &m : modemsOf(modems)) {
        if (m.path == path) known = true;
        if (m.props.value(QStringLiteral("Emergency")).toBool()) return Call;
        const QDBusMessage calls = ask(question(m.path, "org.ofono.VoiceCallManager", "GetCalls"), kTimeoutMs);
        if (isReply(calls, 1)) {
            const QDBusArgument a = calls.arguments().first().value<QDBusArgument>();
            a.beginArray();
            if (!a.atEnd()) return Call;
        }
    }
    if (!known) return Failed;
    const QDBusMessage reg = ask(question(path, "org.ofono.NetworkRegistration", "GetProperties"), kTimeoutMs);
    if (isReply(reg, 1)) {
        const QString status = mapOf(reg.arguments().first()).value(QStringLiteral("Status")).toString();
        if (status == QLatin1String("registered") || status == QLatin1String("roaming")) return NotNeeded;
    }

    const QDBusMessage off = online(false);
    if (off.type() == QDBusMessage::ErrorMessage) {
        if (off.errorName().endsWith(QLatin1String("AccessDenied"))) return Denied;
        if (off.errorName().endsWith(QLatin1String("EmergencyActive"))) return Call;
    }
    QThread::msleep(ulong(pauseMs));
    // On again whatever happened before. (ConnMan does the same as soon as it notices.)
    for (int i = 0; i < 10; ++i) {
        if (online(true).type() == QDBusMessage::ReplyMessage) return off.type() == QDBusMessage::ReplyMessage ? Done : Failed;
        QThread::msleep(ulong(pauseMs));
    }
    return Failed;
}
