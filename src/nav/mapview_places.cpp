// MapView: the destination and home, marked on the map
#include "mapview.h"

#include "../ui/mdi.h"

#include <QDateTime>
#include <QPainter>
#include <QPainterPath>
#include <QtMath>
#include <algorithm>

QPointF drawPin(QPainter &p, const QPointF &sp, double s, const QColor &col, double *r); // mapview.cpp

double MapView::animSeconds() const
{
    return m_smooth && speedNow() > 0.8 ? (QDateTime::currentMSecsSinceEpoch() % 3600000) / 1000.0 : 0;
}

// How the car moves, for its model: braking and accelerating from the speed of
// the last second (that also covers a speed that comes only once a second).
// Not from the car's acceleration sensor: that one counts the slope of the road.
void MapView::updateMotion(double dt)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const double v = speedNow(), ease = 1 - std::exp(-dt / 0.25);
    if (!m_speeds.isEmpty() && (now < m_speeds.last().first || now - m_speeds.last().first > 2000)) m_speeds.clear(); // was not on screen
    if (m_speeds.isEmpty() || now - m_speeds.last().first >= 90) m_speeds.append(qMakePair(now, v));
    while (m_speeds.size() > 2 && now - m_speeds[1].first >= 1000) m_speeds.removeFirst();
    const double span = (now - m_speeds.first().first) / 1000.0;
    const double accel = span >= 0.3 ? qBound(-8.0, (v - m_speeds.first().second) / qMax(span, 0.7), 8.0) : 0;
    auto glide = [ease](double *x, double to, double rest) {
        *x += (to - *x) * ease;
        if (to == 0 && qAbs(*x) < rest) *x = 0;
    };
    glide(&m_motion.accel, accel, 0.05);
    glide(&m_motion.turn, v < 1 ? 0 : m_turnRate, 0.3);
    m_motion.speed = v;
    m_motion.brake = m_motion.accel < (m_motion.brake ? -0.5 : -1.0);
    m_motion.blinkT = animSeconds(); // standing: the lamp stays lit, the picture may rest
}

// The house an address belongs to: the outline around the point, else the
// nearest one up to 30 m away (addresses often sit on the pavement).
void MapView::findHouse(Landmark &pl)
{
    if (pl.looked.isValid() && (!pl.ring.isEmpty() || pl.looked.elapsed() < 1000)) return;
    pl.looked.start();
    const int z = VectorMap::kMaxDataZoom;
    const QPointF at = worldPixel(pl.lat, pl.lon, z);
    const double mpp = 156543.03392 * std::cos(qDegreesToRadians(pl.lat)) / std::pow(2.0, z);
    double best = 30.0 / mpp;
    for (const VectorMap::Building &b : m_vm.buildingsNear(at, 150.0 / mpp)) {
        double d = 1e9;
        if (b.ring.containsPoint(at, Qt::OddEvenFill)) d = 0;
        else
            for (int i = 0; i < b.ring.size(); ++i) {
                const QPointF a = b.ring[i], e = b.ring[(i + 1) % b.ring.size()] - a, q = at - a;
                const double l2 = QPointF::dotProduct(e, e);
                const double f = l2 > 0 ? qBound(0.0, QPointF::dotProduct(q, e) / l2, 1.0) : 0;
                d = qMin(d, QLineF(at, a + e * f).length());
            }
        if (d >= best) continue;
        best = d;
        pl.ring = b.ring;
        if (pl.ring.size() > 3 && pl.ring.first() == pl.ring.last()) pl.ring.removeLast();
        pl.height = b.guessed ? 8 : b.height;
        if (d <= 0) break;
    }
}

bool MapView::goingHome() const // ~40 m are the same place
{
    return m_homePlace.set() && m_destPlace.set()
           && QLineF(worldPixel(m_homePlace.lat, m_homePlace.lon, 20), worldPixel(m_destPlace.lat, m_destPlace.lon, 20)).length() < 400;
}

void MapView::drawPlaces(QPainter &p, const QTransform &M, int z, double h, double horizon)
{
    const bool same = goingHome();
    if (m_homePlace.set()) drawPlace(p, M, z, h, horizon, m_homePlace, true, same);
    if (m_destPlace.set() && !same) drawPlace(p, M, z, h, horizon, m_destPlace, false, true);
}

void MapView::drawPlace(QPainter &p, const QTransform &M, int z, double h, double horizon, Landmark &pl, bool home, bool dest)
{
    const QPointF origin(m_canvasX * 256.0, m_canvasY * 256.0);
    const QPointF spot = worldPixel(pl.lat, pl.lon, z) - origin;
    const QPointF sp = M.map(spot);
    if (sp.y() < horizon + 4 || sp.y() > h + 60 || sp.x() < -60 || sp.x() > m_viewW + 60) return;
    if (vectorMode()) findHouse(pl);
    const double px = (QLineF(sp, M.map(spot + QPointF(1, 0))).length() + QLineF(sp, M.map(spot + QPointF(0, 1))).length()) / 2; // screen per map pixel
    const double mpp = 156543.03392 * std::cos(qDegreesToRadians(pl.lat)) / std::pow(2.0, z);
    const double t = animSeconds();
    const QColor glow = home ? QColor(255, 190, 40) : QColor(255, 40, 160);
    const QColor wall = home ? QColor(245, 176, 40) : QColor(226, 34, 142);
    const QColor roof = home ? QColor(214, 84, 40) : QColor(255, 92, 186);

    // Outline on the map; without a house a round place of 9 m radius. Never
    // smaller than a fingertip, however far the map is zoomed out.
    QPolygonF base;
    const double toZ = std::pow(2.0, z - VectorMap::kMaxDataZoom);
    if (pl.ring.size() > 2)
        for (const QPointF &q : pl.ring) base << q * toZ - origin;
    else
        for (int i = 0; i < 24; ++i) base << spot + QPointF(std::cos(i * M_PI / 12), std::sin(i * M_PI / 12)) * (9.0 / mpp);
    const QPointF mid = pl.ring.size() > 2 ? base.boundingRect().center() : spot;
    const double size = qMax(base.boundingRect().width(), base.boundingRect().height()) * px;
    const double grow = size > 0 ? qMax(1.0, h / 16 / size) : 1;
    auto ringAt = [&](double f) { // the outline, f times as big, on the screen
        QPolygonF out;
        for (const QPointF &q : base) out << M.map(mid + (q - mid) * grow * f);
        return out;
    };
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    // light on the ground around it; the destination sends out rings
    QColor g = glow;
    g.setAlpha(60);
    p.setBrush(g);
    p.drawPolygon(ringAt(1.7));
    g.setAlpha(110);
    p.setBrush(g);
    p.drawPolygon(ringAt(1.35));
    if (dest) {
        const double reach = qMax(size * grow * 0.7, h / 14) / qMax(px, 1e-6);
        for (int k = 0; k < 2; ++k) {
            const double f = std::fmod(t / 2.2 + 0.35 + k * 0.5, 1.0);
            QPolygonF wave;
            for (int i = 0; i < 32; ++i) wave << M.map(mid + QPointF(std::cos(i * M_PI / 16), std::sin(i * M_PI / 16)) * reach * (0.8 + 1.4 * f));
            g.setAlpha(int(220 * (1 - f)));
            p.setPen(QPen(g, 3));
            p.setBrush(Qt::NoBrush);
            p.drawPolygon(wave);
        }
        p.setPen(Qt::NoPen);
    }
    const QPolygonF foot = ringAt(1.0);
    QPointF top = M.map(mid); // where the pin stands
    if (pl.ring.size() > 2) {
        const double up = qBound(h / 40, double(pl.height) / mpp * px * 1.15, h / 7);
        const QPointF lift(0, -up);
        // walls from far to near, then the roof
        QVector<QPair<double, int>> order;
        const int n = foot.size();
        for (int i = 0; i < n; ++i) order.append(qMakePair(foot[i].y() + foot[(i + 1) % n].y(), i));
        std::sort(order.begin(), order.end());
        p.setPen(QPen(QColor(255, 255, 255, 190), 1));
        for (const auto &e : order) {
            const QPointF a = foot[e.second], b = foot[(e.second + 1) % n];
            const double slope = qAbs(b.y() - a.y()) / qMax(1.0, QLineF(a, b).length()); // side walls darker
            p.setBrush(wall.darker(100 + int(45 * slope)));
            p.drawPolygon(QPolygonF(QVector<QPointF>{a, b, b + lift, a + lift}));
        }
        QPolygonF eaves = foot;
        eaves.translate(lift);
        top += lift;
        if (home) { // a real roof: from every wall up to one tip
            const QPointF tip = top - QPointF(0, qBound(h / 45, up * 0.6, h / 16));
            order.clear();
            for (int i = 0; i < n; ++i) order.append(qMakePair(eaves[i].y() + eaves[(i + 1) % n].y(), i));
            std::sort(order.begin(), order.end());
            for (const auto &e : order) {
                const QPointF a = eaves[e.second], b = eaves[(e.second + 1) % n];
                p.setBrush(roof.lighter((a.x() + b.x()) / 2 < tip.x() ? 122 : 100));
                p.drawPolygon(QPolygonF(QVector<QPointF>{a, b, tip}));
            }
            top = tip;
        } else {
            p.setBrush(roof);
            p.drawPolygon(eaves);
        }
    } else {
        p.setPen(QPen(Qt::white, 2));
        g = wall;
        g.setAlpha(225);
        p.setBrush(g);
        p.drawPolygon(foot);
    }
    if (home) {
        const double depth = 0.6 + 0.6 * qBound(0.0, (sp.y() - horizon) / (h - horizon), 1.0);
        double r = 0;
        const QPointF head = drawPin(p, top, h / (dest ? 9 : 11) * depth, QColor(255, 178, 24), &r);
        drawMdiIcon(p, QRectF(head.x() - r * 0.75, head.y() - r * 0.75, 1.5 * r, 1.5 * r), QStringLiteral("home"), QColor(90, 40, 10));
        for (int k = 0; k < 3; ++k) { // hearts out of the chimney
            const double f = std::fmod(t / 3.0 + 0.2 + k / 3.0, 1.0), s = r * (0.45 + 0.5 * f);
            p.setOpacity(1 - f);
            drawMdiIcon(p, QRectF(head.x() + r * (1.1 + 0.35 * std::sin(f * 7 + k)) - s / 2, head.y() + r - f * r * 4 - s / 2, s, s),
                        QStringLiteral("heart"), QColor(240, 60, 80));
        }
    }
    p.restore();
    if (dest && !home) pl.pin = top;
}

void MapView::drawDestination(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon)
{
    // Destination: upright pin with a chequered flag at the end of the route
    // (on the roof of the house if it is marked; home has a pin of its own)
    const bool marked = m_destPlace.set();
    if (goingHome()) return;
    if (!marked && m_route.size() < 2) return;
    const QPointF origin(m_canvasX * 256.0, m_canvasY * 256.0);
    QPointF sp = canvasToScreen.map((marked ? worldPixel(m_destPlace.lat, m_destPlace.lon, z)
                                            : worldPixel(m_route.last().x(), m_route.last().y(), z)) - origin);
    if (sp.y() < horizon + 4 || sp.y() > h + 40 || sp.x() < -40 || sp.x() > m_viewW + 40) return;
    if (marked) sp = m_destPlace.pin;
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
