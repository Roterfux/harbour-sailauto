#include "verbindung.h"

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QElapsedTimer>
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QTimer>
#include <memory>

Link Link::fromConnman(const QDBusMessage &r)
{
    Link l;
    if (r.type() != QDBusMessage::ReplyMessage || r.arguments().isEmpty()) return l;
    const QDBusArgument arg = r.arguments().first().value<QDBusArgument>();
    arg.beginArray();
    while (!arg.atEnd()) {
        QDBusObjectPath path;
        QVariantMap p;
        arg.beginStructure();
        arg >> path >> p;
        arg.endStructure();
        const QString state = p.value(QStringLiteral("State")).toString(), type = p.value(QStringLiteral("Type")).toString();
        if (state != QLatin1String("online") && state != QLatin1String("ready")) continue;
        if (l.via.isEmpty()) { // the first connected one has the default route
            l.via = type;
            l.online = state == QLatin1String("online");
        }
        if (type == QLatin1String("cellular")) l.mobile = true;
        if (type != QLatin1String("wifi") || l.wifi) continue;
        l.wifi = true;
        l.wifiName = p.value(QStringLiteral("Name")).toString();
        l.wifiMhz = p.value(QStringLiteral("Frequency")).toInt();
        // Sailfish's ConnMan: strength = dBm + 120, limited to 0..100 (plugins/sailfish_wifi.c)
        const int strength = p.value(QStringLiteral("Strength")).toInt();
        if (strength > 0) l.wifiDbm = strength - 120;
    }
    arg.endArray();
    return l;
}

int Link::wifiLevel(int dbm)
{
    if (dbm == Signal::kNone) return -1;
    return dbm >= -55 ? 4 : dbm >= -67 ? 3 : dbm >= -75 ? 2 : dbm >= -82 ? 1 : 0;
}

QString Link::wifiBand(int mhz)
{
    if (mhz >= 2400 && mhz < 2500) return QStringLiteral("2,4 GHz");
    if (mhz >= 4900 && mhz < 5925) return QStringLiteral("5 GHz");
    if (mhz >= 5925 && mhz < 7200) return QStringLiteral("6 GHz");
    return QString();
}

QString Link::viaText(const QString &via)
{
    if (via == QLatin1String("wifi")) return QStringLiteral("WLAN");
    if (via == QLatin1String("cellular")) return QStringLiteral("Mobilfunk");
    if (via == QLatin1String("vpn")) return QStringLiteral("VPN");
    return via;
}

QVariantMap Link::toMap() const
{
    QVariantMap m;
    m.insert(QStringLiteral("via"), via);
    m.insert(QStringLiteral("viaText"), viaText(via));
    m.insert(QStringLiteral("online"), online);
    m.insert(QStringLiteral("wifi"), wifi);
    m.insert(QStringLiteral("mobile"), mobile);
    m.insert(QStringLiteral("wifiName"), wifiName);
    m.insert(QStringLiteral("wifiBand"), wifiBand(wifiMhz));
    if (wifiDbm != Signal::kNone) m.insert(QStringLiteral("wifiDbm"), wifiDbm);
    m.insert(QStringLiteral("wifiLevel"), wifiLevel(wifiDbm));
    m.insert(QStringLiteral("wifiText"), Signal::levelText(wifiLevel(wifiDbm)));
    return m;
}

void Probe::start(const QString &host, quint16 port, int timeoutMs, QObject *context,
                  const std::function<void(const Probe &)> &done)
{
    struct State { QElapsedTimer clock; bool found = false, over = false; };
    auto st = std::make_shared<State>();
    auto *s = new QTcpSocket(context);
    s->setProxy(QNetworkProxy::NoProxy);
    const auto end = [st, s, done](Probe::Result r, int ms) {
        if (st->over) return; // error and time-out can both come
        st->over = true;
        s->abort();
        s->deleteLater();
        Probe p;
        p.result = r;
        p.ms = ms;
        done(p);
    };
    QObject::connect(s, &QTcpSocket::hostFound, s, [st]() { st->found = true; st->clock.start(); });
    QObject::connect(s, &QTcpSocket::connected, s, [st, end]() { end(Ok, int(st->clock.elapsed())); });
    QObject::connect(s, static_cast<void (QTcpSocket::*)(QAbstractSocket::SocketError)>(&QTcpSocket::error), s,
                     [st, end](QAbstractSocket::SocketError) { end(st->found ? NoAnswer : NoName, 0); });
    QTimer::singleShot(timeoutMs, s, [st, end]() { end(st->found ? NoAnswer : NoName, 0); });
    s->connectToHost(host, port);
}
