#include "navigator.h"

#include "../net/services.h"

#include <QJsonArray>
#include <cmath>
#include <utime.h>
#include <QDateTime>
#include <QStandardPaths>
#include <QFileInfo>
#include <QFile>
#include <QDir>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QtMath>

namespace {
const double kEarth = 6371000.0;

double distM(double lat1, double lon1, double lat2, double lon2)
{
    const double p1 = qDegreesToRadians(lat1), p2 = qDegreesToRadians(lat2);
    const double dp = p2 - p1, dl = qDegreesToRadians(lon2 - lon1);
    const double a = std::sin(dp / 2) * std::sin(dp / 2) + std::cos(p1) * std::cos(p2) * std::sin(dl / 2) * std::sin(dl / 2);
    return 2 * kEarth * std::atan2(std::sqrt(a), std::sqrt(1 - a));
}

// Valhalla: encoded polyline, precision 6
QVector<QPointF> decodePolyline6(const QString &enc)
{
    QVector<QPointF> out;
    const QByteArray b = enc.toLatin1();
    int i = 0;
    qint64 lat = 0, lon = 0;
    while (i < b.size()) {
        qint64 v[2];
        for (int k = 0; k < 2; ++k) {
            qint64 result = 0;
            int shift = 0, c;
            do {
                if (i >= b.size()) return out; // truncated: the points so far
                c = b[i++] - 63;
                result |= qint64(c & 0x1f) << shift;
                shift += 5;
            } while (c >= 0x20 && i < b.size());
            v[k] = (result & 1) ? ~(result >> 1) : (result >> 1);
        }
        lat += v[0];
        lon += v[1];
        out.append(QPointF(lat / 1e6, lon / 1e6));
    }
    return out;
}

QString routeUrl(bool online)
{
    const QString env = QString::fromLocal8Bit(qgetenv(online ? "SAILAUTO_ROUTE_ONLINE_URL" : "SAILAUTO_ROUTE_URL"));
    if (!env.isEmpty()) return env;
    return online ? Services::onlineUrl(Services::Routing) + QStringLiteral("/route")
                  : QStringLiteral("http://127.0.0.1:8553/v2/route");
}
} // namespace

Navigator::Navigator(QObject *parent) : QObject(parent), m_net(Services::newNet(this)) {}

void Navigator::setWaypoint(const QString &title, double lat, double lon)
{
    if (!m_active) {
        setDestination(title, lat, lon);
        return;
    }
    m_hasVia = true;
    m_viaTitle = title;
    m_viaLat = lat;
    m_viaLon = lon;
    ++m_routeGen; // a route still on its way has no stop: not used
    emit log(QStringLiteral("Navigation (SailAuto): Zwischenstopp eingefügt, Ziel bleibt"));
    requestRoute(true);
}

void Navigator::setDestination(const QString &title, double lat, double lon)
{
    m_hasVia = false;
    m_destTitle = title;
    m_destLat = lat;
    m_destLon = lon;
    m_active = true;
    ++m_routeGen; // a route still on its way goes to the old destination: not used
    m_shape.clear();
    m_man.clear();
    m_state = NavState();
    m_state.app = true;
    m_state.hasRoute = false;
    m_state.narrative = QStringLiteral("Route wird berechnet");
    emit changed();
    emit log(QStringLiteral("Navigation (SailAuto): Ziel gesetzt"));
    if (m_havePos) requestRoute(false);
}

void Navigator::stop()
{
    if (!m_active) return;
    m_active = false;
    ++m_routeGen;
    m_hasVia = false;
    m_shape.clear();
    m_man.clear();
    m_state = NavState();
    emit routeChanged();
    emit changed();
    emit log(QStringLiteral("Navigation (SailAuto): beendet"));
}

void Navigator::requestRoute(bool reroute)
{
    if (m_busy || !m_havePos) return;
    m_busy = true;
    m_lastReroute.start();
    QJsonObject from{{QStringLiteral("lat"), m_lat}, {QStringLiteral("lon"), m_lon}};
    if (m_bearing >= 0 && m_speed > 2) {
        from.insert(QStringLiteral("heading"), qRound(m_bearing));
        from.insert(QStringLiteral("heading_tolerance"), 45);
    }
    const QJsonObject to{{QStringLiteral("lat"), m_destLat}, {QStringLiteral("lon"), m_destLon}};
    QJsonArray locs{from};
    if (m_hasVia) // "break": a real stop (the route ends there and starts again)
        locs.append(QJsonObject{{QStringLiteral("lat"), m_viaLat}, {QStringLiteral("lon"), m_viaLon}, {QStringLiteral("type"), QStringLiteral("break")}});
    locs.append(to);
    const QJsonObject req{{QStringLiteral("locations"), locs},
                          {QStringLiteral("costing"), QStringLiteral("auto")},
                          {QStringLiteral("directions_options"),
                           QJsonObject{{QStringLiteral("units"), QStringLiteral("kilometers")},
                                       {QStringLiteral("language"), QStringLiteral("de-DE")}}}};
    const QByteArray json = QJsonDocument(req).toJson(QJsonDocument::Compact);
    const int gen = m_routeGen;
    auto send = [this, json, reroute, gen](bool online, auto &&self) -> void {
        QUrl url(routeUrl(online));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("json"), QString::fromUtf8(json));
        url.setQuery(q);
        QNetworkRequest r(url);
        r.setRawHeader("User-Agent", "SailAuto (Sailfish OS car navigation)");
        // No answer: given up, else m_busy stays set and no route comes any more
        QNetworkReply *rep = Services::watch(m_net->get(r), Services::Urgent, online ? 30000 : 20000);
        connect(rep, &QNetworkReply::finished, this, [this, rep, online, reroute, self, json, gen]() {
            rep->deleteLater();
            if (gen != m_routeGen) { // destination or stop changed meanwhile: route for the new one
                m_busy = false;
                if (m_active && m_havePos) requestRoute(m_hasVia);
                return;
            }
            const QByteArray body = rep->readAll();
            const bool ok = rep->error() == QNetworkReply::NoError
                            && QJsonDocument::fromJson(body).object().contains(QStringLiteral("trip"));
            if (!ok && !online && Services::allowOnline(Services::Routing)) { // offline server missing or no route: online
                self(true, self);
                return;
            }
            m_busy = false;
            if (!ok && m_active && useStoredRoute()) return; // no network: the route kept from before
            if (!ok) {
                m_pause.fail();
                const QString err = QJsonDocument::fromJson(body).object().value(QStringLiteral("error")).toString();
                emit log(QStringLiteral("Navigation (SailAuto): keine Route (%1)").arg(err.isEmpty() ? Services::errorText(rep) : err.left(120)));
                m_state.narrative = QStringLiteral("Keine Route gefunden");
                emit changed();
                return;
            }
            if (!m_active) return;
            m_usedOnline = online;
            if (!m_hasVia) storeRoute(body); // routes with a stop are one-offs
            parseRoute(body);
            requestLanes(json, online);
            emit log(QStringLiteral("Navigation (SailAuto): %1 %2, %3 (%4)")
                         .arg(reroute ? QStringLiteral("neue Route") : QStringLiteral("Route"), fmtDist(m_totalM), fmtTime(m_totalS),
                              online ? QStringLiteral("online") : QStringLiteral("offline")));
        });
    };
    if (!Services::enabled(Services::Routing)) {
        m_busy = false;
        emit log(QStringLiteral("Navigation (SailAuto): Routendienst ist aus (Seite Dienste)"));
        m_state.narrative = QStringLiteral("Routendienst aus");
        emit changed();
        return;
    }
    send(!Services::allowOffline(Services::Routing), send);
}

void Navigator::parseRoute(const QByteArray &json)
{
    const QJsonObject trip = QJsonDocument::fromJson(json).object().value(QStringLiteral("trip")).toObject();
    const QJsonArray legs = trip.value(QStringLiteral("legs")).toArray();
    m_shape.clear();
    m_man.clear();
    if (legs.isEmpty()) return;
    // All legs into one line (with a stop on the way there are two)
    QVector<int> legStart;
    for (int li = 0; li < legs.size(); ++li) {
        QVector<QPointF> part = decodePolyline6(legs[li].toObject().value(QStringLiteral("shape")).toString());
        if (!m_shape.isEmpty() && !part.isEmpty()) part.removeFirst(); // the joint point once
        legStart.append(qMax(0, m_shape.size() - 1));
        m_shape += part;
    }
    m_cum.resize(m_shape.size());
    double acc = 0;
    for (int i = 0; i < m_shape.size(); ++i) {
        if (i > 0) acc += distM(m_shape[i - 1].x(), m_shape[i - 1].y(), m_shape[i].x(), m_shape[i].y());
        m_cum[i] = acc;
    }
    m_totalM = acc;
    m_totalS = trip.value(QStringLiteral("summary")).toObject().value(QStringLiteral("time")).toDouble();
    m_viaMan = -1;
    for (int li = 0; li < legs.size(); ++li) {
    const QJsonArray mans = legs[li].toObject().value(QStringLiteral("maneuvers")).toArray();
    for (int mi = 0; mi < mans.size(); ++mi) {
        const QJsonObject o = mans[mi].toObject();
        const bool lastOfLeg = mi == mans.size() - 1, lastLeg = li == legs.size() - 1;
        if (li > 0 && mi == 0) continue; // "start" of the next leg: same place as the stop
        Maneuver m;
        m.type = o.value(QStringLiteral("type")).toInt();
        m.instruction = o.value(QStringLiteral("instruction")).toString();
        m.verbal = o.value(QStringLiteral("verbal_pre_transition_instruction")).toString();
        const QJsonArray streets = o.value(QStringLiteral("street_names")).toArray();
        m.street = streets.isEmpty() ? QString() : streets.first().toString();
        m.beginIndex = qBound(0, legStart.value(li) + o.value(QStringLiteral("begin_shape_index")).toInt(), qMax(0, m_shape.size() - 1));
        if (lastOfLeg && !lastLeg) { // the stop on the way
            m.via = true;
            m.instruction = QStringLiteral("Zwischenstopp: ") + m_viaTitle;
            m.street = m_viaTitle;
            m_viaMan = m_man.size();
        }
        m.roundaboutExit = o.value(QStringLiteral("roundabout_exit_count")).toInt();
        m.alongM = m_cum.value(m.beginIndex);
        m_man.append(m);
    }
    }
    m_seg = 0;
    m_along = 0;
    m_offCount = 0;
    m_announced = -1;
    m_arrivedTicks = 0;
    m_state.hasRoute = true;
    m_state.running = true;
    emit routeChanged();
    update();
}

void Navigator::updatePosition(double lat, double lon, double bearing, double speed)
{
    m_lat = lat;
    m_lon = lon;
    if (bearing >= 0) m_bearing = bearing;
    m_speed = speed < 0 ? 0 : speed;
    const bool first = !m_havePos;
    m_havePos = true;
    if (!m_active) return;
    if (m_shape.isEmpty()) {
        if (first || !m_pause.on(10000)) requestRoute(false); // no route: not again with every position
        return;
    }
    // Match to the route: nearest point on segments around the last match.
    const double kx = std::cos(qDegreesToRadians(lat)) * kEarth * M_PI / 180.0, ky = kEarth * M_PI / 180.0;
    double best = 1e18, bestAlong = m_along;
    int bestSeg = m_seg;
    const int from = qMax(0, m_seg - 3), to = qMin(m_shape.size() - 2, m_seg + 60);
    for (int i = from; i <= to; ++i) {
        const double ax = (m_shape[i].y() - lon) * kx, ay = (m_shape[i].x() - lat) * ky;
        const double bx = (m_shape[i + 1].y() - lon) * kx, by = (m_shape[i + 1].x() - lat) * ky;
        const double dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
        double t = len2 > 0 ? -(ax * dx + ay * dy) / len2 : 0;
        t = qBound(0.0, t, 1.0);
        const double px = ax + t * dx, py = ay + t * dy;
        const double d = std::sqrt(px * px + py * py);
        if (d < best) {
            best = d;
            bestSeg = i;
            bestAlong = m_cum[i] + t * (m_cum[i + 1] - m_cum[i]);
        }
    }
    const bool onRoute = best < 45;
    if (onRoute) {
        m_seg = bestSeg;
        m_along = qMax(m_along - 20, bestAlong); // no jumping backwards
        m_offCount = 0;
    } else if (m_arrivedTicks > 0) { // was there already, now looking for a place to park
        stop();
        return;
    } else if (++m_offCount >= 3 && m_speed > 1.5 && (!m_lastReroute.isValid() || m_lastReroute.elapsed() > 10000)) {
        emit log(QStringLiteral("Navigation (SailAuto): abseits der Route, berechne neu"));
        requestRoute(true);
    }
    m_state.alongRoute = onRoute;
    update();
}

void Navigator::requestLanes(const QByteArray &json, bool online)
{
    QJsonObject req = QJsonDocument::fromJson(json).object();
    req.insert(QStringLiteral("format"), QStringLiteral("osrm"));
    QUrl url(routeUrl(online));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("json"), QString::fromUtf8(QJsonDocument(req).toJson(QJsonDocument::Compact)));
    url.setQuery(q);
    QNetworkRequest r(url);
    r.setRawHeader("User-Agent", "SailAuto (Sailfish OS car navigation)");
    QNetworkReply *rep = Services::watch(m_net->get(r), Services::Normal, 30000);
    const int routeSize = m_shape.size(), gen = m_routeGen;
    connect(rep, &QNetworkReply::finished, this, [this, rep, routeSize, gen]() {
        rep->deleteLater();
        if (rep->error() != QNetworkReply::NoError || gen != m_routeGen || routeSize != m_shape.size() || !m_active) return; // no lanes then
        parseLanes(rep->readAll());
    });
}

void Navigator::parseLanes(const QByteArray &json)
{
    // OSRM: routes[0].legs[0].steps[].intersections[] {location [lon,lat], lanes [{indications [..], valid}]}
    // The lanes at the maneuver's intersection belong to that maneuver.
    const QJsonArray routes = QJsonDocument::fromJson(json).object().value(QStringLiteral("routes")).toArray();
    if (routes.isEmpty()) return;
    int withLanes = 0;
    for (const QJsonValue &lv : routes.first().toObject().value(QStringLiteral("legs")).toArray())
        for (const QJsonValue &sv : lv.toObject().value(QStringLiteral("steps")).toArray())
            for (const QJsonValue &iv : sv.toObject().value(QStringLiteral("intersections")).toArray()) {
                const QJsonObject is = iv.toObject();
                const QJsonArray lanes = is.value(QStringLiteral("lanes")).toArray();
                if (lanes.isEmpty()) continue;
                const QJsonArray loc = is.value(QStringLiteral("location")).toArray();
                const double lat = loc.at(1).toDouble(), lon = loc.at(0).toDouble();
                // the maneuver at this spot (within 30 m)
                int best = -1;
                double bestD = 30;
                for (int k = 0; k < m_man.size(); ++k) {
                    const QPointF &p = m_shape.value(m_man[k].beginIndex);
                    const double d = distM(lat, lon, p.x(), p.y());
                    if (d < bestD) { bestD = d; best = k; }
                }
                if (best < 0) continue;
                QStringList parts;
                bool anyValid = false;
                for (const QJsonValue &l : lanes) {
                    const QJsonObject lo = l.toObject();
                    QStringList ind;
                    for (const QJsonValue &x : lo.value(QStringLiteral("indications")).toArray()) ind << x.toString();
                    const bool valid = lo.value(QStringLiteral("valid")).toBool();
                    anyValid |= valid;
                    parts << ind.join(QLatin1Char('|')) + (valid ? QStringLiteral("*") : QString());
                }
                if (!anyValid || parts.size() < 2) continue; // one lane or no advice: nothing to show
                m_man[best].lanes = parts.join(QLatin1Char(','));
                ++withLanes;
            }
    if (withLanes) {
        emit log(QStringLiteral("Navigation (SailAuto): Spurempfehlung für %1 Abbiegungen").arg(withLanes));
        update();
    }
}

void Navigator::update()
{
    if (m_man.isEmpty()) return;
    // Next maneuver: the first one ahead of us
    int next = m_man.size() - 1;
    for (int i = 0; i < m_man.size(); ++i)
        if (m_man[i].alongM > m_along + 5) { next = i; break; }
    if (m_hasVia && m_viaMan >= 0 && next > m_viaMan) {
        m_hasVia = false; // stop passed: from here on the plain route to the destination
        emit log(QStringLiteral("Navigation (SailAuto): Zwischenstopp erreicht, weiter zum Ziel"));
    }
    const Maneuver &m = m_man[next];
    const double toMan = qMax(0.0, m.alongM - m_along);
    const double remaining = qMax(0.0, m_totalM - m_along);
    const double remainingS = m_totalM > 0 ? m_totalS * remaining / m_totalM : 0;
    m_state.app = true;
    m_state.running = true;
    m_state.hasRoute = true;
    m_state.icon = iconFor(m.type, m.roundaboutExit);
    m_state.roundaboutExit = m.roundaboutExit;
    m_state.manDist = fmtDist(toMan);
    m_state.manTime = fmtTime(m_speed > 1 ? toMan / m_speed : 0);
    m_state.street = m.street;
    m_state.narrative = m.instruction;
    m_state.destDist = fmtDist(remaining);
    m_state.destTime = fmtTime(remainingS);
    m_state.destSeconds = remainingS;
    m_state.destEta = QDateTime::currentDateTime().addSecs(qint64(remainingS)).toString(QStringLiteral("HH:mm"));
    m_state.progress = m_totalM > 0 ? int(100 * m_along / m_totalM) : 0;
    m_state.blink = 0; // 5 s ahead until just behind the corner
    for (const Maneuver &x : m_man) {
        const double d = x.alongM - m_along;
        if (m_state.alongRoute && d > -15 && d < qBound(40.0, m_speed * 5, 200.0) && side(x.type)) {
            m_state.blink = side(x.type);
            break;
        }
    }
    m_state.lanes = toMan < 1500 ? m.lanes : QString(); // only when it matters
    // Announce once per maneuver: ~ 10 s ahead (at least 150 m)
    const double ahead = qMax(150.0, m_speed * 12);
    if (next != m_announced && toMan < ahead && !m.verbal.isEmpty()) {
        m_announced = next;
        emit announce(m.verbal);
    }
    // Arrival
    if (remaining < 25 || (m.type >= 4 && m.type <= 6 && !m.via && toMan < 25)) {
        m_state.manDist = QStringLiteral("Ziel erreicht");
        if (++m_arrivedTicks == 1) {
            emit log(QStringLiteral("Navigation (SailAuto): Ziel erreicht"));
            emit arrived();
        }
        if (m_arrivedTicks > 10) { stop(); return; }
    }
    emit changed();
}

int Navigator::side(int t)
{
    switch (t) {
    case 5: case 9: case 10: case 11: case 12: case 18: case 20: case 23: case 27: case 37: return 1; // 27: leaving a roundabout
    case 6: case 13: case 14: case 15: case 16: case 19: case 21: case 24: case 38: return -1;
    default: return 0;
    }
}

QString Navigator::iconFor(int t, int exitCount)
{
    Q_UNUSED(exitCount)
    switch (t) {
    case 1: case 2: case 3: return QStringLiteral("depart");
    case 4: return QStringLiteral("arrive");
    case 5: return QStringLiteral("arrive-right");
    case 6: return QStringLiteral("arrive-left");
    case 9: return QStringLiteral("turn-slight-right");
    case 10: return QStringLiteral("turn-right");
    case 11: return QStringLiteral("turn-sharp-right");
    case 12: case 13: return QStringLiteral("uturn");
    case 14: return QStringLiteral("turn-sharp-left");
    case 15: return QStringLiteral("turn-left");
    case 16: return QStringLiteral("turn-slight-left");
    case 17: return QStringLiteral("on-ramp-straight");
    case 18: return QStringLiteral("on-ramp-right");
    case 19: return QStringLiteral("on-ramp-left");
    case 20: return QStringLiteral("off-ramp-right");
    case 21: return QStringLiteral("off-ramp-left");
    case 22: return QStringLiteral("fork-straight");
    case 23: return QStringLiteral("fork-right");
    case 24: return QStringLiteral("fork-left");
    case 25: return QStringLiteral("merge-straight");
    case 26: case 27: return QStringLiteral("roundabout-right");
    case 28: case 29: return QStringLiteral("ferry");
    case 37: return QStringLiteral("merge-right");
    case 38: return QStringLiteral("merge-left");
    default: return QStringLiteral("continue");
    }
}

QString Navigator::fmtDist(double m)
{
    if (m < 1000) return QStringLiteral("%1 m").arg(qMax(0, qRound(m / 10) * 10));
    if (m < 10000) return QStringLiteral("%1 km").arg(QString::number(m / 1000, 'f', 1).replace(QLatin1Char('.'), QLatin1Char(',')));
    return QStringLiteral("%1 km").arg(qRound(m / 1000));
}

QString Navigator::fmtTime(double s)
{
    const int min = qRound(s / 60);
    if (min < 60) return QStringLiteral("%1 min").arg(min);
    return QStringLiteral("%1 h %2 min").arg(min / 60).arg(min % 60, 2, 10, QLatin1Char('0'));
}

QString Navigator::routeFile() const
{
    const QString key = QStringLiteral("%1,%2").arg(m_destLat, 0, 'f', 4).arg(m_destLon, 0, 'f', 4);
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/routes/")
           + QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Md5).toHex()) + QStringLiteral(".json");
}

void Navigator::storeRoute(const QByteArray &json)
{
    const QString f = routeFile();
    QDir dir(QFileInfo(f).absolutePath());
    dir.mkpath(QStringLiteral("."));
    QFile out(f);
    if (out.open(QIODevice::WriteOnly)) out.write(json);
    // routes not used for 3 months go
    const QDateTime old = QDateTime::currentDateTime().addDays(-90);
    for (const QFileInfo &fi : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files))
        if (fi.lastModified() < old) QFile::remove(fi.filePath());
}

bool Navigator::useStoredRoute()
{
    QFile in(routeFile());
    if (!in.open(QIODevice::ReadOnly)) return false;
    const QByteArray json = in.readAll();
    in.close();
    // only if we are on it (within ~300 m of its line)
    const QJsonObject trip = QJsonDocument::fromJson(json).object().value(QStringLiteral("trip")).toObject();
    double best = 1e18;
    for (const QJsonValue &lv : trip.value(QStringLiteral("legs")).toArray())
        for (const QPointF &pt : decodePolyline6(lv.toObject().value(QStringLiteral("shape")).toString())) {
            const double k = M_PI / 180.0;
            const double x = (pt.y() - m_lon) * k * std::cos((pt.x() + m_lat) / 2 * k), y = (pt.x() - m_lat) * k;
            best = qMin(best, std::sqrt(x * x + y * y) * 6371000.0);
        }
    if (best > 300) {
        emit log(QStringLiteral("Navigation (SailAuto): gespeicherte Route da, aber %1 m entfernt").arg(qRound(best)));
        return false;
    }
    ::utime(QFile::encodeName(routeFile()).constData(), nullptr); // used: keeps it 3 more months
    m_usedOnline = false;
    parseRoute(json);
    emit log(QStringLiteral("Navigation (SailAuto): kein Routendienst erreichbar, nutze die gespeicherte Route (%1, %2)")
                 .arg(fmtDist(m_totalM), fmtTime(m_totalS)));
    return true;
}

QVector<Navigator::Sample> Navigator::samplesAhead(double stepM, int maxN) const
{
    QVector<Sample> out;
    if (!m_active || m_shape.size() < 2 || m_cum.size() != m_shape.size() || maxN < 2) return out;
    const double remain = m_totalM - m_along;
    if (remain < 500) return out;
    // Remaining time: the guidance's own (with traffic) or the route's share
    const double secs = m_state.destSeconds > 0 ? m_state.destSeconds : m_totalS * remain / qMax(1.0, m_totalM);
    const double step = qMax(stepM, remain / (maxN - 1));
    auto add = [&](int i) {
        const double ahead = qMax(0.0, m_cum[i] - m_along);
        out.append({m_shape[i].x(), m_shape[i].y(), ahead / 1000.0, secs * ahead / remain});
    };
    out.append({m_havePos ? m_lat : m_shape[qMin(m_seg, m_shape.size() - 1)].x(),
                m_havePos ? m_lon : m_shape[qMin(m_seg, m_shape.size() - 1)].y(), 0, 0});
    double next = m_along + step;
    for (int i = qMax(0, m_seg); i < m_shape.size() - 1 && out.size() < maxN - 1; ++i)
        if (m_cum[i] >= next && m_totalM - m_cum[i] > step / 3) { // not right before the destination
            add(i);
            next = m_cum[i] + step;
        }
    add(m_shape.size() - 1);
    return out;
}
