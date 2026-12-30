// CarScreen: map page, turn cards, choosing a destination
#include "carscreen.h"
#include "carscreen_p.h"
#include "../nav/mapview.h"
#include "../nav/vehicles.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QLatin1Char>
#include <QLatin1String>
#include <QLineF>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QPolygon>
#include <QPolygonF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtMath>

static const int kMapAlpha = 215;

QColor CarScreen::mapGlass(QColor c) const
{
    if (!c.isValid()) c = lightUi() ? pal().panel : pal().bg; // lighter / darker than the map
    c.setAlpha(kMapAlpha);
    return c;
}

void CarScreen::mapCard(QPainter &p, const QRect &r, const QColor &colour)
{
    p.setPen(Qt::NoPen);
    p.setBrush(mapGlass(colour));
    p.drawRoundedRect(r, kCorner, kCorner);
}

void CarScreen::styleMap()
{
    const Palette c = pal();
    m_map->setCardStyle(mapGlass(), c.text, c.dim, padding(), mapCardHeight(), m_safe.height() / 32);
}

void CarScreen::setNav(const NavState &s, const QImage &icon)
{
    // Show the navigation page when a route starts - not when it comes back
    // after a short gap (new route after leaving it): stay on e.g. the music page.
    if (!s.running && m_nav.running) m_navOffClock.start();
    if (s.running && !m_nav.running && m_page != Navigation
        && (!m_navOffClock.isValid() || m_navOffClock.elapsed() > 20000))
        m_page = Navigation;
    if (s.running) m_navSearchSent = false;
    m_nav = s;
    m_navIcon = icon;
}

void CarScreen::drawManeuver(QPainter &p, const QRect &r, bool small)
{
    const Palette c = pal();
    if (!m_navIcon.isNull()) {
        if (!lightUi()) {
            p.drawImage(r, m_navIcon);
            return;
        }
        // Pure Maps' icons are white: dark on the light look
        QImage tinted = m_navIcon.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QPainter tp(&tinted);
        tp.setCompositionMode(QPainter::CompositionMode_SourceIn);
        tp.fillRect(tinted.rect(), c.text);
        tp.end();
        p.drawImage(r, tinted);
        return;
    }
    // Own arrow from the icon name: left/right/slight/sharp/uturn/roundabout/arrive.
    const QString n = m_nav.icon;
    p.setPen(QPen(c.text, qMax(small ? 2 : 4, r.width() / 10), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const QPoint bottom(r.center().x(), r.bottom() - r.height() / 10);
    const QPoint mid = r.center();
    if (n.startsWith(QLatin1String("arrive")) || n == QLatin1String("flag")) {
        p.drawLine(QPoint(mid.x() - r.width() / 6, r.bottom() - r.height() / 10), QPoint(mid.x() - r.width() / 6, r.top() + r.height() / 8));
        p.setPen(Qt::NoPen);
        p.setBrush(c.accent);
        QPolygon flag;
        flag << QPoint(mid.x() - r.width() / 6, r.top() + r.height() / 8) << QPoint(mid.x() + r.width() / 4, r.top() + r.height() / 4)
             << QPoint(mid.x() - r.width() / 6, r.top() + r.height() * 3 / 8);
        p.drawPolygon(flag);
        return;
    }
    if (n.startsWith(QLatin1String("roundabout")) || n.startsWith(QLatin1String("rotary"))) {
        const int rad = r.width() / 5;
        p.drawEllipse(mid, rad, rad);
        p.drawLine(bottom, QPoint(mid.x(), mid.y() + rad));
        if (m_nav.roundaboutExit > 0 && !small) {
            QFont f = p.font();
            f.setPixelSize(rad);
            f.setBold(true);
            p.setFont(f);
            p.drawText(QRect(mid.x() - rad, mid.y() - rad, 2 * rad, 2 * rad), Qt::AlignCenter, QString::number(m_nav.roundaboutExit));
        }
        return;
    }
    int dx = 0; // end point direction
    if (n.contains(QLatin1String("uturn"))) {
        QPainterPath path(bottom);
        path.lineTo(mid.x() + r.width() / 6, mid.y() - r.height() / 8);
        path.arcTo(QRectF(mid.x() - r.width() / 6, mid.y() - r.height() / 3, r.width() / 3, r.height() / 3), 0, 180);
        path.lineTo(mid.x() - r.width() / 6, mid.y() + r.height() / 8);
        p.drawPath(path);
        return;
    }
    if (n.contains(QLatin1String("left"))) dx = n.contains(QLatin1String("slight")) ? -1 : n.contains(QLatin1String("sharp")) ? -3 : -2;
    else if (n.contains(QLatin1String("right"))) dx = n.contains(QLatin1String("slight")) ? 1 : n.contains(QLatin1String("sharp")) ? 3 : 2;
    const QPoint turn(mid.x(), mid.y() + r.height() / 10);
    QPoint end;
    switch (qAbs(dx)) {
    case 0: end = QPoint(mid.x(), r.top() + r.height() / 8); break;
    case 1: end = QPoint(mid.x() + (dx > 0 ? 1 : -1) * r.width() / 4, r.top() + r.height() / 6); break;
    case 2: end = QPoint(mid.x() + (dx > 0 ? 1 : -1) * r.width() * 3 / 8, turn.y()); break;
    default: end = QPoint(mid.x() + (dx > 0 ? 1 : -1) * r.width() / 3, r.bottom() - r.height() / 4); break;
    }
    p.drawLine(bottom, turn);
    p.drawLine(turn, end);
    // Arrow head
    const QLineF dir(end, turn);
    QLineF a = dir; a.setLength(r.width() / 6); a.setAngle(dir.angle() + 35);
    QLineF b = dir; b.setLength(r.width() / 6); b.setAngle(dir.angle() - 35);
    p.drawLine(a);
    p.drawLine(b);
}

void CarScreen::drawLanes(QPainter &p, const QRect &r, const QString &lanes)
{
    // One column per lane, arrows for its directions; lanes to take bright, others faint
    const Palette c = pal();
    const QStringList list = lanes.split(QLatin1Char(','));
    const double w = double(r.width()) / qMax(1, list.size());
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < list.size(); ++i) {
        QString lane = list[i];
        const bool take = lane.endsWith(QLatin1Char('*'));
        if (take) lane.chop(1);
        const QRectF cell(r.left() + i * w, r.top(), w, r.height());
        if (i > 0) { // dashed lane divider
            p.setPen(QPen(c.dim, 1.5, Qt::DashLine));
            p.drawLine(QPointF(cell.left(), cell.top() + 2), QPointF(cell.left(), cell.bottom() - 2));
        }
        QColor col = take ? c.text : c.dim;
        if (!take) col.setAlpha(110);
        p.setPen(QPen(col, qMax(2.5, w / 9), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        const double s = qMin(cell.width(), cell.height()) * 0.42;
        const QPointF base(cell.center().x(), cell.center().y() + s);
        const QPointF mid(cell.center().x(), cell.center().y() + s * 0.1);
        for (const QString &ind : lane.split(QLatin1Char('|'))) {
            // direction of the arrow end, degrees from straight up
            double ang = 0;
            if (ind == QLatin1String("slight left")) ang = -40;
            else if (ind == QLatin1String("left")) ang = -90;
            else if (ind == QLatin1String("sharp left")) ang = -135;
            else if (ind == QLatin1String("slight right")) ang = 40;
            else if (ind == QLatin1String("right")) ang = 90;
            else if (ind == QLatin1String("sharp right")) ang = 135;
            else if (ind == QLatin1String("uturn")) ang = -180;
            const double rad = qDegreesToRadians(ang);
            const QPointF dir(std::sin(rad), -std::cos(rad));
            const QPointF tip = ang == 0 ? QPointF(base.x(), cell.center().y() - s) : mid + dir * s * 0.9;
            QPainterPath path(base);
            if (ang == 0) path.lineTo(tip);
            else path.quadTo(QPointF(mid.x(), mid.y() - s * 0.2), tip);
            p.drawPath(path);
            // arrow head
            const QPointF d = ang == 0 ? QPointF(0, -1) : dir;
            const QPointF nrm(-d.y(), d.x());
            const double hs = s * 0.38;
            QPolygonF head({tip + d * hs * 0.2, tip - d * hs + nrm * hs * 0.7, tip - d * hs - nrm * hs * 0.7});
            p.setBrush(col);
            p.setPen(Qt::NoPen);
            p.drawPolygon(head);
            p.setPen(QPen(col, qMax(2.5, w / 9), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
        }
    }
    p.restore();
}

void CarScreen::drawNavPage(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    m_navStartButton = QRect();
    m_navButtons.clear();
    QFont f = p.font();
    if (m_map && !m_navChoosing) {
        drawNavOnMap(p, body);
        // last: buttons near the car win
        m_navButtons.append({m_map->carArea().toRect().translated(m_area.topLeft()), QStringLiteral("vehicles"), QString()});
        return;
    }
    if (m_navChoosing && m_navView == 4) {
        drawVehicles(p, body);
        return;
    }
    if (!m_nav.running || (m_navChoosing && m_navView != 0)) { // a list (e.g. fuel) also during a route
        drawNavChoose(p, body);
        return;
    }
    {
        const QRect stopR(body.right() - bar * 3, body.top(), bar * 3, bar);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(200, 60, 50));
        p.drawRoundedRect(stopR, kCorner, kCorner);
        f.setPixelSize(bar * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(Qt::white);
        const int is = stopR.height() / 2;
        drawMdi(p, QRectF(stopR.left() + is / 2.0, stopR.center().y() - is / 2.0, is, is), QStringLiteral("close"), Qt::white);
        p.drawText(stopR.adjusted(is, 0, 0, 0), Qt::AlignCenter, QStringLiteral("Beenden"));
        m_navButtons.append({stopR, QStringLiteral("stopnav"), QString()});
    }
    // Left: maneuver icon + distance. Right: street, instruction. Bottom: destination.
    const int iconSize = qMin(body.height() * 5 / 10, body.width() / 3);
    const QRect left(body.left(), body.top(), iconSize + 40, body.height() - bar * 3 / 2);
    const QRect iconR(left.center().x() - iconSize / 2, left.top() + 10, iconSize, iconSize);
    drawManeuver(p, iconR, false);
    f.setPixelSize(bar * 4 / 5);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    p.drawText(QRect(left.left(), iconR.bottom() + 5, left.width(), bar), Qt::AlignCenter, m_nav.manDist);

    const QRect right(left.right() + 20, body.top(), body.right() - left.right() - 20, left.height());
    f.setPixelSize(bar * 3 / 4);
    p.setFont(f);
    const QString street = m_nav.street.isEmpty() ? m_nav.narrative : m_nav.street;
    p.drawText(QRect(right.left(), right.top() + 10, right.width(), right.height() / 2 - 10),
               Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, street);
    if (!m_nav.street.isEmpty() && !m_nav.narrative.isEmpty()) {
        f.setPixelSize(bar * 2 / 5);
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        p.drawText(QRect(right.left(), right.center().y(), right.width(), right.height() / 2),
                   Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, m_nav.narrative);
    }
    if (!m_nav.alongRoute) {
        f.setPixelSize(bar * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(lightUi() ? QColor(185, 95, 0) : QColor(240, 170, 40));
        p.drawText(QRect(right.left(), right.bottom() - bar / 2, right.width(), bar / 2), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("Abseits der Route"));
    }
    // Destination strip with progress
    const QRect strip(body.left(), body.bottom() - bar, body.width(), bar);
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(strip, kCorner, kCorner);
    p.setBrush(c.accent);
    const QRect prog(strip.left() + 10, strip.bottom() - 8, (strip.width() - 20) * qBound(0, m_nav.progress, 100) / 100, 4);
    p.drawRect(prog);
    f.setPixelSize(bar * 9 / 20);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    p.drawText(strip.adjusted(20, 0, -20, -6), Qt::AlignVCenter | Qt::AlignLeft,
               QStringLiteral("Ziel: %1  ·  %2").arg(m_nav.destDist, m_nav.destTime));
    p.drawText(strip.adjusted(20, 0, -20, -6), Qt::AlignVCenter | Qt::AlignRight,
               QStringLiteral("Ankunft %1").arg(m_nav.destEta));
}

void CarScreen::drawNavOnMap(QPainter &p, const QRect &)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    // Map uses the whole area right of the strip.
    const QRect area = m_area;
    const int pad = padding();
    // Song + buttons bottom right (the speed box is bottom left, the credits below)
    const int gap = uiGap(), big = mapCardHeight();
    const int mh = big, mw = mh * 2 - 4; // cover + play/pause only: small, clear of the car
    const QRect miniRect(area.right() - pad - mw + 1, area.bottom() - pad - mh - bar / 4, mw, mh);
    m_miniPlayerShown = miniPlayerWanted();
    {
        // Where the cards/buttons go (map coordinates), names stay clear of them
        QVector<QRectF> covered;
        if (m_nav.running) {
            covered << QRectF(0, 0, area.width() * 2 / 5 + pad * 2, big + pad * 2 + (m_nav.alongRoute ? 0 : bar * 2 / 3 + gap)
                                                                   + (m_trafficTitle.isEmpty() ? 0 : bar + gap) + (m_nav.lanes.isEmpty() ? 0 : bar + gap))
                    << QRectF(area.width() - area.width() * 3 / 10 - pad * 2, 0, area.width() * 3 / 10 + pad * 2, big + (bar + gap) * 2 + pad * 2);
        } else {
            covered << QRectF(0, 0, bar * 3 + pad * 2, bar + pad * 2);
            if (m_nav.app && m_nav.hasRoute) covered << QRectF(bar * 3, 0, bar * 6 + pad * 3, bar + pad * 2);
        }
        if (miniPlayerWanted()) covered << QRectF(miniRect.translated(-area.topLeft())).adjusted(-pad, -pad, pad, pad);
        m_map->setCovered(covered);
    }
    styleMap();
    m_map->paint(p, area);
    if (m_miniPlayerShown) drawMiniPlayer(p, miniRect);
    QFont f = p.font();
    auto button = [&](const QRect &r, const QString &kind, const QString &label, const QColor &bg, const QColor &fg) {
        mapCard(p, r, bg);
        f.setPixelSize(bar * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(fg);
        const int is = r.height() / 2;
        const int tw = QFontMetrics(f).width(label);
        const int x0 = r.center().x() - (is + 8 + tw) / 2;
        drawMdi(p, QRectF(x0, r.center().y() - is / 2.0, is, is), kind == QLatin1String("start") ? QStringLiteral("navigation")
                                                                                            : QStringLiteral("search"), fg);
        p.drawText(QRect(x0 + is + 8, r.top(), tw + 4, r.height()), Qt::AlignLeft | Qt::AlignVCenter, label);
        m_navButtons.append({r, kind, QString()});
    };
    if (m_nav.running) {
        // Turn card top left; arrival + small stop button top right; the rest is map.
        const QSize cs(area.width() * 2 / 5, big);
        const QRect cardR(area.left() + pad, area.top() + pad, cs.width(), cs.height());
        mapCard(p, cardR);
        const int is = cs.height() - 16;
        drawManeuver(p, QRect(cardR.left() + 8, cardR.top() + 8, is, is), false);
        const QRect tr(cardR.left() + is + 18, cardR.top() + 6, cardR.width() - is - 26, cardR.height() - 12);
        f.setPixelSize(cs.height() * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        drawFit(p, QRect(tr.left(), tr.top(), tr.width(), tr.height() * 11 / 20), Qt::AlignLeft | Qt::AlignVCenter, m_nav.manDist);
        f.setPixelSize(cs.height() / 4);
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        const QString street = m_nav.street.isEmpty() ? m_nav.narrative : m_nav.street;
        drawFit(p, QRect(tr.left(), tr.top() + tr.height() * 11 / 20, tr.width(), tr.height() * 9 / 20),
                Qt::AlignLeft | Qt::AlignVCenter, street);
        // Arrival: compact card in the upper right corner, stop as a round button below it
        const int sb = bar;
        const QRect strip(area.right() - pad - area.width() * 3 / 10, area.top() + pad, area.width() * 3 / 10, big);
        const QRect stopR(area.right() - pad - sb, strip.bottom() + 1 + gap, sb, sb);
        mapCard(p, strip);
        const QRect sr = strip.adjusted(12, 3, -12, -7);
        f.setPixelSize(bar * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        drawFit(p, QRect(sr.left(), sr.top(), sr.width(), sr.height() * 11 / 20), Qt::AlignLeft | Qt::AlignVCenter,
                QStringLiteral("%1 · %2").arg(m_nav.destDist, m_nav.destTime));
        f.setPixelSize(cs.height() / 4);
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        if (!m_nav.destDelay.isEmpty()) p.setPen(lightUi() ? QColor(185, 95, 0) : QColor(240, 170, 40));
        drawFit(p, QRect(sr.left(), sr.top() + sr.height() * 11 / 20, sr.width(), sr.height() * 9 / 20),
                Qt::AlignLeft | Qt::AlignVCenter, m_nav.destDelay.isEmpty() ? QStringLiteral("Ankunft %1").arg(m_nav.destEta)
                                           : QStringLiteral("%1 · %2").arg(m_nav.destEta, m_nav.destDelay)); // no room for the word: same size as the others
        p.setPen(Qt::NoPen);
        p.setBrush(c.accent);
        p.drawRoundedRect(QRect(strip.left() + 10, strip.bottom() - 5, (strip.width() - 20) * qBound(0, m_nav.progress, 100) / 100, 3), 1, 1);
        int below = cardR.bottom() + 1 + gap;
        if (!m_nav.alongRoute) {
            const QRect off(cardR.left(), below, cardR.width(), bar * 2 / 3);
            mapCard(p, off);
            f.setPixelSize(cs.height() / 4);
            f.setBold(true);
            p.setFont(f);
            p.setPen(lightUi() ? QColor(185, 95, 0) : QColor(240, 170, 40));
            drawFit(p, off.adjusted(12, 0, -12, 0), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("Abseits der Route"));
            below = off.bottom() + 1 + gap;
        }
        // Lanes below the turn card (which lane to take)
        if (!m_nav.lanes.isEmpty()) {
            const int n = m_nav.lanes.count(QLatin1Char(',')) + 1;
            const int lh = bar, lw = qMin(lh * 3 / 4, (cardR.width() - 16) / n);
            const QRect lr(cardR.left(), below, n * lw + 16, lh);
            mapCard(p, lr);
            drawLanes(p, lr.adjusted(8, 4, -8, -4), m_nav.lanes);
            below = lr.bottom() + 1 + gap;
        }
        // Traffic warning below that
        if (!m_trafficTitle.isEmpty()) {
            const QRect wr(cardR.left(), below, cardR.width(), bar);
            mapCard(p, wr, m_trafficSevere ? QColor(205, 45, 40) : QColor(215, 115, 0));
            const int is = wr.height() * 3 / 5;
            drawMdi(p, QRectF(wr.left() + 10, wr.center().y() - is / 2.0, is, is), QStringLiteral("alert"), Qt::white);
            const QRect tr2 = wr.adjusted(is + 20, 3, -10, -4);
            f.setPixelSize(wr.height() * 2 / 5);
            f.setBold(true);
            p.setFont(f);
            p.setPen(Qt::white);
            drawFit(p, QRect(tr2.left(), tr2.top(), tr2.width(), tr2.height() * 11 / 20), Qt::AlignLeft | Qt::AlignVCenter, m_trafficTitle);
            f.setPixelSize(cs.height() / 4);
            f.setBold(false);
            p.setFont(f);
            drawFit(p, QRect(tr2.left(), tr2.top() + tr2.height() * 11 / 20, tr2.width(), tr2.height() * 9 / 20),
                    Qt::AlignLeft | Qt::AlignVCenter, m_trafficSub);
        }
        p.setPen(Qt::NoPen);
        p.setBrush(mapGlass());
        p.drawEllipse(stopR);
        drawMdi(p, QRectF(stopR).adjusted(sb / 4.0, sb / 4.0, -sb / 4.0, -sb / 4.0), QStringLiteral("close"), QColor(235, 75, 60));
        m_navButtons.append({stopR.adjusted(-8, -4, 8, 4), QStringLiteral("stopnav"), QString()}); // easier to hit
        // below it: keep this destination as a favourite (once; renamed on the phone)
        bool destIsFav = m_navDestTitle.isEmpty();
        for (const auto &fv : m_favorites) if (fv.first == m_navDestTitle || fv.second == m_navDestTitle) destIsFav = true;
        if (!destIsFav) {
            const QRect favR = stopR.translated(0, sb + gap);
            p.setPen(Qt::NoPen);
            p.setBrush(mapGlass());
            p.drawEllipse(favR);
            drawMdi(p, QRectF(favR).adjusted(sb / 4.0, sb / 4.0, -sb / 4.0, -sb / 4.0), QStringLiteral("star"), c.accent);
            m_navButtons.append({favR.adjusted(-8, -4, 8, 4), QStringLiteral("savedest"), QString()});
        }
        return;
    }
    // No route: "Ziel" (choose destination) and, if Pure Maps has one, start.
    // Driver sits left: buttons top left. While driving it fades out until a
    // hand comes near the display (car's proximity sensor); it stays tappable.
    const double op = controlsOpacity();
    if (op > 0.01) {
        p.save();
        p.setOpacity(op);
        button(QRect(area.left() + pad, area.top() + pad, bar * 3, bar), QStringLiteral("choose"),
               QStringLiteral("Ziel"), c.accent, onAccent());
        p.restore();
    } else {
        m_navButtons.append({QRect(area.left() + pad, area.top() + pad, bar * 3, bar), QStringLiteral("choose"), QString()});
    }
    if (m_nav.app && m_nav.hasRoute)
        button(QRect(area.left() + pad * 2 + bar * 3, area.top() + pad, bar * 6, bar), QStringLiteral("start"),
               QStringLiteral("Navigation starten"), QColor(40, 170, 80), Qt::white);
}

void CarScreen::drawNavChoose(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    QFont f = p.font();
    m_navButtons.clear();
    auto button = [&](const QRect &r, const QString &kind, const QString &value, const QString &label,
                      const QColor &bg, const QColor &fg, int px) {
        p.setPen(Qt::NoPen);
        p.setBrush(bg);
        p.drawRoundedRect(r, kCorner, kCorner);
        f.setPixelSize(px);
        f.setBold(true);
        p.setFont(f);
        p.setPen(fg);
        p.drawText(r.adjusted(8, 0, -8, 0), Qt::AlignCenter | Qt::TextWordWrap, label);
        m_navButtons.append({r, kind, value});
    };
    auto line = [&](const QRect &r, const QString &text, const QColor &col, int px, bool bold) {
        f.setPixelSize(px);
        f.setBold(bold);
        p.setFont(f);
        p.setPen(col);
        drawFit(p, r, Qt::AlignLeft | Qt::AlignVCenter, text);
    };
    const int px = bar * 2 / 5;

    if (m_navView == 1) {
        // Keyboard (only when standing)
        const QRect field(body.left(), body.top(), body.width(), bar);
        p.setPen(QPen(c.accent, 2));
        p.setBrush(c.panel);
        p.drawRoundedRect(field, kCorner, kCorner);
        line(field.adjusted(14, 0, -14, 0), m_navInput.isEmpty() ? ((m_page == Music && m_musicKb) || (m_page == VideoPage && m_videoKb) ? m_kbHint : QStringLiteral("Adresse oder Ort")) : m_navInput + QStringLiteral("|"),
             m_navInput.isEmpty() ? c.dim : c.text, px, false);
        const QRect keys(body.left(), field.bottom() + 8, body.width(), body.bottom() - field.bottom() - 8);
        if (!m_parked) {
            line(QRect(keys.left(), keys.top(), keys.width(), bar), QStringLiteral("Eingabe nur im Stand (Gang P)."), c.dim, px, true);
            button(QRect(keys.left(), keys.bottom() - bar, keys.width() / 3, bar), QStringLiteral("cancel"), QString(),
                   QStringLiteral("Abbrechen"), c.panel, c.text, px);
            return;
        }
        const QStringList rows = {QStringLiteral("1234567890"), QStringLiteral("QWERTZUIOPÜ"),
                                  QStringLiteral("ASDFGHJKLÖÄ"), QStringLiteral("YXCVBNMß,.-")};
        const int rowH = (keys.height() - 4 * 6) / 5;
        for (int r = 0; r < rows.size(); ++r) {
            const QString row = rows[r];
            const int kw = (keys.width() - 10 * 5) / 11;
            const int x0 = keys.left() + (keys.width() - (row.size() * kw + (row.size() - 1) * 5)) / 2;
            for (int i = 0; i < row.size(); ++i)
                button(QRect(x0 + i * (kw + 5), keys.top() + r * (rowH + 6), kw, rowH), QStringLiteral("key"),
                       QString(row[i]), QString(row[i]), c.panel, c.text, qMin(px, rowH / 2));
        }
        const int y = keys.top() + 4 * (rowH + 6);
        const int w4 = (keys.width() - 3 * 6) / 4;
        button(QRect(keys.left(), y, w4, rowH), QStringLiteral("cancel"), QString(), QStringLiteral("Abbrechen"), c.panel, c.text, qMin(px, rowH / 2));
        button(QRect(keys.left() + (w4 + 6), y, w4, rowH), QStringLiteral("key"), QStringLiteral(" "), QStringLiteral("Leerzeichen"), c.panel, c.text, qMin(px, rowH / 2));
        {
            const QRect bk(keys.left() + 2 * (w4 + 6), y, w4, rowH);
            button(bk, QStringLiteral("backspace"), QString(), QString(), c.panel, c.text, qMin(px, rowH / 2));
            const int is = rowH * 3 / 5;
            drawMdi(p, QRectF(bk.center().x() - is / 2.0, bk.center().y() - is / 2.0, is, is), QStringLiteral("backspace"), c.text);
        }
        button(QRect(keys.left() + 3 * (w4 + 6), y, w4, rowH), QStringLiteral("search"), m_navInput, QStringLiteral("Suchen"),
               c.accent, onAccent(), qMin(px, rowH / 2));
        return;
    }

    if (m_navView == 3) {
        // Search results, 4 per page
        if (m_searching || m_results.isEmpty()) {
            drawEmpty(p, body, m_searching ? QStringLiteral("Suche läuft") : m_resultNote);
            return;
        }
        const int per = 4;
        const int pages = (m_results.size() + per - 1) / per;
        m_resultPage = qBound(0, m_resultPage, pages - 1);
        QRect upR, downR;
        const QRect list = pagerColumn(body, &upR, &downR);
        const int rh = (list.height() - 3 * 8) / per;
        for (int k = 0; k < per && m_resultPage * per + k < m_results.size(); ++k) {
            const int idx = m_resultPage * per + k;
            const GeoResult &g = m_results[idx];
            const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, kCorner, kCorner);
            const int mi = rh / 2;
            int textRight = -16;
            if (m_fuelList) {
                // fuel stations: "Ziel" (final stop) and, with a route running, "Stopp" (on the way)
                const int bw = rh * 3 / 2, bh = rh - 14;
                const bool via = m_nav.running && m_nav.app;
                QRect zr(r.right() - 8 - bw, r.top() + 7, bw, bh);
                QRect sr = zr.translated(-(bw + 8), 0);
                auto small = [&](const QRect &b, const QString &kind, const QString &label, const QColor &bg, const QColor &fg) {
                    p.setPen(Qt::NoPen);
                    p.setBrush(bg);
                    p.drawRoundedRect(b, kCorner, kCorner);
                    QFont bf = f;
                    bf.setPixelSize(qMin(px, bh * 2 / 5));
                    bf.setBold(true);
                    p.setFont(bf);
                    p.setPen(fg);
                    p.drawText(b, Qt::AlignCenter, label);
                    m_navButtons.append({b, kind, QString::number(idx)});
                };
                small(zr, QStringLiteral("pick"), QStringLiteral("Ziel"), c.accent, onAccent());
                if (via) small(sr, QStringLiteral("via"), QStringLiteral("+ Stopp"), c.panelPressed, c.text);
                textRight = -(16 + bw + 8 + (via ? bw + 8 : 0));
            }
            drawMdi(p, QRectF(r.left() + 12, r.center().y() - mi / 2.0, mi, mi),
                    m_fuelList ? QStringLiteral("fuel") : QStringLiteral("marker"), c.accent);
            line(r.adjusted(24 + mi, 4, textRight, -rh / 2), g.title, c.text, qMin(px, rh / 3), true);
            line(r.adjusted(24 + mi, rh / 2, textRight, -4), g.region, c.dim, qMin(bar * 3 / 10, rh / 3), false);
            m_navButtons.append({r, QStringLiteral("pick"), QString::number(idx)});
        }
        {
            drawPager(p, upR, true, m_resultPage > 0);
            drawPager(p, downR, false, m_resultPage + 1 < pages);
            m_navButtons.append({upR, QStringLiteral("rpage"), QStringLiteral("-1")});
            m_navButtons.append({downR, QStringLiteral("rpage"), QStringLiteral("1")});
        }
        return;
    }

    if (m_navView == 2) {
        // Contacts with a postal address, 4 per page
        QVector<QPair<QString, QString>> items; // name, address
        for (const PhoneContact &k : m_contacts)
            for (const QString &a : k.addresses) items.append(qMakePair(k.name, a));
        if (items.isEmpty()) {
            line(QRect(body.left(), body.top(), body.width(), bar), QStringLiteral("Kein Kontakt mit Adresse."), c.dim, px, true);
            return;
        }
        const int per = 4;
        const int pages = (items.size() + per - 1) / per;
        m_navContactPage = qBound(0, m_navContactPage, pages - 1);
        QRect upR, downR;
        const QRect list = pagerColumn(body, &upR, &downR);
        const int rh = (list.height() - 3 * 8) / per;
        for (int k = 0; k < per && m_navContactPage * per + k < items.size(); ++k) {
            const auto &it = items[m_navContactPage * per + k];
            const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, kCorner, kCorner);
            line(r.adjusted(16, 4, -16, -rh / 2), it.first, c.text, qMin(px, rh / 3), true);
            line(r.adjusted(16, rh / 2, -16, -4), it.second, c.dim, qMin(bar * 3 / 10, rh / 3), false);
            m_navButtons.append({r, QStringLiteral("dest"), it.second});
        }
        {
            drawPager(p, upR, true, m_navContactPage > 0);
            drawPager(p, downR, false, m_navContactPage + 1 < pages);
            m_navButtons.append({upR, QStringLiteral("cpage"), QStringLiteral("-1")});
            m_navButtons.append({downR, QStringLiteral("cpage"), QStringLiteral("1")});
        }
        return;
    }

    // Choose: status / start, Home, Work, Address, Contacts, recent destinations
    int y = body.top();
    const QColor green(40, 170, 80);
    if (m_nav.app && m_nav.hasRoute) {
        button(QRect(body.left(), y, body.width(), bar * 3 / 2), QStringLiteral("start"), QString(),
               QStringLiteral("Route bereit – Navigation starten"), green, Qt::white, px);
        y += bar * 3 / 2 + 10;
    } else {
        const QString hint = !m_nav.app ? QStringLiteral("Pure Maps läuft nicht – Ziel wählen startet es.")
                             : m_navSearchSent ? QStringLiteral("Am Telefon in Pure Maps „Navigieren“ antippen, dann hier starten.")
                                               : QStringLiteral("Ziel wählen:");
        f.setPixelSize(px);
        f.setBold(false);
        p.setFont(f);
        p.setPen(m_navSearchSent ? c.accent : c.dim);
        p.drawText(QRect(body.left(), y, body.width(), bar), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, hint);
        y += bar + 6;
    }
    const int gap = 10;
    const int w = (body.width() - 4 * gap) / 5;
    const int bh = bar * 3 / 2;
    auto iconButton = [&](const QRect &r, const QString &kind, const QString &value, const QString &label,
                          const QString &icon, bool enabled) {
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
        const int is = r.height() * 2 / 5;
        drawMdi(p, QRectF(r.center().x() - is / 2.0, r.top() + r.height() / 8, is, is), icon, enabled ? c.accent : c.dim);
        f.setPixelSize(qMin(px, r.height() / 4));
        f.setBold(true);
        p.setFont(f);
        p.setPen(enabled ? c.text : c.dim);
        drawFit(p, QRect(r.left() + 6, r.top() + r.height() / 8 + is + 2, r.width() - 12, r.bottom() - (r.top() + r.height() / 8 + is + 2)),
                Qt::AlignCenter, label);
        m_navButtons.append({r, kind, value});
    };
    const int bh2 = bh * 4 / 3;
    iconButton(QRect(body.left(), y, w, bh2), QStringLiteral("home"), m_home, QStringLiteral("Zuhause"), QStringLiteral("home"), !m_home.isEmpty());
    iconButton(QRect(body.left() + (w + gap), y, w, bh2), QStringLiteral("work"), m_work, QStringLiteral("Arbeit"), QStringLiteral("work"), !m_work.isEmpty());
    iconButton(QRect(body.left() + 2 * (w + gap), y, w, bh2), QStringLiteral("keyboard"), QString(), QStringLiteral("Adresse"),
               QStringLiteral("keyboard"), m_parked);
    iconButton(QRect(body.left() + 3 * (w + gap), y, w, bh2), QStringLiteral("contacts"), QString(), QStringLiteral("Kontakte"),
               QStringLiteral("account"), true);
    iconButton(QRect(body.left() + 4 * (w + gap), y, w, bh2), QStringLiteral("fuel"), QString(), QStringLiteral("Tanken"),
               QStringLiteral("fuel"), true);
    y += bh2 - bh;
    y += bh + 10;
    // Favourites, then recent destinations
    const int rh = qMax(bar * 4 / 5, 40);
    for (int fi = 0; fi < m_favorites.size(); ++fi) {
        if (y + rh > body.bottom()) break;
        const QRect r(body.left(), y, body.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
        drawMdi(p, QRectF(r.left() + 12, r.center().y() - rh * 0.3, rh * 0.6, rh * 0.6), QStringLiteral("star"), c.accent);
        const QRect tr = r.adjusted(16 + int(rh * 0.6) + 8, 0, -16, 0);
        f.setPixelSize(px);
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        const int nw = qMin(tr.width() / 2, QFontMetrics(f).width(m_favorites[fi].first) + 16);
        drawFit(p, QRect(tr.left(), tr.top(), nw, tr.height()), Qt::AlignLeft | Qt::AlignVCenter, m_favorites[fi].first);
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        drawFit(p, tr.adjusted(nw, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, m_favorites[fi].second);
        m_navButtons.append({r, QStringLiteral("fav"), QString::number(fi)});
        y += rh + 8;
    }
    for (const QString &d : m_recentDest) {
        bool isFav = false;
        for (const auto &fv : m_favorites) if (fv.second == d || fv.first == d) isFav = true;
        if (isFav) continue;
        if (y + rh > body.bottom()) break;
        const QRect r(body.left(), y, body.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
        drawMdi(p, QRectF(r.left() + 12, r.center().y() - rh * 0.3, rh * 0.6, rh * 0.6), QStringLiteral("history"), c.dim);
        line(r.adjusted(16 + int(rh * 0.6) + 8, 0, -16, 0), d, c.text, px, false);
        m_navButtons.append({r, QStringLiteral("dest"), d});
        y += rh + 8;
    }
}

// Menu "Fahrzeug wählen": every vehicle turns on its tile, a tap makes it the own one
void CarScreen::drawVehicles(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int perPage = 6, pages = (Vehicles::count() + perPage - 1) / perPage, gap = uiGap();
    m_vehiclePage = qBound(0, m_vehiclePage, pages - 1);
    QRect up, down;
    const QRect area = pagerColumn(body, &up, &down);
    drawPager(p, up, true, m_vehiclePage > 0);
    drawPager(p, down, false, m_vehiclePage < pages - 1);
    m_navButtons.append({up, QStringLiteral("vpage"), QStringLiteral("-1")});
    m_navButtons.append({down, QStringLiteral("vpage"), QStringLiteral("1")});
    const int w = (area.width() - 2 * gap) / 3, h = (area.height() - gap) / 2;
    const double t = (QDateTime::currentMSecsSinceEpoch() % 3600000) / 1000.0;
    QFont f = p.font();
    f.setPixelSize(m_safe.height() / 24);
    f.setBold(true);
    for (int i = 0; i < perPage; ++i) {
        const int n = m_vehiclePage * perPage + i;
        if (n >= Vehicles::count()) break;
        const int kind = Vehicles::atPlace(n);
        const QRect r(area.left() + (i % 3) * (w + gap), area.top() + (i / 3) * (h + gap), w, h);
        const bool mine = m_map && m_map->marker() == kind;
        p.setPen(mine ? QPen(c.accent, 4) : QPen(Qt::NoPen));
        p.setBrush(c.panel);
        p.drawRoundedRect(mine ? r.adjusted(2, 2, -2, -2) : r, kCorner, kCorner);
        const int th = m_safe.height() / 14;
        const double s = qMin(w / 74.0, (h - th) / 52.0);
        p.save();
        p.setClipRect(r.adjusted(4, 4, -4, -4)); // the headlights reach further than the tile
        Vehicles::draw(p, kind, QTransform(s, 0, 0, s * 0.5, r.center().x(), r.top() + (h - th) * 0.68), 1, std::fmod(t * 40 + i * 25, 360), t, !lightUi());
        p.restore();
        p.setFont(f);
        p.setPen(mine ? c.accent : c.text);
        drawFit(p, QRect(r.left() + 8, r.bottom() - th - 4, w - 16, th), Qt::AlignCenter, Vehicles::name(kind));
        m_navButtons.append({r, QStringLiteral("vehicle"), QString::number(kind)});
    }
}

void CarScreen::navButtonTapped(const NavButton &b)
{
    if (b.kind.startsWith(QStringLiteral("media:"))) {
        emit mediaCommand(b.kind.mid(6));
        return;
    }
    if (b.kind.startsWith(QStringLiteral("radio:"))) {
        emit carRadioCommand(b.kind.mid(6));
        return;
    }
    if (b.kind == QLatin1String("openradio")) {
        m_page = CarRadioPage;
        return;
    }
    if (b.kind == QLatin1String("openmusic")) {
        m_page = Music;
        return;
    }
    if (b.kind == QLatin1String("stopnav")) {
        emit navStop();
        return;
    }
    if (b.kind == QLatin1String("vehicles")) {
        m_navChoosing = true;
        m_navView = 4;
        m_vehiclePage = 0;
        for (int i = 0; i < Vehicles::count(); ++i)
            if (Vehicles::atPlace(i) == m_map->marker()) m_vehiclePage = i / 6;
    } else if (b.kind == QLatin1String("vpage")) {
        m_vehiclePage += b.value.toInt(); // drawVehicles keeps it in range
    } else if (b.kind == QLatin1String("vehicle")) {
        m_navView = 0;
        m_navChoosing = false; // back on the map: there it is
        emit settingPicked(QStringLiteral("map/marker"), b.value.toInt());
    } else if (b.kind == QLatin1String("choose")) {
        m_navChoosing = true;
        m_navView = 0;
    } else if (b.kind == QLatin1String("start")) {
        emit navStart();
    } else if (b.kind == QLatin1String("home") || b.kind == QLatin1String("work") || b.kind == QLatin1String("dest")) {
        if (b.value.isEmpty()) {
            showNotification(QStringLiteral("Navigation"), b.kind == QLatin1String("home") ? QStringLiteral("Zuhause nicht festgelegt")
                                                                                          : QStringLiteral("Arbeit nicht festgelegt"),
                             QStringLiteral("Am Telefon: SailAuto → Ziele"));
            return;
        }
        m_navView = 3;
        m_searching = true;
        m_fuelList = false;
        emit navSearch(b.value);
    } else if (b.kind == QLatin1String("fuel")) {
        openFuel();
    } else if (b.kind == QLatin1String("savedest")) {
        emit navSaveDest();
    } else if (b.kind == QLatin1String("fav")) {
        m_navView = 3;
        m_searching = true;
        m_fuelList = false;
        emit navFavorite(b.value.toInt());
    } else if (b.kind == QLatin1String("keyboard")) {
        m_navView = 1;
    } else if (b.kind == QLatin1String("contacts")) {
        m_navView = 2;
        m_navContactPage = 0;
    } else if (b.kind == QLatin1String("via")) {
        m_navView = 0;
        m_navChoosing = false;
        m_navSearchSent = true;
        emit navVia(b.value.toInt());
    } else if (b.kind == QLatin1String("pick")) {
        m_navView = 0;
        m_navChoosing = false;
        m_navSearchSent = true;
        emit navPick(b.value.toInt());
    } else if (b.kind == QLatin1String("rpage")) {
        m_resultPage += b.value.toInt();
    } else if (b.kind == QLatin1String("cpage")) {
        m_navContactPage += b.value.toInt();
    } else if (b.kind == QLatin1String("key")) {
        if (m_navInput.size() < 80) m_navInput += b.value;
    } else if (b.kind == QLatin1String("backspace")) {
        m_navInput.chop(1);
    } else if (b.kind == QLatin1String("cancel")) {
        m_navView = 0;
    } else if (b.kind == QLatin1String("search")) {
        const QString t = m_navInput.trimmed();
        if (t.isEmpty()) return;
        m_navView = 3;
        m_searching = true;
        m_navInput.clear();
        m_fuelList = false;
        emit navSearch(t);
    }
}

void CarScreen::openFuel()
{
    m_page = Navigation;
    m_navChoosing = true;
    m_navView = 3;
    m_fuelList = true;
    m_results.clear();
    m_searching = true;
    m_resultNote = QStringLiteral("Keine Tankstelle gefunden");
    m_resultPage = 0;
    emit navFuel();
}
