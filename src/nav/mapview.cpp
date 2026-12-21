#include "mapview.h"
#include "../ui/mdi.h"

#include "../net/services.h"

#include <utime.h>
#include <QDateTime>
#include <QSet>
#include <QDirIterator>
#include <QFileInfo>
#include <QFile>
#include <QLocale>
#include <QSettings>
#include <QPainterPath>
#include <QUrlQuery>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDir>
#include <QLinearGradient>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QElapsedTimer>
#include <QPaintEngine>
#include <QMatrix3x3>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLTexture>
#include <QTimer>
#include <QVector2D>
#include <QPolygonF>
#include <QStandardPaths>
#include <QTransform>
#include <QtMath>
#include <algorithm>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>

namespace {
const int kTile = 256;
const int kGrid = 7;              // canvas = 7x7 tiles (view reaches ~2.8 tiles ahead)
const double kVectorScale = 1.5; // vector canvas pixels per map pixel
const int kMaxPending = 6;        // OSM Scout Server renders one by one
}

MapView::MapView(QObject *parent) : QObject(parent)
{
    m_net = new QNetworkAccessManager(this);
    auto *cache = new QNetworkDiskCache(this);
    cache->setCacheDirectory(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/tiles"));
    cache->setMaximumCacheSize(80 * 1024 * 1024);
    m_net->setCache(cache);
    connect(m_net, &QNetworkAccessManager::finished, this, &MapView::onReply);
    m_url = QStringLiteral("http://127.0.0.1:8553/v1/tile?style=default&daylight={daylight}&shift=0&scale=1&z={z}&x={x}&y={y}");
    QTimer::singleShot(60000, this, &MapView::trimStore); // tiles not used for 3 months go
}

QString MapView::tileTemplate() const
{
    // Online: openstreetmap.org standard tiles (no key needed; names are in the
    // picture, the upright overlay keeps the important ones readable).
    if (m_online) return QStringLiteral("https://tile.openstreetmap.org/{z}/{x}/{y}.png");
    return m_url;
}

void MapView::setSourceMode(int mode)
{
    if (mode == m_srcMode) return;
    m_srcMode = mode;
    if (mode == 1) { // phone only: back to OSM Scout Server
        m_vtSource = 0;
        m_online = false;
    } else if (mode == 2 && m_vtSource == 0) {
        m_vtSource = 1; // OpenFreeMap (TileJSON comes on the next tile request)
    }
    m_vtFails = 0;
    m_vtOk = 0;
    m_vtNetOk = 0;
    m_vtRefused = 0;
    m_failed.clear();
    m_canvasDirty = true;
    emit log(mode == 1 ? QStringLiteral("Karte: nur OSM Scout Server") : mode == 2 ? QStringLiteral("Karte: nur online")
                       : QStringLiteral("Karte: automatisch (Telefon, sonst online)"));
}

// Elevation tiles (Terrarium PNG: height = R*256 + G + B/256 - 32768 m) ->
// shade: dark on slopes facing away from the light (north-west, 45 deg),
// slightly bright on slopes facing it; flat land stays clear.
QImage MapView::hillshade(const QImage &terrarium, int z, int y)
{
    const QImage src = terrarium.convertToFormat(QImage::Format_RGB32);
    const int w = src.width(), h = src.height();
    QVector<float> e(w * h);
    for (int j = 0; j < h; ++j) {
        const QRgb *line = reinterpret_cast<const QRgb *>(src.constScanLine(j));
        for (int i = 0; i < w; ++i)
            e[j * w + i] = qRed(line[i]) * 256.0f + qGreen(line[i]) + qBlue(line[i]) / 256.0f - 32768.0f;
    }
    const double n = M_PI * (1.0 - 2.0 * (y + 0.5) / double(1 << z));
    const double lat = std::atan(std::sinh(n));
    const double px = 156543.03392 * std::cos(lat) / double(1 << z) * 256.0 / w; // metres per pixel
    const double zen = qDegreesToRadians(45.0), az = qDegreesToRadians(135.0); // light from north-west
    const double cz = std::cos(zen), sz = std::sin(zen);
    QImage out(w, h, QImage::Format_ARGB32_Premultiplied);
    auto at = [&](int i, int j) { return e[qBound(0, j, h - 1) * w + qBound(0, i, w - 1)]; };
    for (int j = 0; j < h; ++j) {
        QRgb *o = reinterpret_cast<QRgb *>(out.scanLine(j));
        for (int i = 0; i < w; ++i) {
            const double a = at(i - 1, j - 1), b = at(i, j - 1), c = at(i + 1, j - 1);
            const double d = at(i - 1, j), f = at(i + 1, j);
            const double g = at(i - 1, j + 1), hh = at(i, j + 1), ii = at(i + 1, j + 1);
            const double dx = ((c + 2 * f + ii) - (a + 2 * d + g)) / (8 * px);
            const double dy = ((g + 2 * hh + ii) - (a + 2 * b + c)) / (8 * px);
            const double slope = std::atan(std::sqrt(dx * dx + dy * dy));
            const double aspect = std::atan2(dy, -dx);
            const double hs = cz * std::cos(slope) + sz * std::sin(slope) * std::cos(az - aspect);
            if (hs < cz) { // shadow
                const int al = qBound(0, int((cz - hs) * 255 * 0.9), 120);
                o[i] = qRgba(0, 0, 0, al);
            } else { // lit
                const int al = qBound(0, int((hs - cz) * 255 * 0.5), 40);
                o[i] = qRgba(al, al, al, al);
            }
        }
    }
    return out;
}

void MapView::requestShade(int z, int x, int y)
{
    const QString key = QStringLiteral("h/%1/%2/%3").arg(z).arg(x).arg(y);
    if (m_pending.contains(key)) return;
    const qint64 failedAt = m_failed.value(key, 0);
    if (failedAt && QDateTime::currentMSecsSinceEpoch() - failedAt < 60000) return;
    QString url = Services::onlineUrl(Services::Terrain, "SAILAUTO_TERRAIN_URL");
    url.replace(QStringLiteral("{z}"), QString::number(z)).replace(QStringLiteral("{x}"), QString::number(x))
        .replace(QStringLiteral("{y}"), QString::number(y));
    QNetworkRequest req{QUrl(url)};
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    QNetworkReply *r = m_net->get(req);
    r->setProperty("key", key);
    m_pending.insert(key);
    abortLater(r);
}

void MapView::addShade(VectorMap::Job &job, int z, int x0, int y0)
{
    if (!Services::allowOnline(Services::Terrain)) return;
    if (!m_shadeAsked) {
        m_shadeAsked = true;
        emit log(QStringLiteral("Karte: Hangschatten an, lade Geländedaten"));
    }
    const int dz = qBound(5, z - 3, 13); // ~20 m per height point at z16: smooth enough
    const int n = 1 << (z - dz);
    const int tx0 = x0 / n, ty0 = y0 / n, tx1 = (x0 + kGrid - 1) / n, ty1 = (y0 + kGrid - 1) / n;
    for (int ty = ty0; ty <= ty1; ++ty)
        for (int tx = tx0; tx <= tx1; ++tx) {
            const QString key = QStringLiteral("%1/%2/%3").arg(dz).arg(tx).arg(ty);
            const auto it = m_shade.constFind(key);
            if (it == m_shade.constEnd()) { requestShade(dz, tx, ty); continue; }
            job.shade.append(qMakePair(it.value(), QRectF((tx * n - x0) * kTile, (ty * n - y0) * kTile, kTile * n, kTile * n)));
        }
    job.shadeOpacity = m_night ? 0.6 : 1.0;
}

// Buildings as blocks: the footprint on the ground, walls straight up on the
// screen (the ground view is tilted, so "up" is screen-up), the height scaled
// like the ground at that spot. Far ones first, so near ones cover them.
void MapView::drawBuildings3d(QPainter &p, const QTransform &M, const QPointF &origin, int cz,
                              const QPointF &carWorld, const QRectF &clipDevice)
{
    QElapsedTimer took;
    took.start();
    const double toCz = std::pow(2.0, cz - VectorMap::kMaxDataZoom);
    const QPointF carCanvas = carWorld - origin;
    const QPointF car14 = carWorld / toCz;
    const double mppCz = 156543.03392 * std::cos(qDegreesToRadians(m_lat)) / std::pow(2.0, cz);
    const double radius14 = 350.0 / (mppCz * toCz); // ~350 m around the car
    // The list (and the guessed heights) only when the car moved ~1/12 of the
    // radius, the zoom changed or a second passed (new tiles come in then)
    if (m_bCacheCz != cz || !m_bCacheClock.isValid() || m_bCacheClock.elapsed() > 1000
        || QLineF(car14, m_bCacheCar).length() > radius14 / 12) {
        m_bCache = m_vm.buildingsNear(car14, radius14);
        m_bCacheCar = car14;
        m_bCacheCz = cz;
        m_bCacheClock.start();
        m_bCacheReal = 0;
        for (VectorMap::Building &b : m_bCache) {
            if (!b.guessed) { ++m_bCacheReal; continue; }
            // No height in OpenStreetMap: from the footprint (m2) - shed, house, block, hall -
            // and a little variety so a street does not look like one wall
            double a2 = 0;
            for (int i = 0; i < b.ring.size(); ++i) {
                const QPointF &p0 = b.ring[i], &p1 = b.ring[(i + 1) % b.ring.size()];
                a2 += p0.x() * p1.y() - p1.x() * p0.y();
            }
            const double m14 = mppCz * toCz;
            const double area = qAbs(a2) / 2.0 * m14 * m14;
            double h = area < 25 ? 3.0 : area < 70 ? 5.5 : area < 220 ? 8.0 : area < 900 ? 12.0 : 9.0; // big footprints: halls
            const uint seed = qHash(qRound(b.ring.first().x() * 100)) ^ qHash(qRound(b.ring.first().y() * 100));
            h *= 0.85 + (seed % 31) / 100.0; // 0.85 .. 1.15
            b.height = float(h);
        }
    }
    const QVector<VectorMap::Building> &list = m_bCache;
    if (list.isEmpty()) return;
    const int real = m_bCacheReal;
    struct Item { QPolygonF base, roof; double dist; float h; };
    QVector<Item> items;
    items.reserve(list.size());
    for (const VectorMap::Building &b : list) {
        if (b.ring.isEmpty()) continue;
        Item it;
        it.h = b.height;
        double cxs = 0, cys = 0;
        bool behind = false;
        // ground scale (device px per canvas px), once per building: how tall a metre is
        const QPointF c0 = b.ring.first() * toCz - origin;
        const QPointF d0 = M.map(c0);
        const double s = QLineF(d0, M.map(c0 + QPointF(1, 0))).length() * 0.5
                         + QLineF(d0, M.map(c0 + QPointF(0, 1))).length() * 0.5;
        // a bit taller than true: reads better in the flat tilt
        const double up = (b.height - b.minHeight) / mppCz * s * 1.1;
        const double lift = b.minHeight / mppCz * s * 1.1;
        it.base.reserve(b.ring.size());
        it.roof.reserve(b.ring.size());
        for (const QPointF &w14 : b.ring) {
            const QPointF cpt = w14 * toCz - origin; // canvas pixels
            const QPointF d = M.map(cpt);
            it.base << d - QPointF(0, lift);
            it.roof << d - QPointF(0, lift + up);
            cxs += cpt.x();
            cys += cpt.y();
            if (d.y() < clipDevice.top() - 50) behind = true;
        }
        if (behind) continue; // reaches past the horizon: skip rather than draw it wrongly
        const QRectF bb = it.roof.boundingRect().united(it.base.boundingRect());
        if (!bb.intersects(clipDevice)) continue;
        cxs /= b.ring.size();
        cys /= b.ring.size();
        it.dist = QLineF(QPointF(cxs, cys), carCanvas).length();
        items.append(it);
    }
    std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.dist > b.dist; });
    if (items.size() > 360) items.erase(items.begin(), items.end() - 360); // the nearest ones
    if (!m_3dLogged && list.size() >= 20) {
        m_3dLogged = true;
        emit log(QStringLiteral("Karte 3D: %1 Gebäude in der Nähe, %2 mit Höhe aus OpenStreetMap, %3 geschätzt (aus der Grundfläche)")
                     .arg(list.size()).arg(real).arg(list.size() - real));
    }
    static const bool dbg3d = !qgetenv("SAILAUTO_MAPTIME").isEmpty();
    if (dbg3d) qInfo("3d: %d buildings near, %d drawn", list.size(), items.size());
    // The route on the screen near the car: buildings in front of it become
    // see-through, and the line is drawn once more on top (faint, "x-ray")
    QVector<QPointF> routePts;
    QPolygonF routeCanvas;
    if (m_route.size() > 1) {
        const double reach = radius14 * toCz * 1.3; // canvas px
        for (const QPointF &ll : m_route) routeCanvas << worldPixel(ll.x(), ll.y(), cz) - origin;
        for (int i = 0; i + 1 < routeCanvas.size(); ++i) {
            const QPointF a = routeCanvas[i], b = routeCanvas[i + 1];
            if (QLineF(a, carCanvas).length() > reach && QLineF(b, carCanvas).length() > reach) continue;
            const int n = qBound(1, int(QLineF(a, b).length() / 6.0), 400);
            for (int k = 0; k <= n; ++k) routePts << M.map(a + (b - a) * (double(k) / n));
        }
    }
    auto covers = [&routePts](const Item &it) {
        if (routePts.isEmpty()) return false;
        const QRectF bb = it.roof.boundingRect().united(it.base.boundingRect());
        for (const QPointF &pt : routePts) {
            if (!bb.contains(pt)) continue;
            if (it.roof.containsPoint(pt, Qt::OddEvenFill)) return true;
            const int n = it.base.size();
            for (int i = 0; i < n; ++i) {
                const int j = (i + 1) % n;
                if (QPolygonF({it.base[i], it.base[j], it.roof[j], it.roof[i]}).containsPoint(pt, Qt::OddEvenFill)) return true;
            }
        }
        return false;
    };
    bool anyCovering = false;
    int seeCount = 0;
    const QColor wallA = m_night ? QColor(58, 64, 80) : QColor(196, 190, 181);
    const QColor wallB = m_night ? QColor(44, 49, 62) : QColor(172, 166, 158);
    const QColor roof = m_night ? QColor(76, 83, 101) : QColor(226, 222, 214);
    const QColor edge = m_night ? QColor(92, 100, 120) : QColor(160, 154, 146);
    p.save();
    p.setTransform(QTransform());
    p.setClipRect(clipDevice);
    // While the map turns the edges move anyway: no antialiasing then (about
    // half the drawing time on the CPU), crisp again when it stands still
    p.setRenderHint(QPainter::Antialiasing, qAbs(m_turnRate) < 3.0);
    for (const Item &it : items) {
        const bool see = covers(it);
        anyCovering = anyCovering || see;
        if (see) ++seeCount;
        p.setOpacity(see ? 0.35 : 1.0);
        // Walls: only the ones facing the viewer (outward side towards the
        // bottom of the screen); far ones first, near ones over them
        int n = it.base.size();
        if (n > 1 && it.base.first() == it.base.last()) --n; // closed ring: last point repeats the first
        double area2 = 0;
        for (int i = 0; i < n; ++i) {
            const QPointF &p0 = it.base[i], &p1 = it.base[(i + 1) % n];
            area2 += p0.x() * p1.y() - p1.x() * p0.y();
        }
        QVector<QPair<double, int>> walls;
        for (int i = 0; i < n; ++i) {
            const QPointF a = it.base[i], b = it.base[(i + 1) % n];
            const double dx = b.x() - a.x();
            const bool facing = area2 > 0 ? dx < 0 : dx > 0; // outward normal points down the screen
            if (facing) walls.append(qMakePair(a.y() + b.y(), i));
        }
        std::sort(walls.begin(), walls.end()); // smaller y = farther: first
        p.setPen(QPen(edge, 1));
        for (const QPair<double, int> &wv : walls) {
            const int i = wv.second, j = (i + 1) % n;
            const QPointF a = it.base[i], b = it.base[j];
            // light from the left: walls facing left a bit brighter
            p.setBrush(b.x() < a.x() ? wallA : wallB);
            p.drawPolygon(QPolygonF({a, b, it.roof[j], it.roof[i]}));
        }
        p.setBrush(roof);
        p.drawPolygon(it.roof);
    }
    p.setOpacity(1.0);
    static const bool dbgSee = !qgetenv("SAILAUTO_MAPTIME").isEmpty();
    if (dbgSee && seeCount) qInfo("3d: %d see-through over the route", seeCount);
    if (anyCovering && routeCanvas.size() > 1) { // the route through the buildings, faint
        p.setTransform(M);
        p.setPen(QPen(QColor(30, 120, 230, 120), 10, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(routeCanvas);
    }
    p.restore();
    if (dbg3d) qInfo("3d: %d drawn in %lld ms", items.size(), took.elapsed());
}

bool MapView::nightReady() const
{
    if (!vectorMode() || m_canvas.isNull()) return true;
    return m_canvasNight == m_night;
}

void MapView::setTileUrl(const QString &url)
{
    if (url.trimmed().isEmpty() || url == m_url) return;
    m_url = url.trimmed();
    m_customUrl = !m_url.startsWith(QLatin1String("http://127.0.0.1:8553/"));
    m_online = false;
    m_tiles.clear();
    m_failed.clear();
    m_canvasDirty = true;
}

void MapView::setNight(bool night)
{
    if (night == m_night) return;
    m_night = night;
    m_vm.setNight(night);
    m_tiles.clear(); // day/night tiles differ
    m_failed.clear();
    m_canvasDirty = true;
}

void MapView::setGyro(double zRadPerSec)
{
    const double dt = m_gyroClock.isValid() ? qMin<qint64>(m_gyroClock.elapsed(), 300) / 1000.0 : 0;
    m_gyroClock.start();
    m_gyroAge.start();
    if (!m_gyroLogged) {
        m_gyroLogged = true;
        emit log(QStringLiteral("Karte: Gyroskop des Autos liefert Daten"));
    }
    if (speedNow() < 1.0) { m_gyroRate = 0; return; } // standing: ignore drift
    const double raw = qRadiansToDegrees(zRadPerSec);   // counter-clockwise positive (z up)
    m_rawSinceFix += raw * dt;
    m_gyroRate = -raw * m_gyroSign;                    // clockwise = compass direction
    m_gyroSinceFix += m_gyroRate * dt;
    if (m_dr) m_drBearing += m_gyroRate * dt;          // tunnel without route: follow the curve
}

void MapView::setRoute(const QVector<QPointF> &latlon)
{
    m_route = latlon;
    m_route20.clear();
    for (const QPointF &ll : latlon) m_route20 << worldPixel(ll.x(), ll.y(), 20);
    m_drSeg = 0;
}

double MapView::speedNow() const
{
    // wheel speed while fresh, else the last GPS speed
    if (m_carSpeed >= 0 && m_carSpeedAge.isValid() && m_carSpeedAge.elapsed() < 3000) return m_carSpeed;
    return m_speed;
}

void MapView::latLonOf(const QPointF &w, double *lat, double *lon)
{
    const double n = kTile * std::pow(2.0, 20);
    *lon = w.x() / n * 360.0 - 180.0;
    *lat = qRadiansToDegrees(std::atan(std::sinh(M_PI * (1 - 2 * w.y() / n))));
}

QPointF MapView::currentCorrection() const
{
    if (!m_corrClock.isValid() || m_corr.isNull()) return QPointF();
    const double t = m_corrClock.elapsed() / 1000.0;
    return t > 2.0 ? QPointF() : m_corr * std::exp(-t / 0.35);
}

QPointF MapView::estimate20(double *bearing)
{
    const QPointF fix = worldPixel(m_lat, m_lon, 20);
    const double mpp = 156543.03392 * std::cos(qDegreesToRadians(m_lat)) / std::pow(2.0, 20); // m per px
    const double ageS = m_fixAge.isValid() ? m_fixAge.elapsed() / 1000.0 : 0;
    *bearing = m_bearing;
    if (ageS <= 2.0 || speedNow() < 1.0 || ageS > 600) {
        // normal: the last fix moved on a little (smooth between fixes); with the
        // gyroscope the heading follows a turn at once, the position along the arc
        m_dr = false;
        const double turn = gyroFresh() ? qBound(-120.0, m_gyroSinceFix, 120.0)
                                        : qBound(-60.0, m_yawRate * qMin(ageS, 1.5), 60.0); // GPS turn rate
        *bearing = m_bearing + turn;
        const double mid = qDegreesToRadians(m_bearing + turn / 2);
        const double d = speedNow() * qMin(ageS, 2.0) / mpp;
        return fix + QPointF(std::sin(mid) * d, -std::cos(mid) * d);
    }
    // No GPS for > 2 s while driving (tunnel): keep going
    if (!m_dr) {
        m_dr = true;
        const double d = speedNow() * 2.0 / mpp;
        m_drPos = fix + QPointF(std::sin(qDegreesToRadians(m_bearing)) * d, -std::cos(qDegreesToRadians(m_bearing)) * d);
        m_drBearing = m_bearing;
        m_drClock.start();
        // short gaps come often (the car repeats an old fix): log at most once a minute
        if (!m_drLogClock.isValid() || m_drLogClock.elapsed() > 60000) {
            m_drLogClock.start();
            m_drLogged = true;
            emit log(QStringLiteral("Karte: kein GPS, schätze die Position (Tempo %1 km/h)").arg(int(speedNow() * 3.6)));
        }
    }
    double step = speedNow() * m_drClock.restart() / 1000.0 / mpp;
    // Along the route if we are on it (within ~40 m), else straight on
    if (m_route20.size() > 1) {
        int best = -1;
        double bestD = 1e18;
        QPointF bestP;
        const int from = qMax(0, m_drSeg - 3);
        for (int i = from; i + 1 < m_route20.size() && i < from + 400; ++i) {
            const QPointF a = m_route20[i], b = m_route20[i + 1];
            const QPointF ab = b - a;
            const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
            const double t = len2 > 0 ? qBound(0.0, QPointF::dotProduct(m_drPos - a, ab) / len2, 1.0) : 0;
            const QPointF q = a + ab * t;
            const double d = QLineF(q, m_drPos).length();
            if (d < bestD) { bestD = d; best = i; bestP = q; }
        }
        if (best >= 0 && bestD * mpp < 40) {
            QPointF pos = bestP;
            int i = best;
            while (step > 0 && i + 1 < m_route20.size()) {
                const double rest = QLineF(pos, m_route20[i + 1]).length();
                if (rest >= step) {
                    pos += (m_route20[i + 1] - pos) * (step / qMax(1e-9, rest));
                    step = 0;
                } else {
                    step -= rest;
                    pos = m_route20[i + 1];
                    ++i;
                }
            }
            m_drSeg = i;
            const QPointF dir = m_route20[qMin(i + 1, m_route20.size() - 1)] - m_route20[i];
            if (dir.manhattanLength() > 0) m_drBearing = qRadiansToDegrees(qAtan2(dir.x(), -dir.y()));
            m_drPos = pos;
            *bearing = m_drBearing;
            return m_drPos;
        }
    }
    m_drPos += QPointF(std::sin(qDegreesToRadians(m_drBearing)) * step, -std::cos(qDegreesToRadians(m_drBearing)) * step);
    *bearing = m_drBearing;
    return m_drPos;
}

bool MapView::estimate(double *lat, double *lon, double *bearing, double *speed)
{
    if (!m_haveFix) return false;
    const QPointF p = estimate20(bearing);
    latLonOf(p, lat, lon);
    *speed = speedNow();
    return m_dr;
}

void MapView::updateFix(double lat, double lon, double bearing, double speed)
{
    // Some cars repeat the last fix without GPS: same spot while the wheels
    // turn = no news, keep estimating.
    if (m_haveFix && speedNow() > 4 && QLineF(worldPixel(m_lat, m_lon, 20), worldPixel(lat, lon, 20)).length() < 6)
        return;
    if (m_dr && m_drLogged) {
        m_drLogged = false;
        emit log(QStringLiteral("Karte: GPS wieder da"));
    }
    m_dr = false;
    if (m_haveFix && bearing < 0) {
        // No bearing from the car: from the movement since the last fix.
        const QPointF a = worldPixel(m_lat, m_lon, 20), b = worldPixel(lat, lon, 20);
        if (QLineF(a, b).length() > 20) // > ~2 m at z20
            bearing = qRadiansToDegrees(qAtan2(b.x() - a.x(), -(b.y() - a.y())));
    }
    if (!m_haveFix) m_shownBearing = bearing >= 0 ? bearing : 0;
    // Where the map showed the car just now: the jump to the new fix is spread over ~0.5 s
    QPointF shownBefore;
    const bool blend = m_haveFix && !m_dr;
    if (blend) {
        double b0;
        shownBefore = estimate20(&b0) + currentCorrection();
    }
    // Turn rate from the GPS bearings: keeps a curve turning between fixes
    if (m_haveFix && bearing >= 0 && m_fixAge.isValid() && speed > 3 && !gyroFresh()) {
        const double dt = m_fixAge.elapsed() / 1000.0;
        if (dt > 0.3 && dt < 3.0) {
            const double rate = qBound(-45.0, std::remainder(bearing - m_bearing, 360.0) / dt, 45.0);
            m_yawRate = 0.5 * m_yawRate + 0.5 * rate;
        } else {
            m_yawRate = 0;
        }
    } else if (speed >= 0 && speed <= 3) {
        m_yawRate = 0;
    }
    m_prevLat = m_lat;
    m_prevLon = m_lon;
    m_lat = lat;
    m_lon = lon;
    // Learn the gyroscope's sign: heading change by GPS vs. turn integrated by the gyro
    if (gyroFresh() && bearing >= 0 && m_speed > 5 && (speed < 0 || speed > 5)) {
        const double dGps = std::remainder(bearing - m_bearing, 360.0);
        if (qAbs(dGps) > 4 && qAbs(m_rawSinceFix) > 2) {
            // standard (z up, counter-clockwise positive): heading change = -raw
            m_signVotes += dGps * -m_rawSinceFix > 0 ? 1 : -1;
            m_signVotes = qBound(-20, m_signVotes, 20);
            const int sign = m_signVotes <= -6 ? -1 : m_signVotes >= 6 ? 1 : m_gyroSign;
            if (sign != m_gyroSign) {
                m_gyroSign = sign;
                emit log(QStringLiteral("Karte: Gyroskop-Richtung umgedreht (gelernt)"));
            }
        }
    }
    m_gyroSinceFix = 0;
    m_rawSinceFix = 0;
    if (bearing >= 0 && (speed < 0 || speed > 1.0)) m_bearing = bearing; // keep heading when standing
    m_speed = speed < 0 ? 0 : speed;
    m_fixAge.start();
    if (!m_haveFix) emit log(QStringLiteral("Karte: erste Auto-Position"));
    m_haveFix = true;
    if (blend) {
        const QPointF d = shownBefore - worldPixel(m_lat, m_lon, 20);
        const double mpp = 156543.03392 * std::cos(qDegreesToRadians(m_lat)) / std::pow(2.0, 20);
        if (QLineF(QPointF(), d).length() * mpp < 40) { // small: glide; big (new fix far off): jump
            m_corr = d;
            m_corrClock.start();
        } else {
            m_corr = QPointF();
        }
    }
    updateZoom(false);
}

double MapView::targetZoom() const
{
    // Continuous zoom by speed: slow = close, fast = far, shifted by the view
    // range setting. Up to 80 km/h gently (17.6 standing, 16.9 at 50, 16.5 at
    // 80); above that (Autobahn, Schnellstraße) clearly further out, so the
    // next exit / bend shows earlier: 15.9 at 100, 15.0 at 130, 14.5 from
    // about 146 km/h. A jam on the Autobahn stays close (slow).
    // 14 is the level the tiles carry (also those kept along the route).
    const double kmh = speedNow() * 3.6;
    double z = 17.6 - qMin(kmh, 80.0) * 0.014;
    if (kmh > 80) z -= (kmh - 80) * 0.03;
    return qMax(13.0, qBound(14.5, z, 17.6) - m_range);
}

void MapView::updateZoom(bool force)
{
    // The canvas is drawn at a whole zoom level; the rest is scaling.
    // Hysteresis around the level boundaries avoids redrawing back and forth.
    if (force) m_zoomF = targetZoom();
    const int z = int(std::floor(m_zoomF));
    if (force || m_zoomF > m_zoom + 1.12 || m_zoomF < m_zoom - 0.12) {
        if (z != m_zoom) {
            m_zoom = z;
            m_canvasDirty = true;
        }
    }
}

QPointF MapView::worldPixel(double lat, double lon, int z) const
{
    const double n = kTile * std::pow(2.0, z);
    const double x = (lon + 180.0) / 360.0 * n;
    const double s = std::sin(qDegreesToRadians(qBound(-85.0, lat, 85.0)));
    const double y = (0.5 - std::log((1 + s) / (1 - s)) / (4 * M_PI)) * n;
    return QPointF(x, y);
}

QString MapView::tileKey(int z, int x, int y) const
{
    return QStringLiteral("%1/%2/%3").arg(z).arg(x).arg(y);
}

void MapView::requestVector(int z, int x, int y)
{
    const QString key = QStringLiteral("v/%1/%2/%3").arg(z).arg(x).arg(y);
    if (m_vm.has(z, x, y) || m_pending.contains(key) || m_pending.size() >= 8) return;
    // Kept on the phone (loaded before along a route): works without internet
    {
        QFile f(storePath(z, x, y));
        if (f.open(QIODevice::ReadOnly)) {
            QSharedPointer<VectorTile> tile(new VectorTile);
            const QByteArray data = f.readAll();
            if (data.isEmpty() || tile->parse(data)) {
                m_vm.insert(z, x, y, tile);
                m_vm.prune(z, x, y, 3);
                m_canvasDirty = true;
                if (m_vtOk++ == 0) emit log(QStringLiteral("Karte: Vektorkacheln aus dem Speicher am Telefon"));
                return;
            }
        }
    }
    const qint64 failedAt = m_failed.value(key, 0);
    if (failedAt && QDateTime::currentMSecsSinceEpoch() - failedAt < 30000) return;
    QString url = QString::fromLocal8Bit(qgetenv("SAILAUTO_VT_URL"));
    if (url.isEmpty()) {
        if (m_vtSource == 1 && m_vtOnline.isEmpty()) { fetchTileJson(); return; }
        url = m_vtSource == 1 ? m_vtOnline : QStringLiteral("http://127.0.0.1:8553/v1/mbgl/tile?z={z}&x={x}&y={y}");
    }
    url.replace(QStringLiteral("{z}"), QString::number(z)).replace(QStringLiteral("{x}"), QString::number(x))
        .replace(QStringLiteral("{y}"), QString::number(y));
    QNetworkRequest req{QUrl(url)};
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    QNetworkReply *r = m_net->get(req);
    r->setProperty("key", key);
    m_pending.insert(key);
    abortLater(r);
}

// No answer within 15 s: give up (frees the slot, retried later)
void MapView::abortLater(QNetworkReply *r)
{
    QTimer::singleShot(15000, r, [r]() {
        if (r->isRunning()) r->abort();
    });
}

QString MapView::storePath(int z, int x, int y)
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/vt/%1/%2/%3.pbf").arg(z).arg(x).arg(y);
}

void MapView::saveTile(int z, int x, int y, const QByteArray &data)
{
    const QString path = storePath(z, x, y);
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

void MapView::prefetchRoute(const QVector<QPointF> &latlon)
{
    // Tiles along the route (zoom 14 = all detail), plus the neighbour when
    // the route runs near a tile edge: kept on the phone for dead spots.
    m_prefetch.clear();
    if (!m_prefetchOn || latlon.size() < 2) return;
    const int z = VectorMap::kMaxDataZoom;
    QSet<QString> seen;
    auto add = [&](int x, int y) {
        const QString k = QStringLiteral("%1/%2").arg(x).arg(y);
        if (seen.contains(k)) return;
        seen.insert(k);
        const QString f = storePath(z, x, y);
        if (!QFile::exists(f)) m_prefetch.append(QPoint(x, y));
        else { // used again: keeps it 3 more months
            ::utime(QFile::encodeName(f).constData(), nullptr); // "now" (Qt 5.6 has no setFileTime)
        }
    };
    for (int i = 0; i + 1 < latlon.size(); ++i) {
        const QPointF a = worldPixel(latlon[i].x(), latlon[i].y(), z) / kTile;
        const QPointF b = worldPixel(latlon[i + 1].x(), latlon[i + 1].y(), z) / kTile;
        const int steps = qMax(1, int(QLineF(a, b).length() / 0.2));
        for (int s = 0; s <= steps; ++s) {
            const QPointF t = a + (b - a) * (double(s) / steps);
            const int tx = int(std::floor(t.x())), ty = int(std::floor(t.y()));
            add(tx, ty);
            const double fx = t.x() - tx, fy = t.y() - ty;
            if (fx < 0.25) add(tx - 1, ty);
            if (fx > 0.75) add(tx + 1, ty);
            if (fy < 0.25) add(tx, ty - 1);
            if (fy > 0.75) add(tx, ty + 1);
        }
    }
    m_prefetchDone = 0;
    if (m_vtSource == 1) // online map only; OSM Scout Server has everything on the phone
        emit log(QStringLiteral("Karte: %1 von %2 Kacheln entlang der Route fehlen am Telefon").arg(m_prefetch.size()).arg(seen.size()));
    startPrefetch();
}

void MapView::startPrefetch()
{
    // Only for the online source (OSM Scout Server has all offline anyway)
    if (m_prefetch.isEmpty() || m_vtSource != 1 || m_vtOnline.isEmpty()) return;
    if (!m_prefetchNet) m_prefetchNet = new QNetworkAccessManager(this);
    while (m_prefetchRunning < 2 && !m_prefetch.isEmpty()) {
        const QPoint t = m_prefetch.takeFirst();
        QString url = m_vtOnline;
        url.replace(QStringLiteral("{z}"), QString::number(VectorMap::kMaxDataZoom)).replace(QStringLiteral("{x}"), QString::number(t.x()))
            .replace(QStringLiteral("{y}"), QString::number(t.y()));
        QNetworkRequest req{QUrl(url)};
        req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
        ++m_prefetchRunning;
        QNetworkReply *r = m_prefetchNet->get(req);
        abortLater(r);
        connect(r, &QNetworkReply::finished, this, [this, r, t]() {
            r->deleteLater();
            --m_prefetchRunning;
            if (r->error() == QNetworkReply::NoError) {
                saveTile(VectorMap::kMaxDataZoom, t.x(), t.y(), r->readAll());
                ++m_prefetchDone;
            } else {
                m_prefetch.clear(); // offline or refused: stop, try with the next route
            }
            if (m_prefetch.isEmpty() && m_prefetchRunning == 0) {
                emit log(QStringLiteral("Karte: %1 Kacheln für die Route gespeichert").arg(m_prefetchDone));
                trimStore();
            }
            startPrefetch();
        });
    }
}

void MapView::trimStore()
{
    // Tiles not used for 3 months go; younger ones stay (only above 1.5 GB the
    // oldest go first, so the phone never fills up)
    struct F { QString path; qint64 size; QDateTime t; };
    QVector<F> files;
    qint64 total = 0;
    QDirIterator it(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/vt"), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        files.append({fi.filePath(), fi.size(), fi.lastModified()});
        total += fi.size();
    }
    const QDateTime old = QDateTime::currentDateTime().addDays(-90);
    int removed = 0;
    for (const F &f : files)
        if (f.t < old && QFile::remove(f.path)) { total -= f.size; ++removed; }
    const qint64 limit = 1536LL * 1024 * 1024;
    if (total > limit) {
        std::sort(files.begin(), files.end(), [](const F &a, const F &b) { return a.t < b.t; });
        for (const F &f : files) {
            if (total <= limit * 3 / 4) break;
            if (f.t < old) continue; // gone already
            if (QFile::remove(f.path)) { total -= f.size; ++removed; }
        }
    }
    if (removed) emit log(QStringLiteral("Karte: %1 alte Kacheln gelöscht, %2 MB am Telefon").arg(removed).arg(total / 1048576));
}

void MapView::fetchTileJson()
{
    // OpenFreeMap: free OpenMapTiles vector tiles, no key. The tile URL holds a
    // version, so it comes from the TileJSON.
    if (m_tilejsonBusy) return;
    m_tilejsonBusy = true;
    if (!m_placesNet) m_placesNet = new QNetworkAccessManager(this);
    const QString tj = Services::onlineUrl(Services::Map, "SAILAUTO_TILEJSON_URL");
    QNetworkRequest req{QUrl(tj)};
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    QNetworkReply *r = m_placesNet->get(req);
    abortLater(r); // else m_tilejsonBusy stays set and the online map never comes
    connect(r, &QNetworkReply::finished, this, [this, r]() {
        r->deleteLater();
        m_tilejsonBusy = false;
        const QJsonArray tiles = QJsonDocument::fromJson(r->readAll()).object().value(QStringLiteral("tiles")).toArray();
        if (r->error() != QNetworkReply::NoError || tiles.isEmpty()) {
            const QString saved = QSettings().value(QStringLiteral("map/vtTemplate")).toString();
            if (!saved.isEmpty()) { // offline: the last known address, kept tiles come from the phone
                m_vtOnline = saved;
                m_canvasDirty = true;
                emit log(QStringLiteral("Karte: offline, nutze gespeicherte Vektorkacheln"));
                return;
            }
            m_vtSource = 2; // no vector tiles at all: raster tiles from openstreetmap.org
            m_online = true;
            m_canvasDirty = true;
            emit log(QStringLiteral("Karte: keine Vektorkarte erreichbar (%1), nutze Bildkacheln")
                         .arg(r->error() != QNetworkReply::NoError ? Services::errorText(r) : QStringLiteral("TileJSON leer")));
            return;
        }
        m_vtOnline = tiles.first().toString();
        QSettings().setValue(QStringLiteral("map/vtTemplate"), m_vtOnline);
        m_canvasDirty = true;
        startPrefetch();
        emit log(QStringLiteral("Karte: Online-Vektorkarte (OpenFreeMap)"));
    });
}

void MapView::onVectorReply(QNetworkReply *reply, const QString &key)
{
    const QStringList k = key.split(QLatin1Char('/'));
    const int z = k.value(1).toInt(), x = k.value(2).toInt(), y = k.value(3).toInt();
    const QByteArray data = reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray();
    QSharedPointer<VectorTile> tile(new VectorTile);
    const bool ok = reply->error() == QNetworkReply::NoError && (data.isEmpty() || tile->parse(data));
    if (ok) {
        // empty answer = empty tile (sea, outside the map)
        if (m_vtSource == 1) saveTile(z, x, y, data);
        m_vm.insert(z, x, y, tile);
        ++m_vtNetOk;
        m_vtRefused = 0;
        if (m_vtOk++ == 0) emit log(QStringLiteral("Karte: Vektorkacheln kommen an (%1)")
                                        .arg(m_vtSource == 1 ? QStringLiteral("OpenFreeMap") : QStringLiteral("OSM Scout Server")));
        m_lastError.clear();
        m_vm.prune(z, x, y, 3);
        m_canvasDirty = true;
        return;
    }
    m_failed.insert(key, QDateTime::currentMSecsSinceEpoch());
    const QString err = reply->error() != QNetworkReply::NoError ? Services::errorText(reply) : QStringLiteral("unlesbare Kachel");
    // OSM Scout Server missing or without vector maps: go online
    // (tiles from the phone's store do not count: they said nothing about the server)
    const auto e = reply->error();
    const bool gone = e == QNetworkReply::ConnectionRefusedError || e == QNetworkReply::HostNotFoundError
                      || e == QNetworkReply::RemoteHostClosedError;
    m_vtRefused = gone ? m_vtRefused + 1 : 0;
    const bool never = m_vtNetOk == 0 && ++m_vtFails >= 2;
    const bool quit = m_vtRefused >= 4; // worked before, now not running any more
    if (m_vtSource == 0 && (never || quit) && m_srcMode != 1 && qgetenv("SAILAUTO_VT_URL").isEmpty()) {
        m_vtSource = 1;
        m_failed.clear();
        m_vtRefused = 0;
        emit log(QStringLiteral("Karte: OSM Scout Server %1 (%2), nutze die Online-Karte")
                     .arg(quit ? QStringLiteral("läuft nicht mehr") : QStringLiteral("ohne Vektorkarte"), err));
        fetchTileJson();
        return;
    }
    if (err != m_lastError) {
        m_lastError = err;
        emit log(QStringLiteral("Karte: Vektorkachel nicht geladen (%1)").arg(err));
    }
}

void MapView::request(int z, int x, int y)
{
    const QString key = tileKey(z, x, y);
    if (m_tiles.contains(key) || m_pending.contains(key) || m_pending.size() >= (m_online ? 10 : kMaxPending)) return;
    const qint64 failedAt = m_failed.value(key, 0);
    if (failedAt && QDateTime::currentMSecsSinceEpoch() - failedAt < 30000) return;
    QString url = tileTemplate();
    url.replace(QStringLiteral("{z}"), QString::number(z)).replace(QStringLiteral("{x}"), QString::number(x))
        .replace(QStringLiteral("{y}"), QString::number(y))
        .replace(QStringLiteral("{daylight}"), m_night ? QStringLiteral("0") : QStringLiteral("1"));
    QNetworkRequest req{QUrl(url)};
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
    // openstreetmap.org tile policy: identify the app, use the cache.
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display; github.com/Roterfux/harbour-sailauto)");
    QNetworkReply *r = m_net->get(req);
    r->setProperty("key", key);
    m_pending.insert(key);
    abortLater(r);
}

void MapView::onReply(QNetworkReply *reply)
{
    reply->deleteLater();
    const QString key = reply->property("key").toString();
    m_pending.remove(key);
    if (key.startsWith(QLatin1String("v/"))) {
        onVectorReply(reply, key);
        return;
    }
    if (key.startsWith(QLatin1String("h/"))) { // elevation for the hill shading
        QImage dem;
        if (reply->error() == QNetworkReply::NoError) dem.loadFromData(reply->readAll());
        const QStringList k = key.split(QLatin1Char('/'));
        if (dem.isNull()) {
            m_failed.insert(key, QDateTime::currentMSecsSinceEpoch());
            if (!m_shadeLogged) {
                m_shadeLogged = true;
                emit log(QStringLiteral("Karte: Geländedaten nicht geladen (%1)").arg(Services::errorText(reply)));
            }
            return;
        }
        if (m_shade.size() > 48) m_shade.clear(); // a few tiles around the car are enough
        m_shade.insert(key.mid(2), hillshade(dem, k.value(1).toInt(), k.value(3).toInt()));
        static const QString dumpDir = QString::fromLocal8Bit(qgetenv("SAILAUTO_SHADEDUMP")); // tests
        if (!dumpDir.isEmpty()) m_shade.value(key.mid(2)).save(dumpDir + QLatin1Char('/') + k.mid(1).join(QLatin1Char('_')) + QStringLiteral(".png"));
        m_canvasDirty = true;
        return;
    }
    QImage img;
    if (reply->error() == QNetworkReply::NoError) img.loadFromData(reply->readAll());
    if (img.isNull() && m_online && reply->url().host() == QLatin1String("127.0.0.1")) return; // late offline replies
    if (img.isNull()) {
        // OSM Scout Server not running at all: switch to online tiles once.
        const auto e = reply->error();
        if (!m_online && !m_customUrl && m_srcMode != 1
            && (e == QNetworkReply::ConnectionRefusedError || e == QNetworkReply::HostNotFoundError
                || e == QNetworkReply::TimeoutError || e == QNetworkReply::RemoteHostClosedError)) {
            m_online = true;
            m_failed.clear();
            m_canvasDirty = true;
            emit log(QStringLiteral("Karte: OSM Scout Server nicht erreichbar, nutze Online-Karte (openstreetmap.org)"));
            return;
        }
        m_failed.insert(key, QDateTime::currentMSecsSinceEpoch());
        const QString err = reply->error() != QNetworkReply::NoError ? Services::errorText(reply) : QStringLiteral("kein Bild");
        if (err != m_lastError) {
            m_lastError = err;
            emit log(m_online ? QStringLiteral("Karte: Online-Kachel nicht geladen (%1). Internet da?").arg(err)
                              : QStringLiteral("Karte: Kachel nicht geladen (%1). Läuft OSM Scout Server mit Karten?").arg(err));
        }
        return;
    }
    if (img.width() != kTile) img = img.scaled(kTile, kTile, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (m_okCount++ == 0) emit log(QStringLiteral("Karte: Kacheln kommen an"));
    m_lastError.clear();
    m_tiles.insert(key, img.convertToFormat(QImage::Format_RGB32));
    if (m_tiles.size() > 300) {
        // limit (~256 KB per tile): drop other zoom levels first, then the tiles
        // farthest from the view (a long drive at one zoom level would grow forever)
        for (auto it = m_tiles.begin(); it != m_tiles.end() && m_tiles.size() > 200;) {
            if (!it.key().startsWith(QString::number(m_zoom) + QLatin1Char('/'))) it = m_tiles.erase(it);
            else ++it;
        }
        if (m_tiles.size() > 200) {
            const QPointF c = worldPixel(m_lat, m_lon, m_zoom) / kTile;
            QVector<QPair<double, QString>> byDist;
            byDist.reserve(m_tiles.size());
            for (auto it = m_tiles.constBegin(); it != m_tiles.constEnd(); ++it) {
                const QStringList k = it.key().split(QLatin1Char('/'));
                const double dx = k.value(1).toInt() + 0.5 - c.x(), dy = k.value(2).toInt() + 0.5 - c.y();
                byDist.append(qMakePair(dx * dx + dy * dy, it.key()));
            }
            std::sort(byDist.begin(), byDist.end(), [](const QPair<double, QString> &a, const QPair<double, QString> &b) { return a.first > b.first; });
            for (int i = 0; i < byDist.size() && m_tiles.size() > 200; ++i) m_tiles.remove(byDist[i].second);
        }
    }
    m_canvasDirty = true;
}

void MapView::rebuildCanvas(int z, int cx, int cy)
{
    const int x0 = cx - kGrid / 2, y0 = cy - kGrid / 2;
    if (vectorMode()) {
        // Drawn in a worker thread (a city tile takes a while on the phone);
        // the old canvas stays on screen meanwhile.
        if (m_canvasBusy) {
            // Watchdog: a drawing that never finishes would freeze the map for good
            if (m_canvasBusyClock.isValid() && m_canvasBusyClock.elapsed() > 10000) {
                emit log(QStringLiteral("Karte: Zeichnen hängt seit 10 s, neu"));
                ++m_canvasGen;
                m_canvasBusy = false;
            } else {
                return;
            }
        }
        QVector<QVector<int>> missing;
        VectorMap::Job job = m_vm.prepare(z, x0, y0, kGrid, &missing);
        if (m_hillshade) addShade(job, z, x0, y0);
        const int dz = qMin(z, int(VectorMap::kMaxDataZoom));
        const double cxD = (cx + 0.5) / double(1 << (z - dz)), cyD = (cy + 0.5) / double(1 << (z - dz));
        std::sort(missing.begin(), missing.end(), [&](const QVector<int> &a, const QVector<int> &b) {
            return qAbs(a[1] + 0.5 - cxD) + qAbs(a[2] + 0.5 - cyD) < qAbs(b[1] + 0.5 - cxD) + qAbs(b[2] + 0.5 - cyD);
        });
        for (const QVector<int> &m : missing) {
            requestVector(m[0], m[1], m[2]);
            // Coarser level missing: the finer tiles kept on the phone stand in
            if (m[0] < VectorMap::kMaxDataZoom)
                for (int j = 0; j < 2; ++j)
                    for (int i = 0; i < 2; ++i)
                        if (QFile::exists(storePath(m[0] + 1, m[1] * 2 + i, m[2] * 2 + j)))
                            requestVector(m[0] + 1, m[1] * 2 + i, m[2] * 2 + j);
        }
        m_missing = missing;
        m_missingClock.start();
        if (job.srcs.isEmpty() && !m_canvas.isNull() && m_canvasZ == z) { m_canvasDirty = false; return; }
        m_canvasBusy = true;
        m_canvasBusyClock.start();
        m_canvasDirty = false;
        const int gen = m_canvasGen;
        struct Out { QImage img; VectorMap::Labels labels; VectorMap::Job job; qint64 ms; };
        auto *watcher = new QFutureWatcher<Out>(this);
        connect(watcher, &QFutureWatcher<Out>::finished, this, [this, watcher, gen]() {
            const Out o = watcher->result();
            watcher->deleteLater();
            if (gen != m_canvasGen) return; // given up on (watchdog)
            m_canvasBusy = false;
            if (o.img.isNull()) { // no memory for the picture?
                emit log(QStringLiteral("Karte: Kartenbild leer (Speicher?), neu"));
                m_canvasDirty = true;
                return;
            }
            if (o.job.night != m_night || o.job.minimal != m_vm.minimal()) { m_canvasDirty = true; return; }
            m_canvas = o.img;
            m_canvasNight = o.job.night;
            m_vm.setLabels(o.labels);
            m_canvasZ = o.job.z;
            m_canvasX = o.job.cx0;
            m_canvasY = o.job.cy0;
            static const bool dbg = !qgetenv("SAILAUTO_MAPTIME").isEmpty();
            if (dbg) qInfo("canvas %lld ms", o.ms);
        });
        watcher->setFuture(QtConcurrent::run([job]() {
            QElapsedTimer tm;
            tm.start();
            Out o;
            o.job = job;
            // 1.5x the pixels: the tilted view enlarges the near part, this keeps it sharp
            const int px = int(kGrid * kTile * kVectorScale);
            o.img = QImage(px, px, QImage::Format_RGB32);
            o.img.fill(VectorMap::backgroundFor(job.night));
            QPainter vp(&o.img);
            vp.scale(kVectorScale, kVectorScale);
            o.labels = VectorMap::draw(vp, job);
            vp.end();
            o.job.srcs.clear();
            o.ms = tm.elapsed();
            return o;
        }));
        return;
    }
    if (m_canvas.size() != QSize(kGrid * kTile, kGrid * kTile)) m_canvas = QImage(kGrid * kTile, kGrid * kTile, QImage::Format_RGB32);
    m_canvas.fill(m_night ? QColor(30, 34, 44) : QColor(225, 222, 214));
    QPainter p(&m_canvas);
    const int n = 1 << z;
    // Nearest tiles first (the server renders in order)
    QVector<QPoint> order;
    for (int dy = 0; dy < kGrid; ++dy)
        for (int dx = 0; dx < kGrid; ++dx) order.append(QPoint(dx, dy));
    std::sort(order.begin(), order.end(), [](const QPoint &a, const QPoint &b) {
        return qAbs(a.x() - kGrid / 2) + qAbs(a.y() - kGrid / 2) < qAbs(b.x() - kGrid / 2) + qAbs(b.y() - kGrid / 2);
    });
    for (const QPoint &o : order) {
        const int tx = ((x0 + o.x()) % n + n) % n, ty = y0 + o.y();
        if (ty < 0 || ty >= n) continue;
        const QString key = tileKey(z, tx, ty);
        auto it = m_tiles.constFind(key);
        if (it != m_tiles.constEnd()) {
            p.drawImage(o.x() * kTile, o.y() * kTile, *it);
        } else {
            request(z, tx, ty);
            // Meanwhile: the matching quarter of the coarser tile, enlarged (no holes)
            auto parent = m_tiles.constFind(tileKey(z - 1, tx / 2, ty / 2));
            if (parent != m_tiles.constEnd())
                p.drawImage(QRect(o.x() * kTile, o.y() * kTile, kTile, kTile), *parent,
                            QRect((tx % 2) * kTile / 2, (ty % 2) * kTile / 2, kTile / 2, kTile / 2));
        }
    }
    m_canvasZ = z;
    m_canvasX = x0;
    m_canvasY = y0;
    m_canvasDirty = false;
}

void MapView::renderLayer(QPainter &p, const QSize &size)
{
    // p: the layer image (software) or straight the screen (OpenGL, already
    // moved to the map area); every absolute transform is put on top of base.
    const QTransform base = p.transform();
    const QColor sky = m_night ? QColor(14, 18, 28) : QColor(150, 185, 215);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setRenderHint(QPainter::Antialiasing);
    const double w = size.width(), h = size.height();
    m_viewW = w;
    const double horizon = h * 0.03;
    QLinearGradient g(0, 0, 0, horizon);
    g.setColorAt(0, sky.darker(130));
    g.setColorAt(1, sky);
    p.fillRect(QRectF(0, 0, w, horizon + 1), g);
    p.fillRect(QRectF(0, horizon, w, h - horizon), vectorMode() ? m_vm.background() : m_night ? QColor(30, 34, 44) : QColor(225, 222, 214));

    if (!m_haveFix) {
        p.setPen(m_night ? Qt::white : Qt::black);
        QFont f = p.font();
        f.setPixelSize(qMax(14, int(h / 16)));
        f.setBold(true);
        p.setFont(f);
        p.drawText(QRectF(0, 0, w, h), Qt::AlignCenter, QStringLiteral("Warte auf Position (Auto oder Telefon-GPS)"));
        return;
    }
    // Zoom glides towards the speed's zoom (about 2 s)
    // zoom in (slowing down) twice as fast as out
    const double tz = targetZoom();
    m_zoomF += (tz - m_zoomF) * (tz > m_zoomF ? 0.06 : 0.03);
    updateZoom(false);
    const int z = m_zoom;
    // Estimated position: last fix moved on; in a tunnel along the route
    double heading = m_bearing;
    QPointF car = (estimate20(&heading) + currentCorrection()) / std::pow(2.0, 20 - z);
    // Smooth turning of the map: eased by time (same feel at any frame rate)
    const double dt = m_frameClock.isValid() ? qBound(0.0, m_frameClock.restart() / 1000.0, 0.5) : (m_frameClock.start(), 0.033);
    double diff = std::remainder(heading - m_shownBearing, 360.0);
    const double step = diff * (1.0 - std::exp(-dt / 0.22));
    m_shownBearing += step;
    if (dt > 0) m_turnRate = m_turnRate * 0.7 + step / dt * 0.3;
    // Tilt by speed, eased like the zoom: gentle when slow (town), strong when
    // fast (more road ahead). 0 up to 20 km/h, 1 from 80 km/h.
    const double tiltTarget = qBound(0.0, (speedNow() * 3.6 - 20.0) / 60.0, 1.0);
    m_tiltF += (tiltTarget - m_tiltF) * (tiltTarget > m_tiltF ? 0.03 : 0.06);
    static const bool dbgTurn = !qgetenv("SAILAUTO_TURNLOG").isEmpty();
    if (dbgTurn) qInfo("turn %.3f shown %.2f target %.2f", dt, m_shownBearing, heading);

    const int ctx = int(car.x() / kTile), cty = int(car.y() / kTile);
    if (m_canvasDirty || z != m_canvasZ || ctx - kGrid / 2 != m_canvasX || cty - kGrid / 2 != m_canvasY)
        rebuildCanvas(z, ctx, cty);
    else if (!m_missing.isEmpty() && m_missingClock.isValid() && m_missingClock.elapsed() > 5000) {
        // Tiles that did not come (no network, timeout): ask again, the canvas
        // is redrawn as soon as one arrives
        m_missingClock.start();
        QVector<QVector<int>> still;
        for (const QVector<int> &m : m_missing)
            if (!m_vm.has(m[0], m[1], m[2])) { requestVector(m[0], m[1], m[2]); still << m; }
        m_missing = still;
    }
    // The vector canvas is drawn in the background: until the new one is there,
    // show the old one (maybe another zoom) at the right place.
    const int cz = m_canvasZ > 0 ? m_canvasZ : z;
    if (cz != z) car *= std::pow(2.0, cz - z);
    // Fractional zoom: the canvas is enlarged by zs (view shows less canvas)
    const double zs = qBound(0.8, std::pow(2.0, m_zoomF - cz), 2.5);

    // Ground (car-centred, heading up, pixels) -> screen trapezoid (tilted view)
    // Tilt by speed (m_tiltF): slow = gentle (far edge a bit narrower than the
    // near one), fast = strong (far edge clearly narrower, more road ahead;
    // the 7x7 tile canvas still reaches the far corners).
    const double tf = m_tiltF;
    const double ahead = (740 + 90 * tf) / zs, behind = 90 / zs, half = (510 - 40 * tf) / zs; // small "behind": car low
    const double far = 0.85 - 0.23 * tf;
    const QPolygonF ground({QPointF(-half, -ahead), QPointF(half, -ahead), QPointF(half, behind), QPointF(-half, behind)});
    const QPolygonF screen({QPointF(w * 0.5 - w * far, horizon), QPointF(w * 0.5 + w * far, horizon),
                            QPointF(w * 0.5 + w * 1.25, h * 1.02), QPointF(w * 0.5 - w * 1.25, h * 1.02)});
    QTransform proj;
    if (!QTransform::quadToQuad(ground, screen, proj)) return;
    QTransform t;
    t.translate(m_canvasX * kTile - car.x(), m_canvasY * kTile - car.y()); // canvas -> car-centred world
    QTransform rot;
    rot.rotate(-m_shownBearing);
    p.save();
    p.setClipRect(QRectF(0, horizon, w, h - horizon));
    p.setTransform(t * rot * proj * base);
    // GPU: own textured draw with mipmaps + 16x anisotropic filtering (the far,
    // strongly shrunk part stays sharp and calm); else QPainter's bilinear
    if (!drawCanvasGL(p, t * rot * proj * base, base.mapRect(QRectF(0, horizon, w, h - horizon))))
        p.drawImage(QRectF(0, 0, kGrid * kTile, kGrid * kTile), m_canvas); // vector canvas has more pixels
    if (m_online && m_night && !vectorMode()) // OSM tiles have no night style: darken gently
        p.fillRect(QRectF(0, 0, m_canvas.width(), m_canvas.height()), QColor(0, 0, 20, 70));
    // Route line in canvas coordinates (same transform as the tiles)
    if (m_route.size() > 1) {
        QPolygonF line;
        const QPointF origin(m_canvasX * kTile, m_canvasY * kTile);
        for (const QPointF &ll : m_route) line << worldPixel(ll.x(), ll.y(), cz) - origin;
        p.setPen(QPen(QColor(255, 255, 255, 200), 16, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(line);
        p.setPen(QPen(QColor(30, 120, 230), 10, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(line);
    }
    // Traffic on the route: jam stretches in red/orange, single spots as a dot
    for (const Mark &m : m_traffic) {
        const QPointF origin(m_canvasX * kTile, m_canvasY * kTile);
        QPolygonF line;
        for (const QPointF &ll : m.line) line << worldPixel(ll.x(), ll.y(), cz) - origin;
        if (line.size() > 1) {
            p.setPen(QPen(m.color, 9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolyline(line);
        } else if (line.size() == 1) {
            p.setPen(QPen(Qt::white, 3));
            p.setBrush(m.color);
            p.drawEllipse(line.first(), 11, 11);
        }
    }
    p.restore();
    // 3D buildings near the car (slow, close): on top of the flat map, below names and car
    // on below 65 km/h, off above 75: no flicker when driving right at the limit
    const double kmh3d = speedNow() * 3.6;
    if (kmh3d < 65) m_3dShown = true;
    else if (kmh3d > 75) m_3dShown = false;
    if (m_buildings3d && vectorMode() && cz >= 16 && m_3dShown)
        drawBuildings3d(p, t * rot * proj * base, QPointF(m_canvasX * kTile, m_canvasY * kTile), cz,
                        car, base.mapRect(QRectF(0, horizon, w, h - horizon)));
    // Haze towards the horizon
    QLinearGradient haze(0, horizon, 0, horizon + h * 0.06);
    QColor hz = sky;
    hz.setAlpha(110);
    haze.setColorAt(0, hz);
    hz.setAlpha(0);
    haze.setColorAt(1, hz);
    p.fillRect(QRectF(0, horizon, w, h * 0.06), haze);
    // Car marker at its ground position
    const QPointF c = proj.map(QPointF(0, 0));
    const double s = h / 14;
    // Names upright on top (readable, unlike names baked into tilted tiles)
    if (vectorMode())
        m_vm.drawLabels(p, t * rot * proj, QRectF(0, 0, w, h), horizon,
                        QVector<QRectF>() << QRectF(c.x() - s * 1.6, c.y() - s * 1.6, s * 3.2, s * 3.2) << m_covered
                                          << QRectF(0, h - h * 0.2, w * 0.36, h * 0.2)    // speed + limit
                                          << QRectF(w * 0.6, h - h * 0.07, w * 0.4, h * 0.07)); // attribution
    else
        drawPlaceNames(p, t * rot * proj, cz, w, h, horizon);
    drawFuel(p, t * rot * proj, cz, h, horizon);
    drawCams(p, t * rot * proj, cz, h, horizon);
    drawDestination(p, t * rot * proj, cz, h, horizon);
    drawMapStatus(p, w, h);
    drawSpeed(p, w, h);
    if (m_marker == 0) {
        drawCar(p, proj, 1.0 / zs);
    } else {
        QPolygonF arrow({QPointF(c.x(), c.y() - s), QPointF(c.x() + s * 0.7, c.y() + s * 0.6),
                         QPointF(c.x(), c.y() + s * 0.25), QPointF(c.x() - s * 0.7, c.y() + s * 0.6)});
        p.setPen(QPen(Qt::white, 3));
        p.setBrush(QColor(0, 150, 230));
        p.drawPolygon(arrow);
    }

    // Attribution (OSM licence) and problems
    QFont f = p.font();
    f.setPixelSize(qMax(10, int(h / 34)));
    p.setFont(f);
    p.setPen(m_night ? QColor(200, 200, 200) : QColor(60, 60, 60));
    p.drawText(QRectF(0, 0, w - 6, h - 4), Qt::AlignRight | Qt::AlignBottom, vectorMode() ? QStringLiteral("© OpenMapTiles © OpenStreetMap-Mitwirkende")
                                                                                      : QStringLiteral("© OpenStreetMap-Mitwirkende"));
    if (!m_lastError.isEmpty() && (vectorMode() ? m_vm.count() == 0 : m_tiles.isEmpty())) {
        f.setPixelSize(qMax(12, int(h / 22)));
        f.setBold(true);
        p.setFont(f);
        p.setPen(m_night ? Qt::white : Qt::black);
        p.drawText(QRectF(0, horizon, w, h / 3), Qt::AlignCenter | Qt::TextWordWrap,
                   m_online ? QStringLiteral("Keine Kartenkacheln – Internet prüfen")
                            : QStringLiteral("Keine Kartenkacheln – OSM Scout Server starten und Karten laden"));
    }
}

void MapView::drawCar(QPainter &p, const QTransform &proj, double scale)
{
    // Small 3D car seen from behind and above, standing on the tilted map:
    // its footprint goes through the same perspective as the road, heights
    // rise straight up on screen (scaled like the ground at that spot).
    // ground pixels (a bit bigger than true size); scale keeps it the same size on screen at any zoom
    const double L = 46 * scale, W = 23 * scale;
    const double bodyH = 8.5 * scale, cabH = 8 * scale;
    const QPointF o = proj.map(QPointF(0, 0));
    const double k = QLineF(o, proj.map(QPointF(1, 0))).length(); // screen px per ground px here
    auto P = [&](double gx, double gy, double hz) {
        const QPointF q = proj.map(QPointF(gx, gy));
        return QPointF(q.x(), q.y() - hz * k);
    };
    auto quad = [&](const QPointF &a, const QPointF &b, const QPointF &c, const QPointF &d) {
        return QPolygonF(QVector<QPointF>{a, b, c, d});
    };
    const double fx = W / 2, fy = -L / 2, ry = L / 2;  // front y < rear y (heading up)
    const QColor body(0, 140, 225), dark = body.darker(150), glass = m_night ? QColor(25, 35, 50) : QColor(40, 60, 85);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    // shadow on the ground
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, m_night ? 130 : 80));
    p.drawPolygon(quad(P(-fx - 2 * scale, fy - scale, 0), P(fx + 2 * scale, fy - scale, 0), P(fx + 3 * scale, ry + 3 * scale, 0), P(-fx - 3 * scale, ry + 3 * scale, 0)));
    // lower body: sides, rear, top
    p.setPen(QPen(QColor(255, 255, 255, 200), 1.2));
    p.setBrush(dark);
    p.drawPolygon(quad(P(-fx, fy, 0), P(-fx, ry, 0), P(-fx, ry, bodyH), P(-fx, fy, bodyH)));   // left side
    p.drawPolygon(quad(P(fx, fy, 0), P(fx, ry, 0), P(fx, ry, bodyH), P(fx, fy, bodyH)));       // right side
    p.setBrush(body.darker(120));
    p.drawPolygon(quad(P(-fx, ry, 0), P(fx, ry, 0), P(fx, ry, bodyH), P(-fx, ry, bodyH)));     // rear
    p.setBrush(body);
    p.drawPolygon(quad(P(-fx, fy, bodyH), P(fx, fy, bodyH), P(fx, ry, bodyH), P(-fx, ry, bodyH))); // bonnet/boot
    // cabin: narrower, sits from 15 % behind the front to 15 % before the rear, slanted windows
    const double cx0 = W * 0.40, cx1 = W * 0.33;              // half width at base / roof
    const double cf0 = fy + L * 0.30, cf1 = fy + L * 0.42;      // front base / roof (windscreen slope)
    const double cr0 = ry - L * 0.12, cr1 = ry - L * 0.22;      // rear base / roof
    const double z0 = bodyH, z1 = bodyH + cabH;
    p.setBrush(glass);
    p.drawPolygon(quad(P(-cx0, cf0, z0), P(-cx0, cr0, z0), P(-cx1, cr1, z1), P(-cx1, cf1, z1)));  // left windows
    p.drawPolygon(quad(P(cx0, cf0, z0), P(cx0, cr0, z0), P(cx1, cr1, z1), P(cx1, cf1, z1)));      // right windows
    p.drawPolygon(quad(P(-cx0, cr0, z0), P(cx0, cr0, z0), P(cx1, cr1, z1), P(-cx1, cr1, z1)));    // rear window
    p.setBrush(body.lighter(115));
    p.drawPolygon(quad(P(-cx1, cf1, z1), P(cx1, cf1, z1), P(cx1, cr1, z1), P(-cx1, cr1, z1)));    // roof
    // rear lights
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(235, 40, 40));
    p.drawPolygon(quad(P(-fx, ry, bodyH * 0.55), P(-fx + 5 * scale, ry, bodyH * 0.55), P(-fx + 5 * scale, ry, bodyH * 0.9), P(-fx, ry, bodyH * 0.9)));
    p.drawPolygon(quad(P(fx - 5 * scale, ry, bodyH * 0.55), P(fx, ry, bodyH * 0.55), P(fx, ry, bodyH * 0.9), P(fx - 5 * scale, ry, bodyH * 0.9)));
    p.restore();
}

void MapView::drawDestination(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon)
{
    // Destination: upright pin with a chequered flag at the end of the route
    if (m_route.size() < 2) return;
    const QPointF origin(m_canvasX * kTile, m_canvasY * kTile);
    const QPointF sp = canvasToScreen.map(worldPixel(m_route.last().x(), m_route.last().y(), z) - origin);
    if (sp.y() < horizon + 4 || sp.y() > h + 40 || sp.x() < -40 || sp.x() > m_viewW + 40) return;
    const double depth = 0.6 + 0.6 * qBound(0.0, (sp.y() - horizon) / (h - horizon), 1.0);
    const double s = h / 9 * depth; // pin height
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    // shadow on the ground
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 70));
    p.drawEllipse(sp, s * 0.22, s * 0.08);
    // pin: round head, point at the destination
    QPainterPath pin;
    const QPointF head(sp.x(), sp.y() - s * 0.68);
    const double r = s * 0.32;
    pin.moveTo(sp);
    pin.cubicTo(QPointF(sp.x() - r * 0.4, sp.y() - s * 0.25), QPointF(head.x() - r, head.y() + r * 0.6), QPointF(head.x() - r, head.y()));
    pin.arcTo(QRectF(head.x() - r, head.y() - r, 2 * r, 2 * r), 180, -180);
    pin.cubicTo(QPointF(head.x() + r, head.y() + r * 0.6), QPointF(sp.x() + r * 0.4, sp.y() - s * 0.25), sp);
    p.setPen(QPen(Qt::white, qMax(1.5, s / 22)));
    p.setBrush(QColor(215, 40, 40));
    p.drawPath(pin);
    // chequered flag in the head
    const double fw = r * 1.1, fh = r * 0.8;
    const QRectF flag(head.x() - fw / 2, head.y() - fh / 2, fw, fh);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawRect(flag);
    p.setBrush(QColor(20, 20, 20));
    const int nx = 4, ny = 3;
    for (int i = 0; i < nx; ++i)
        for (int j = 0; j < ny; ++j)
            if ((i + j) % 2 == 0) p.drawRect(QRectF(flag.left() + i * fw / nx, flag.top() + j * fh / ny, fw / nx, fh / ny));
    p.restore();
}

// Upright map pin (point at sp, height s); returns the head centre, radius in *r
static QPointF drawPin(QPainter &p, const QPointF &sp, double s, const QColor &col, double *r)
{
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 70));
    p.drawEllipse(sp, s * 0.2, s * 0.07);
    QPainterPath pin;
    const QPointF head(sp.x(), sp.y() - s * 0.68);
    *r = s * 0.3;
    const double rr = *r;
    pin.moveTo(sp);
    pin.cubicTo(QPointF(sp.x() - rr * 0.4, sp.y() - s * 0.25), QPointF(head.x() - rr, head.y() + rr * 0.6), QPointF(head.x() - rr, head.y()));
    pin.arcTo(QRectF(head.x() - rr, head.y() - rr, 2 * rr, 2 * rr), 180, -180);
    pin.cubicTo(QPointF(head.x() + rr, head.y() + rr * 0.6), QPointF(sp.x() + rr * 0.4, sp.y() - s * 0.25), sp);
    p.setPen(QPen(Qt::white, qMax(1.5, s / 22)));
    p.setBrush(col);
    p.drawPath(pin);
    return head;
}

void MapView::drawFuel(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon)
{
    // Upright pins with a pump and the price; far ones first, near ones on top
    if (m_fuelMarks.isEmpty()) return;
    const QPointF origin(m_canvasX * kTile, m_canvasY * kTile);
    struct Pos { QPointF sp; const FuelMark *m; };
    QVector<Pos> shown;
    for (const FuelMark &m : m_fuelMarks) {
        const QPointF sp = canvasToScreen.map(worldPixel(m.lat, m.lon, z) - origin);
        if (sp.y() < horizon + 4 || sp.y() > h + 40 || sp.x() < -40 || sp.x() > m_viewW + 40) continue;
        shown.append({sp, &m});
    }
    std::sort(shown.begin(), shown.end(), [](const Pos &a, const Pos &b) { return a.sp.y() < b.sp.y(); });
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QFont f = p.font();
    f.setBold(true);
    for (const Pos &ps : shown) {
        const QPointF sp = ps.sp;
        const double depth = 0.55 + 0.5 * qBound(0.0, (sp.y() - horizon) / (h - horizon), 1.0);
        const double s = h / 7.5 * depth;
        const QColor col = ps.m->cheapest ? QColor(30, 150, 70) : QColor(40, 90, 170);
        double r = 0;
        const QPointF head = drawPin(p, sp, s, col, &r);
        drawMdiIcon(p, QRectF(head.x() - r * 0.7, head.y() - r * 0.7, r * 1.4, r * 1.4), QStringLiteral("fuel"), Qt::white);
        if (ps.m->price > 0) { // price tag right of the head
            f.setPixelSize(qMax(13, int(s * 0.26)));
            p.setFont(f);
            const QString t = QLocale(QLocale::German).toString(ps.m->price, 'f', 3);
            const QFontMetricsF fm(f);
            const QRectF tag(head.x() + r * 0.85, head.y() - fm.height() * 0.6, fm.width(t) + 10, fm.height() * 1.2);
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawRoundedRect(tag, tag.height() / 2, tag.height() / 2);
            p.setPen(Qt::white);
            p.drawText(tag, Qt::AlignCenter, t);
        }
    }
    p.restore();
}

void MapView::drawCams(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon)
{
    if (m_camMarks.isEmpty()) return;
    const QPointF origin(m_canvasX * kTile, m_canvasY * kTile);
    struct Pos { QPointF sp; const CamMark *m; };
    QVector<Pos> shown;
    for (const CamMark &m : m_camMarks) {
        const QPointF sp = canvasToScreen.map(worldPixel(m.lat, m.lon, z) - origin);
        if (sp.y() < horizon + 4 || sp.y() > h + 40 || sp.x() < -40 || sp.x() > m_viewW + 40) continue;
        shown.append({sp, &m});
    }
    std::sort(shown.begin(), shown.end(), [](const Pos &a, const Pos &b) { return a.sp.y() < b.sp.y(); });
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QFont f = p.font();
    f.setBold(true);
    for (const Pos &ps : shown) {
        const double depth = 0.55 + 0.5 * qBound(0.0, (ps.sp.y() - horizon) / (h - horizon), 1.0);
        const double s = h / 7.5 * depth * (ps.m->alert ? 1.25 : 1.0);
        double r = 0;
        const QPointF head = drawPin(p, ps.sp, s, ps.m->alert ? QColor(210, 30, 30) : QColor(70, 74, 86), &r);
        // camera: body, lens, flash
        const QRectF body(head.x() - r * 0.62, head.y() - r * 0.36, r * 1.24, r * 0.8);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::white);
        p.drawRoundedRect(body, r * 0.12, r * 0.12);
        p.drawRect(QRectF(body.left() + r * 0.12, body.top() - r * 0.18, r * 0.34, r * 0.2));
        p.setBrush(ps.m->alert ? QColor(210, 30, 30) : QColor(70, 74, 86));
        p.drawEllipse(QPointF(body.center().x() + r * 0.08, body.center().y()), r * 0.24, r * 0.24);
        if (ps.m->maxspeed > 0) { // limit sign left of the head
            const double d = r * 1.3;
            const QRectF sign(head.x() - r - d * 0.95, head.y() - d / 2, d, d);
            p.setBrush(Qt::white);
            p.setPen(QPen(QColor(210, 30, 30), qMax(2.0, d * 0.12)));
            p.drawEllipse(sign);
            f.setPixelSize(qMax(10, int(d * (ps.m->maxspeed >= 100 ? 0.36 : 0.46))));
            p.setFont(f);
            p.setPen(QColor(20, 20, 20));
            p.drawText(sign, Qt::AlignCenter, QString::number(ps.m->maxspeed));
        }
    }
    p.restore();
}

void MapView::drawSpeed(QPainter &p, double w, double h)
{
    // Current speed bottom left (wheel sensor, else GPS)
    Q_UNUSED(w)
    if (!m_haveFix) return;
    const int kmh = int(speedNow() * 3.6 + 0.5);
    const bool over = m_speedLimit > 0 && kmh > m_speedLimit + 3; // a little tolerance
    const double bh = h * 0.16, bw = bh * 1.35;
    const QRectF box(10, h - bh - 10, bw, bh);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    // Speed limit sign right of the speed: white disc, red ring, number
    if (m_speedLimit > 0) {
        const double d = bh * 0.92;
        const QRectF sign(box.right() + 8, box.center().y() - d / 2, d, d);
        p.setPen(QPen(QColor(205, 30, 35), d * 0.12));
        p.setBrush(Qt::white);
        p.drawEllipse(sign.adjusted(d * 0.06, d * 0.06, -d * 0.06, -d * 0.06));
        QFont sf = p.font();
        sf.setBold(true);
        sf.setPixelSize(int(d * (m_speedLimit >= 100 ? 0.34 : 0.42)));
        p.setFont(sf);
        p.setPen(QColor(20, 20, 20));
        p.drawText(sign, Qt::AlignCenter, QString::number(m_speedLimit));
    }
    // Eco trainer: consumption now as a small pill above the speed
    if (m_ecoValue >= 0 || !m_ecoGear.isEmpty()) {
        const double ph = bh * 0.42;
        const QRectF pill(box.left(), box.top() - ph - 6, bw, ph);
        p.setPen(QPen(m_night ? QColor(70, 76, 92) : QColor(200, 204, 214), 2));
        p.setBrush(m_night ? QColor(20, 24, 34, 225) : QColor(255, 255, 255, 230));
        p.drawRoundedRect(pill, ph / 2, ph / 2);
        // bar: green below the usual consumption, amber a bit above, red well above
        const QColor col = m_ecoPerHour ? QColor(120, 130, 150)
                           : m_ecoRatio <= 0.9 ? QColor(40, 170, 90) : m_ecoRatio <= 1.3 ? QColor(230, 160, 30) : QColor(215, 50, 40);
        if (m_ecoValue >= 0) {
            const double frac = m_ecoPerHour ? 0.15 : qBound(0.05, m_ecoRatio / 2.0, 1.0);
            const QRectF bar(pill.left() + 6, pill.bottom() - 7, (pill.width() - 12) * frac, 4);
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawRoundedRect(bar, 2, 2);
        }
        QFont ef = p.font();
        ef.setBold(true);
        ef.setPixelSize(int(ph * 0.46));
        p.setFont(ef);
        p.setPen(m_night ? QColor(230, 234, 242) : QColor(25, 28, 38));
        QString t;
        if (m_ecoValue >= 0)
            t = QLocale(QLocale::German).toString(m_ecoValue, 'f', 1) + (m_ecoPerHour ? QStringLiteral(" l/h") : QStringLiteral(" l"));
        if (!m_ecoGear.isEmpty()) t += (t.isEmpty() ? QString() : QStringLiteral("  ")) + m_ecoGear;
        p.drawText(pill.adjusted(0, 0, 0, -5), Qt::AlignCenter, t);
    }
    p.setPen(QPen(over ? QColor(215, 40, 35) : m_night ? QColor(70, 76, 92) : QColor(200, 204, 214), over ? 4 : 2));
    p.setBrush(m_night ? QColor(20, 24, 34, 225) : QColor(255, 255, 255, 230));
    p.drawRoundedRect(box, 12, 12);
    QFont f = p.font();
    f.setBold(true);
    f.setPixelSize(int(bh * 0.5));
    p.setFont(f);
    p.setPen(over ? QColor(215, 40, 35) : m_night ? QColor(230, 234, 242) : QColor(25, 28, 38));
    p.drawText(QRectF(box.left(), box.top() + bh * 0.04, bw, bh * 0.62), Qt::AlignCenter, QString::number(kmh));
    f.setBold(false);
    f.setPixelSize(int(bh * 0.2));
    p.setFont(f);
    p.setPen(m_night ? QColor(150, 158, 175) : QColor(100, 106, 120));
    p.drawText(QRectF(box.left(), box.top() + bh * 0.62, bw, bh * 0.3), Qt::AlignHCenter | Qt::AlignTop, QStringLiteral("km/h"));
    // Car GPS weak (few satellites) or estimating (tunnel)
    const bool weak = m_satsAge.isValid() && m_satsAge.elapsed() < 5000 && m_satsInUse >= 0 && m_satsInUse < 4;
    if (m_dr || weak) {
        f.setPixelSize(int(bh * 0.2));
        f.setBold(true);
        p.setFont(f);
        const QString t = m_dr ? QStringLiteral("ohne GPS") : QStringLiteral("GPS schwach (%1)").arg(m_satsInUse);
        const QRectF tr(box.left(), box.top() - bh * 0.32, QFontMetricsF(f).width(t) + 14, bh * 0.28);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(235, 140, 20));
        p.drawRoundedRect(tr, 6, 6);
        p.setPen(Qt::white);
        p.drawText(tr, Qt::AlignCenter, t);
    }
    p.restore();
}

bool MapView::drawCanvasGL(QPainter &p, const QTransform &m, const QRectF &clipDevice)
{
    const QPaintEngine *pe = p.paintEngine();
    QOpenGLContext *ctx = QOpenGLContext::currentContext();
    if (!m_anisoOn || m_glFailed || m_canvas.isNull() || !ctx || !pe || pe->type() != QPaintEngine::OpenGL2) return false;
    QOpenGLFunctions *f = ctx->functions();
    p.beginNativePainting();
    if (m_glCtx != ctx) { // new context: everything new
        delete m_tex;
        m_tex = nullptr;
        delete m_prog;
        m_prog = nullptr;
        m_glCtx = ctx;
        m_texKey = -1;
    }
    if (!m_prog) {
        m_prog = new QOpenGLShaderProgram;
        const char *vs =
            "attribute highp vec2 pos;\n"
            "attribute highp vec2 uv;\n"
            "uniform highp mat3 m;\n"
            "uniform highp vec2 size;\n"
            "varying highp vec2 vuv;\n"
            "void main() {\n"
            "  vec3 h = m * vec3(pos, 1.0);\n"
            // device pixels -> clip space, kept homogeneous: perspective-correct texture lookup
            "  gl_Position = vec4(h.x * 2.0 / size.x - h.z, h.z - h.y * 2.0 / size.y, 0.0, h.z);\n"
            "  vuv = uv;\n"
            "}\n";
        const char *fs =
            "varying highp vec2 vuv;\n"
            "uniform sampler2D tex;\n"
            "void main() { gl_FragColor = texture2D(tex, vuv); }\n";
        if (!m_prog->addShaderFromSourceCode(QOpenGLShader::Vertex, vs) || !m_prog->addShaderFromSourceCode(QOpenGLShader::Fragment, fs)
            || !m_prog->link()) {
            emit log(QStringLiteral("Karte: GPU-Shader geht nicht (%1), normale Filterung").arg(m_prog->log().left(120)));
            m_glFailed = true;
            p.endNativePainting();
            return false;
        }
    }
    if (!m_tex || m_texKey != m_canvas.cacheKey()) {
        // Mipmaps need non-power-of-two support (GLES 3 or desktop GL)
        const QSurfaceFormat fmt = ctx->format();
        const bool npotMips = !ctx->isOpenGLES() || fmt.majorVersion() >= 3 || ctx->hasExtension("GL_OES_texture_npot");
        delete m_tex;
        m_tex = nullptr;
        while (f->glGetError() != GL_NO_ERROR) {} // only our own errors count below
        const QImage rgba = m_canvas.convertToFormat(QImage::Format_RGBA8888);
        if (!rgba.isNull())
            m_tex = new QOpenGLTexture(rgba, npotMips ? QOpenGLTexture::GenerateMipMaps : QOpenGLTexture::DontGenerateMipMaps);
        const GLenum err = f->glGetError();
        if (!m_tex || !m_tex->isCreated() || err != GL_NO_ERROR) {
            // Upload failed (memory?): a broken texture shows black. Draw this
            // frame with the CPU and try again; after 3 failures for good.
            delete m_tex;
            m_tex = nullptr;
            m_texKey = -1;
            if (++m_texFails >= 3) {
                m_glFailed = true;
                emit log(QStringLiteral("Karte: GPU-Textur geht nicht (Fehler 0x%1), zeichne die Karte mit der CPU").arg(err, 0, 16));
            }
            p.endNativePainting();
            return false;
        }
        m_texFails = 0;
        m_tex->setMinificationFilter(npotMips ? QOpenGLTexture::LinearMipMapLinear : QOpenGLTexture::Linear);
        m_tex->setMagnificationFilter(QOpenGLTexture::Linear);
        m_tex->setWrapMode(QOpenGLTexture::ClampToEdge);
        float aniso = 1;
        if (ctx->hasExtension("GL_EXT_texture_filter_anisotropic")) {
            float maxA = 1;
            f->glGetFloatv(0x84FF /* MAX_TEXTURE_MAX_ANISOTROPY_EXT */, &maxA);
            aniso = qMin(16.0f, maxA);
            m_tex->bind();
            f->glTexParameterf(GL_TEXTURE_2D, 0x84FE /* TEXTURE_MAX_ANISOTROPY_EXT */, aniso);
        }
        m_texKey = m_canvas.cacheKey();
        if (!m_anisoLogged) {
            m_anisoLogged = true;
            emit log(QStringLiteral("Karte: GPU-Filter %1, anisotrop %2x").arg(npotMips ? QStringLiteral("Mipmaps") : QStringLiteral("linear"))
                         .arg(int(aniso)));
        }
    }
    const QSize dev(p.device()->width(), p.device()->height());
    // Remember what Qt's painter had set, to give it back exactly afterwards
    // (it does not check again; leftovers broke its next drawings on the Adreno)
    GLint oldViewport[4] = {0, 0, 0, 0}, oldScissor[4] = {0, 0, 0, 0}, oldProgram = 0, oldTex = 0, oldActive = 0;
    GLint oldArrayEnabled[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    f->glGetIntegerv(GL_VIEWPORT, oldViewport);
    f->glGetIntegerv(GL_SCISSOR_BOX, oldScissor);
    f->glGetIntegerv(GL_CURRENT_PROGRAM, &oldProgram);
    f->glGetIntegerv(GL_ACTIVE_TEXTURE, &oldActive);
    f->glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex);
    const GLboolean oldBlend = f->glIsEnabled(GL_BLEND), oldScissorOn = f->glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean oldStencil = f->glIsEnabled(GL_STENCIL_TEST), oldDepth = f->glIsEnabled(GL_DEPTH_TEST);
    for (int i = 0; i < 8; ++i) f->glGetVertexAttribiv(GLuint(i), GL_VERTEX_ATTRIB_ARRAY_ENABLED, &oldArrayEnabled[i]);
    f->glViewport(0, 0, dev.width(), dev.height());
    // A clean state: Qt's engine may leave buffers, stencil clipping or
    // attribute arrays behind; any of them can make this draw come out empty.
    f->glBindBuffer(GL_ARRAY_BUFFER, 0);
    f->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    if (ctx->format().majorVersion() >= 3 && ctx->extraFunctions()) ctx->extraFunctions()->glBindVertexArray(0);
    for (int i = 0; i < 8; ++i) f->glDisableVertexAttribArray(GLuint(i));
    f->glDisable(GL_STENCIL_TEST);
    f->glDisable(GL_CULL_FACE);
    f->glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    f->glDisable(GL_DEPTH_TEST);
    f->glDisable(GL_BLEND);
    f->glEnable(GL_SCISSOR_TEST);
    // the FBO is drawn bottom-up in GL terms (Qt flips when reading back)
    const QRect c = clipDevice.toAlignedRect().intersected(QRect(QPoint(0, 0), dev));
    f->glScissor(c.left(), dev.height() - c.bottom() - 1, c.width(), c.height());
    m_prog->bind();
    const float mat[9] = {float(m.m11()), float(m.m12()), float(m.m13()), float(m.m21()), float(m.m22()), float(m.m23()),
                          float(m.m31()), float(m.m32()), float(m.m33())};
    m_prog->setUniformValue("m", QMatrix3x3(mat).transposed()); // QMatrix3x3 takes rows, GLSL wants columns
    m_prog->setUniformValue("size", QVector2D(dev.width(), dev.height()));
    m_prog->setUniformValue("tex", 0);
    f->glActiveTexture(GL_TEXTURE0);
    m_tex->bind();
    const float s = float(kGrid * kTile);
    const GLfloat pos[] = {0, 0, s, 0, 0, s, s, s};
    const GLfloat uv[] = {0, 0, 1, 0, 0, 1, 1, 1};
    const int lp = m_prog->attributeLocation("pos"), lu = m_prog->attributeLocation("uv");
    m_prog->enableAttributeArray(lp);
    m_prog->enableAttributeArray(lu);
    m_prog->setAttributeArray(lp, GL_FLOAT, pos, 2);
    m_prog->setAttributeArray(lu, GL_FLOAT, uv, 2);
    f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    m_prog->disableAttributeArray(lp);
    m_prog->disableAttributeArray(lu);
    m_prog->release();
    // everything back as Qt had it
    for (int i = 0; i < 8; ++i) {
        if (oldArrayEnabled[i]) f->glEnableVertexAttribArray(GLuint(i));
        else f->glDisableVertexAttribArray(GLuint(i));
    }
    f->glUseProgram(GLuint(oldProgram));
    f->glActiveTexture(GLenum(oldActive));
    f->glBindTexture(GL_TEXTURE_2D, GLuint(oldTex));
    f->glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
    f->glScissor(oldScissor[0], oldScissor[1], oldScissor[2], oldScissor[3]);
    if (oldScissorOn) f->glEnable(GL_SCISSOR_TEST); else f->glDisable(GL_SCISSOR_TEST);
    if (oldBlend) f->glEnable(GL_BLEND); else f->glDisable(GL_BLEND);
    if (oldStencil) f->glEnable(GL_STENCIL_TEST); else f->glDisable(GL_STENCIL_TEST);
    if (oldDepth) f->glEnable(GL_DEPTH_TEST); else f->glDisable(GL_DEPTH_TEST);
    p.endNativePainting();
    return true;
}

void MapView::paint(QPainter &p, const QRect &r)
{
    // As many pictures as the car takes (every video tick); the slow part (the
    // vector canvas) is drawn in the background anyway.
    // OpenGL: draw straight onto the screen every frame (the canvas stays a
    // texture on the GPU, the tilt costs almost nothing there)
    const QPaintEngine *pe = p.paintEngine();
    if (pe && (pe->type() == QPaintEngine::OpenGL2 || pe->type() == QPaintEngine::OpenGL)) {
        p.save();
        p.translate(r.topLeft());
        p.setClipRect(QRect(QPoint(0, 0), r.size()));
        renderLayer(p, r.size());
        p.restore();
        return;
    }
    if (m_layer.size() != r.size() || !m_layerClock.isValid() || m_layerClock.elapsed() >= (m_smooth ? 10 : 66)) {
        QElapsedTimer tm;
        tm.start();
        if (m_layer.size() != r.size()) m_layer = QImage(r.size(), QImage::Format_RGB32);
        QPainter lp(&m_layer);
        renderLayer(lp, r.size());
        lp.end();
        m_layerClock.start();
        static const bool dbgRender = !qgetenv("SAILAUTO_MAPTIME").isEmpty();
        if (dbgRender && tm.elapsed() > 30) qInfo("map render %lld ms", tm.elapsed());
    }
    p.drawImage(r.topLeft(), m_layer);
}

void MapView::fetchPlaces(double lat, double lon)
{
    if (m_placesBusy || !Services::allowOnline(Services::Labels)) return;
    // after an error: a minute (called every frame - no network must not mean a request per frame)
    if (m_placesFailedAt && QDateTime::currentMSecsSinceEpoch() - m_placesFailedAt < 60000) return;
    if (m_placesLat < 900 && qAbs(lat - m_placesLat) < 0.05 && qAbs(lon - m_placesLon) < 0.08) return;
    m_placesBusy = true;
    m_placesLat = lat;
    m_placesLon = lon;
    const double dlat = 0.15, dlon = 0.25; // ~17 x 17 km
    const QString q = QStringLiteral("[out:json][timeout:15];node[place~\"^(city|town|village|suburb|hamlet)$\"][name](%1,%2,%3,%4);out 300;")
                          .arg(lat - dlat, 0, 'f', 3).arg(lon - dlon, 0, 'f', 3).arg(lat + dlat, 0, 'f', 3).arg(lon + dlon, 0, 'f', 3);
    const QString base = Services::onlineUrl(Services::Labels, "SAILAUTO_OVERPASS_URL");
    QUrl url(base);
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("data"), q);
    url.setQuery(uq);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    if (!m_placesNet) m_placesNet = new QNetworkAccessManager(this); // m_net routes every reply to the tile handler
    QNetworkReply *r = m_placesNet->get(req);
    QTimer::singleShot(30000, r, [r]() { if (r->isRunning()) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r]() {
        r->deleteLater();
        m_placesBusy = false;
        if (r->error() != QNetworkReply::NoError) {
            m_placesLat = 1000; // try again later
            m_placesFailedAt = QDateTime::currentMSecsSinceEpoch();
            return;
        }
        m_placesFailedAt = 0;
        QVector<Place> places;
        for (const QJsonValue &v : QJsonDocument::fromJson(r->readAll()).object().value(QStringLiteral("elements")).toArray()) {
            const QJsonObject o = v.toObject();
            const QJsonObject tags = o.value(QStringLiteral("tags")).toObject();
            const QString type = tags.value(QStringLiteral("place")).toString();
            const int rank = type == QLatin1String("city") ? 4 : type == QLatin1String("town") ? 3
                             : type == QLatin1String("village") || type == QLatin1String("suburb") ? 2 : 1;
            places.append({tags.value(QStringLiteral("name")).toString(), o.value(QStringLiteral("lat")).toDouble(),
                           o.value(QStringLiteral("lon")).toDouble(), rank});
        }
        std::sort(places.begin(), places.end(), [](const Place &a, const Place &b) { return a.rank > b.rank; });
        m_places = places;
        if (!m_placesLogged) {
            m_placesLogged = true;
            emit log(QStringLiteral("Karte: %1 Ortsnamen geladen").arg(places.size()));
        }
    });
}

void MapView::drawPlaceNames(QPainter &p, const QTransform &canvasToScreen, int z, double w, double h, double horizon)
{
    fetchPlaces(m_lat, m_lon);
    if (m_places.isEmpty()) return;
    const QPointF origin(m_canvasX * kTile, m_canvasY * kTile);
    QVector<QRectF> taken;
    QFont f = p.font();
    f.setBold(true);
    for (const Place &pl : m_places) {
        const QPointF sp = canvasToScreen.map(worldPixel(pl.lat, pl.lon, z) - origin);
        if (sp.y() < horizon + h * 0.04 || sp.y() > h - h * 0.08 || sp.x() < 0 || sp.x() > w) continue;
        // bigger for cities and when near (lower on screen)
        const double nearF = 0.7 + 0.5 * (sp.y() - horizon) / (h - horizon);
        f.setPixelSize(qMax(11, int(h / 26 * (0.8 + 0.2 * pl.rank) * nearF)));
        p.setFont(f);
        const QFontMetricsF fm(f);
        QRectF box(0, 0, fm.width(pl.name) + 8, fm.height());
        box.moveCenter(sp);
        bool clash = false;
        for (const QRectF &t : taken)
            if (t.intersects(box.adjusted(-6, -4, 6, 4))) { clash = true; break; }
        if (clash) continue;
        taken.append(box);
        QPainterPath path;
        path.addText(box.left() + 4, box.top() + fm.ascent(), f, pl.name);
        p.setPen(QPen(m_night ? QColor(10, 12, 20, 220) : QColor(255, 255, 255, 230), 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);                       // halo
        p.setPen(Qt::NoPen);
        p.setBrush(m_night ? QColor(225, 230, 240) : QColor(40, 44, 56));
        p.drawPath(path);
        if (taken.size() >= 12) break;
    }
}

// Data tiles missing for this view: say so on the map (else it is just empty)
// and in the log once a minute, with what is known about why.
void MapView::drawMapStatus(QPainter &p, double w, double h)
{
    if (!vectorMode() || m_missing.isEmpty()) {
        m_missingSince.invalidate();
        return;
    }
    if (!m_missingSince.isValid()) m_missingSince.start();
    if (m_missingSince.elapsed() < 3000) return; // normal loading
    const QString src = m_vtSource == 1 ? QStringLiteral("OpenFreeMap") : QStringLiteral("OSM Scout Server");
    if (!m_missingLogClock.isValid() || m_missingLogClock.elapsed() > 60000) {
        m_missingLogClock.start();
        emit log(QStringLiteral("Karte: %1 Kacheln fehlen seit %2 s (%3, %4 in Arbeit%5)")
                     .arg(m_missing.size()).arg(m_missingSince.elapsed() / 1000).arg(src).arg(m_pending.size())
                     .arg(m_lastError.isEmpty() ? QString() : QStringLiteral(", Fehler: ") + m_lastError));
    }
    if (!m_lastError.isEmpty() && m_vm.count() == 0) return; // the big "no tiles at all" note shows
    const QString text = m_lastError.isEmpty() ? QStringLiteral("Karte lädt (%1 Kacheln fehlen)").arg(m_missing.size())
                                               : QStringLiteral("Karte fehlt hier: %1").arg(m_lastError.left(40));
    QFont f = p.font();
    f.setPixelSize(qMax(12, int(h / 26)));
    f.setBold(true);
    p.setFont(f);
    const double tw = QFontMetricsF(f).width(text) + h / 20;
    const QRectF r(w / 2 - tw / 2, h * 0.16, tw, h / 14);
    p.setPen(Qt::NoPen);
    p.setBrush(m_night ? QColor(40, 44, 56, 220) : QColor(255, 255, 255, 225));
    p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
    p.setPen(m_night ? QColor(240, 190, 90) : QColor(170, 90, 0));
    p.drawText(r, Qt::AlignCenter, text);
}
