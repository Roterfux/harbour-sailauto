#include "puremaps.h"
#include "../net/dbusasync.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusArgument>
#include <QFile>
#include <QPainter>
#include <QSvgRenderer>
#include <QVariantMap>

namespace {
const char kService[] = "io.github.rinigus.PureMaps";
const char kPath[] = "/io/github/rinigus/PureMaps/navigator";
const char kIface[] = "io.github.rinigus.PureMaps.navigator";
const char kAppPath[] = "/io/github/rinigus/PureMaps";
const char kAppIface[] = "io.github.rinigus.PureMaps";
}

bool NavState::operator==(const NavState &o) const
{
    return app == o.app && running == o.running && hasRoute == o.hasRoute && alongRoute == o.alongRoute
           && icon == o.icon && manDist == o.manDist && manTime == o.manTime && street == o.street
           && narrative == o.narrative && destDist == o.destDist && destTime == o.destTime
           && destEta == o.destEta && progress == o.progress && roundaboutExit == o.roundaboutExit
           && destDelay == o.destDelay && lanes == o.lanes && blink == o.blink;
}

PureMapsClient::PureMapsClient(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &PureMapsClient::poll);
}

void PureMapsClient::start()
{
    m_timer.start();
    poll();
}

void PureMapsClient::stop()
{
    m_timer.stop();
}

void PureMapsClient::poll()
{
    if (m_polling || !m_timer.isActive()) return;
    m_polling = true;
    DBusAsync::call(QDBusConnection::sessionBus(), DBusAsync::getAll(QLatin1String(kService), QLatin1String(kPath), QLatin1String(kIface)),
                    3000, this, [this](const QDBusMessage &r) {
        m_polling = false;
        // busy (it computes a route): what it said last still holds
        if (!m_timer.isActive() || DBusAsync::timedOut(r)) return;
        NavState s;
        // nobody has the name: not running. Any other error: running, but no navigation yet
        s.app = r.errorName() != QLatin1String("org.freedesktop.DBus.Error.ServiceUnknown")
             && r.errorName() != QLatin1String("org.freedesktop.DBus.Error.NameHasNoOwner")
             && r.errorName() != QLatin1String("org.freedesktop.DBus.Error.Disconnected");
        const QVariantMap p = DBusAsync::toMap(DBusAsync::first(r));
        if (!p.isEmpty()) {
        s.running = p.value(QStringLiteral("running")).toBool();
        s.hasRoute = p.value(QStringLiteral("hasRoute")).toBool();
        s.alongRoute = p.value(QStringLiteral("alongRoute")).toBool();
        s.icon = p.value(QStringLiteral("icon")).toString();
        s.manDist = p.value(QStringLiteral("manDist")).toString();
        s.manTime = p.value(QStringLiteral("manTime")).toString();
        s.street = p.value(QStringLiteral("street")).toString();
        s.narrative = p.value(QStringLiteral("narrative")).toString();
        s.destDist = p.value(QStringLiteral("destDist")).toString();
        s.destTime = p.value(QStringLiteral("destTime")).toString();
        s.destEta = p.value(QStringLiteral("destEta")).toString();
        s.progress = p.value(QStringLiteral("progress")).toInt();
        s.roundaboutExit = p.value(QStringLiteral("roundaboutExit")).toInt();
        }
        update(s);
    });
}

void PureMapsClient::update(const NavState &s)
{
    if (s.app != m_state.app)
        emit log(s.app ? QStringLiteral("Navigation: Pure Maps läuft") : QStringLiteral("Navigation: Pure Maps beendet"));
    if (s.running != m_state.running)
        emit log(s.running ? QStringLiteral("Navigation: Route aktiv (%1, %2)").arg(s.destDist, s.destTime)
                           : QStringLiteral("Navigation: keine aktive Route"));
    if (s != m_state) {
        m_state = s;
        emit changed();
    }
}

QImage PureMapsClient::icon(const QString &name, int size)
{
    if (name.isEmpty()) return QImage();
    const QString key = name + QLatin1Char('@') + QString::number(size);
    auto it = m_icons.constFind(key);
    if (it != m_icons.constEnd()) return *it;
    QImage img;
    const QString base = QStringLiteral("/usr/share/harbour-pure-maps/qml/icons/navigation/");
    for (const QString &f : {base + name + QStringLiteral("-white.svg"), base + name + QStringLiteral(".svg")}) {
        if (!QFile::exists(f)) continue;
        QSvgRenderer svg(f);
        if (!svg.isValid()) continue;
        img = QImage(size, size, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter p(&img);
        svg.render(&p);
        break;
    }
    m_icons.insert(key, img);
    return img;
}

void PureMapsClient::send(const char *path, const char *iface, const char *method, const QVariantList &args,
                          const std::function<void(const QDBusMessage &)> &done)
{
    QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kService), QLatin1String(path), QLatin1String(iface), QLatin1String(method));
    m.setArguments(args);
    DBusAsync::call(QDBusConnection::sessionBus(), m, 5000, this, done);
}

void PureMapsClient::stopNavigation()
{
    send(kPath, kIface, "Stop", QVariantList(), [this](const QDBusMessage &r) {
        emit log(DBusAsync::ok(r) ? QStringLiteral("Navigation: vom Auto aus gestoppt")
                                  : QStringLiteral("Navigation: Stopp fehlgeschlagen (%1)").arg(r.errorName()));
        QTimer::singleShot(300, this, &PureMapsClient::poll);
    });
}

void PureMapsClient::search(const QString &text)
{
    send(kAppPath, kAppIface, "Search", {text}, [this](const QDBusMessage &r) {
        emit log(DBusAsync::ok(r) ? QStringLiteral("Navigation: Ziel an Pure Maps geschickt")
                                  : QStringLiteral("Navigation: Suche an Pure Maps fehlgeschlagen (%1)").arg(r.errorName()));
    });
}

void PureMapsClient::startNavigation()
{
    send(kPath, kIface, "Start", QVariantList(), [this](const QDBusMessage &r) {
        emit log(DBusAsync::first(r).toBool() ? QStringLiteral("Navigation: vom Auto aus gestartet")
                 : QStringLiteral("Navigation: Start nicht möglich (%1)").arg(r.errorMessage().isEmpty() ? QStringLiteral("keine Route") : r.errorMessage()));
        QTimer::singleShot(300, this, &PureMapsClient::poll);
    });
}

void PureMapsClient::showPoi(const QString &title, double lat, double lon)
{
    send(kAppPath, kAppIface, "ShowPoi", {title, lat, lon}, [this](const QDBusMessage &r) {
        emit log(DBusAsync::ok(r) ? QStringLiteral("Navigation: gewähltes Ziel an Pure Maps geschickt")
                                  : QStringLiteral("Navigation: Ziel an Pure Maps fehlgeschlagen (%1)").arg(r.errorName()));
    });
}
