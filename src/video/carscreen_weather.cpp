// CarScreen: weather page and icons
#include "carscreen.h"
#include "carscreen_p.h"

#include <QColor>
#include <QDateTime>
#include <QFont>
#include <QFontMetrics>
#include <QLatin1Char>
#include <QLatin1String>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QtMath>

// Weather app: tabs "Jetzt", "Stunden", "7 Tage", "Route"
static QColor warnColor(int level)
{
    return level >= 3 ? QColor(190, 40, 40) : level == 2 ? QColor(215, 110, 20) : QColor(205, 165, 0);
}

void CarScreen::openWeather(int tab)
{
    m_page = WeatherPage;
    m_wxWarnOpen = false;
    m_wxTab = qBound(0, tab, 3);
}

void CarScreen::drawWeatherIcon(QPainter &p, const QRectF &r, int code, bool day) const
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    const double u = r.width();
    const QColor sun(250, 200, 50), cloud = lightUi() ? QColor(150, 160, 178) : m_night ? QColor(170, 176, 190) : QColor(225, 230, 240);
    const QColor rain(90, 170, 250), snow(240, 245, 255), bolt(250, 210, 60);
    auto drawSun = [&](const QPointF &c, double rad) {
        p.setPen(QPen(sun, qMax(1.5, u / 18), Qt::SolidLine, Qt::RoundCap));
        for (int i = 0; i < 8; ++i) {
            const double a = i * M_PI / 4;
            p.drawLine(c + QPointF(std::cos(a), std::sin(a)) * rad * 1.35, c + QPointF(std::cos(a), std::sin(a)) * rad * 1.8);
        }
        p.setPen(Qt::NoPen);
        p.setBrush(sun);
        p.drawEllipse(c, rad, rad);
    };
    auto drawMoon = [&](const QPointF &c, double rad) {
        QPainterPath m;
        m.addEllipse(c, rad, rad);
        QPainterPath cut;
        cut.addEllipse(c + QPointF(rad * 0.55, -rad * 0.35), rad * 0.9, rad * 0.9);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(235, 225, 160));
        p.drawPath(m.subtracted(cut));
    };
    auto drawCloud = [&](const QPointF &o, double s) {
        p.setPen(Qt::NoPen);
        p.setBrush(cloud);
        p.drawEllipse(QRectF(o.x(), o.y() + s * 0.25, s * 0.55, s * 0.45));
        p.drawEllipse(QRectF(o.x() + s * 0.25, o.y(), s * 0.55, s * 0.6));
        p.drawEllipse(QRectF(o.x() + s * 0.5, o.y() + s * 0.2, s * 0.5, s * 0.5));
        p.drawRoundedRect(QRectF(o.x() + s * 0.1, o.y() + s * 0.35, s * 0.85, s * 0.35), s * 0.15, s * 0.15);
    };
    const QPointF c = r.center();
    if (code == 0) {
        if (day) drawSun(c, u * 0.22); else drawMoon(c, u * 0.3);
    } else if (code <= 2) {
        if (day) drawSun(QPointF(r.left() + u * 0.38, r.top() + u * 0.36), u * 0.16);
        else drawMoon(QPointF(r.left() + u * 0.38, r.top() + u * 0.36), u * 0.2);
        drawCloud(QPointF(r.left() + u * 0.18, r.top() + u * 0.38), u * 0.78);
    } else if (code == 45 || code == 48) {
        p.setPen(QPen(cloud, qMax(2.0, u / 10), Qt::SolidLine, Qt::RoundCap));
        for (int i = 0; i < 3; ++i)
            p.drawLine(QPointF(r.left() + u * (0.15 + 0.08 * (i % 2)), r.top() + u * (0.35 + 0.18 * i)),
                       QPointF(r.right() - u * (0.15 + 0.08 * ((i + 1) % 2)), r.top() + u * (0.35 + 0.18 * i)));
    } else {
        drawCloud(QPointF(r.left() + u * 0.08, r.top() + u * 0.12), u * 0.84);
        const bool isSnow = (code >= 71 && code <= 77) || code == 85 || code == 86;
        const bool isRain = (code >= 51 && code <= 67) || (code >= 80 && code <= 82);
        if (isRain || isSnow) {
            for (int i = 0; i < 3; ++i) {
                const QPointF d(r.left() + u * (0.3 + 0.2 * i), r.top() + u * 0.78);
                if (isSnow) {
                    p.setPen(Qt::NoPen);
                    p.setBrush(snow);
                    p.drawEllipse(d, u * 0.05, u * 0.05);
                } else {
                    p.setPen(QPen(rain, qMax(1.5, u / 16), Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(d, d + QPointF(-u * 0.06, u * 0.14));
                }
            }
        } else if (code >= 95) {
            p.setPen(Qt::NoPen);
            p.setBrush(bolt);
            QPolygonF b({QPointF(c.x() + u * 0.05, r.top() + u * 0.58), QPointF(c.x() - u * 0.12, r.top() + u * 0.82),
                         QPointF(c.x(), r.top() + u * 0.82), QPointF(c.x() - u * 0.06, r.bottom()),
                         QPointF(c.x() + u * 0.14, r.top() + u * 0.74), QPointF(c.x() + u * 0.02, r.top() + u * 0.74)});
            p.drawPolygon(b);
        }
    }
    p.restore();
}

void CarScreen::drawWeatherPage(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    const int pad = padding();
    const QColor rainCol(74, 163, 255), warmCol(255, 170, 60);
    QFont f = p.font();
    auto font = [&](int px, bool bold) {
        f.setPixelSize(qMax(9, px));
        f.setBold(bold);
        p.setFont(f);
    };
    auto card = [&](const QRect &r, const QColor &col) {
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawRoundedRect(r, kCorner, kCorner);
    };
    m_wxWarnRect = QRect();
    // Tabs
    const int th = bar * 4 / 5;
    const QRect tabs(body.left(), body.top(), qMin(body.width() * 17 / 25, bar * 10), th);
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(tabs, th / 2.0, th / 2.0);
    static const char *tabText[] = {"Jetzt", "Stunden", "7 Tage", "Route"};
    font(bar * 7 / 20, true);
    for (int k = 0; k < 4; ++k) {
        m_wxTabs[k] = QRect(tabs.left() + k * tabs.width() / 4, tabs.top(), tabs.width() / 4, th);
        if (k == m_wxTab) {
            p.setPen(Qt::NoPen);
            p.setBrush(c.accent);
            p.drawRoundedRect(m_wxTabs[k].adjusted(3, 3, -3, -3), (th - 6) / 2.0, (th - 6) / 2.0);
        }
        p.setPen(k == m_wxTab ? onAccent() : (k == 3 && !m_routeWx.valid ? c.dim : c.text));
        drawFit(p, m_wxTabs[k].adjusted(4, 0, -4, 0), Qt::AlignCenter, QString::fromUtf8(tabText[k]));
    }
    // Right of the tabs: where / what
    font(th * 7 / 20, false);
    p.setPen(c.dim);
    QString info;
    if (m_wxTab == 3 && m_routeWx.valid && !m_routeWx.points.isEmpty())
        info = QStringLiteral("Ankunft %1").arg(m_routeWx.points.last().eta.toString(QStringLiteral("HH:mm")));
    else if (m_wxTab != 0 && m_weather.valid && m_weather.fetched.secsTo(QDateTime::currentDateTime()) > 40 * 60)
        info = QStringLiteral("Stand ") + m_weather.fetched.toString(QStringLiteral("HH:mm")); // no news for long: say so on every tab
    else if (m_wxTab == 1)
        info = QStringLiteral("━ Temp.  ┅ gefühlt  ▮ Regen");
    else if (m_wxTab == 2 && !m_weather.models.isEmpty())
        info = QStringLiteral("Vergleich: ") + m_weather.models.join(QStringLiteral(" · "));
    else if (m_weather.valid)
        info = (m_weather.place.isEmpty() ? QString() : m_weather.place + QStringLiteral(" · "))
               + QStringLiteral("Stand ") + m_weather.fetched.toString(QStringLiteral("HH:mm"));
    drawFit(p, QRect(tabs.right() + pad, tabs.top(), body.right() - tabs.right() - pad, th), Qt::AlignRight | Qt::AlignVCenter, info);
    QRect area(body.left(), tabs.bottom() + pad * 3 / 4, body.width(), body.bottom() - tabs.bottom() - pad * 3 / 4);

    if (!m_weather.valid && m_wxTab != 3) {
        drawEmpty(p, area, QStringLiteral("Noch kein Wetter.\nBraucht die Position des Autos und Internet."));
        return;
    }
    const WeatherData &w = m_weather;

    if (m_wxTab == 0) {
        // Warning bar (tap: details)
        if (!w.warnings.isEmpty()) {
            const WeatherWarning &ww = w.warnings.first();
            const QRect wr(area.left(), area.top(), area.width(), bar * 3 / 5);
            m_wxWarnRect = wr;
            card(wr, warnColor(ww.level));
            p.setPen(ww.level == 1 ? QColor(20, 20, 20) : QColor(255, 255, 255));
            font(wr.height() * 9 / 20, true);
            const QDateTime now = QDateTime::currentDateTime();
            const QString when = ww.start <= now ? QStringLiteral("bis %1").arg(weatherWhen(ww.end))
                                                 : QStringLiteral("ab %1").arg(weatherWhen(ww.start));
            QString t = QStringLiteral("⚠ ") + ww.title() + QStringLiteral(" · ") + when;
            if (w.warnings.size() > 1) t += QStringLiteral(" · +%1 weitere").arg(w.warnings.size() - 1);
            drawFit(p, wr.adjusted(pad, 0, -pad, 0), Qt::AlignLeft | Qt::AlignVCenter, t);
            area.setTop(wr.bottom() + pad / 2);
        }
        if (m_wxWarnOpen && !w.warnings.isEmpty()) { // warning details instead of the tiles
            const QRect dr = area;
            card(dr, c.panel);
            QString text;
            for (const WeatherWarning &ww : w.warnings) {
                text += ww.title() + QStringLiteral(": ") + weatherWhen(ww.start) + QStringLiteral(" – ")
                        + weatherWhen(ww.end) + QLatin1Char('\n');
                if (!ww.text.isEmpty()) text += ww.text + QLatin1Char('\n');
                if (!ww.impacts.isEmpty() && w.warnings.size() <= 2) text += ww.impacts + QLatin1Char('\n');
                if (!ww.advice.isEmpty() && w.warnings.size() == 1) text += ww.advice + QLatin1Char('\n');
                text += QLatin1Char('\n');
            }
            text += QStringLiteral("Quelle: GeoSphere Austria");
            p.setPen(c.text);
            font(bar * 7 / 20, false);
            p.drawText(dr.adjusted(pad, pad / 2, -pad, -pad / 2), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, text);
            return;
        }
        // Left: now
        const QRect left(area.left(), area.top(), area.width() * 34 / 100, area.height());
        card(left, c.panel);
        const int is = qMin(left.width() * 2 / 5, left.height() / 3);
        drawWeatherIcon(p, QRectF(left.left() + pad, left.top() + pad / 2, is, is), w.code, w.day);
        font(qMin(left.height() / 4, left.width() / 3), true);
        p.setPen(c.text);
        const QRect tempR(left.left() + pad, left.top() + is + pad / 2, left.width() - 2 * pad, left.height() / 4 + pad);
        p.drawText(tempR, Qt::AlignLeft | Qt::AlignVCenter, QString::number(qRound(w.temp)) + QStringLiteral("°"));
        font(bar * 2 / 5, true);
        const int restTop = tempR.bottom();
        const int lineH = (left.bottom() - pad / 2 - restTop) / 2;
        drawFit(p, QRect(left.left() + pad, restTop, left.width() - 2 * pad, lineH), Qt::AlignLeft | Qt::AlignVCenter,
                WeatherClient::describe(w.code));
        font(bar * 3 / 10, false);
        p.setPen(c.dim);
        QString sub;
        if (w.feels > -999) sub = QStringLiteral("gefühlt %1°").arg(qRound(w.feels));
        if (!w.days.isEmpty())
            sub += (sub.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("↑%1° ↓%2°").arg(qRound(w.days[0].max)).arg(qRound(w.days[0].min));
        drawFit(p, QRect(left.left() + pad, restTop + lineH, left.width() - 2 * pad, lineH), Qt::AlignLeft | Qt::AlignVCenter, sub);
        // Right top: rain in the next 2 hours
        const QRect right(left.right() + pad, area.top(), area.right() - left.right() - pad, area.height());
        const QRect rainR(right.left(), right.top(), right.width(), right.height() * 36 / 100);
        card(rainR, c.panel);
        font(bar * 9 / 40, true);
        p.setPen(c.dim);
        p.drawText(rainR.adjusted(pad, pad / 3, -pad, 0), Qt::AlignLeft | Qt::AlignTop, QStringLiteral("NIEDERSCHLAG NÄCHSTE 2 STUNDEN"));
        const int labelH = QFontMetrics(f).height();
        const int sentH = bar * 2 / 5;
        const QRect bars(rainR.left() + pad, rainR.top() + pad / 3 + labelH + 2, rainR.width() - 2 * pad,
                         rainR.height() - labelH - sentH - pad);
        if (!w.rain15.isEmpty()) {
            double mx = 1.0; // mm per 15 min; 1 mm = heavy
            for (double v : w.rain15) mx = qMax(mx, v);
            const int n = w.rain15.size();
            const double bw = double(bars.width()) / n;
            p.setPen(Qt::NoPen);
            p.setBrush(rainCol);
            for (int i = 0; i < n; ++i) {
                const double hgt = qMax(2.0, bars.height() * qMin(1.0, w.rain15[i] / mx));
                p.drawRect(QRectF(bars.left() + i * bw + 2, bars.bottom() - hgt, bw - 4, hgt));
            }
            font(bar * 9 / 40, false);
            p.setPen(c.dim);
            p.drawText(QRect(bars.left(), bars.bottom() - labelH, bars.width(), labelH), Qt::AlignRight | Qt::AlignTop,
                       w.rain15Start.addSecs(n * 15 * 60).toString(QStringLiteral("HH:mm")));
        }
        font(sentH * 3 / 4, true);
        p.setPen(c.text);
        drawFit(p, QRect(rainR.left() + pad, rainR.bottom() - sentH - pad / 4, rainR.width() - 2 * pad, sentH),
                Qt::AlignLeft | Qt::AlignVCenter, w.rainSentence());
        // Right bottom: 8 tiles
        const QRect grid(right.left(), rainR.bottom() + pad / 2, right.width(), right.bottom() - rainR.bottom() - pad / 2);
        static const char *dirs[] = {"N", "NO", "O", "SO", "S", "SW", "W", "NW"};
        auto aqiText = [](double a) {
            return a <= 20 ? QStringLiteral("sehr gut") : a <= 40 ? QStringLiteral("gut") : a <= 60 ? QStringLiteral("mittel")
                 : a <= 80 ? QStringLiteral("schlecht") : QStringLiteral("sehr schlecht");
        };
        auto uvText = [](double u) {
            return u < 3 ? QStringLiteral("niedrig") : u < 6 ? QStringLiteral("mittel") : u < 8 ? QStringLiteral("hoch") : QStringLiteral("sehr hoch");
        };
        struct Tile { QString label, value, sub; QColor tint; };
        const QString dash = QStringLiteral("–");
        QVector<Tile> tiles;
        tiles.append({QStringLiteral("WIND"), w.wind >= 0 ? QStringLiteral("%1 km/h").arg(qRound(w.wind)) : dash,
                      (w.gusts >= 0 ? QStringLiteral("Böen %1").arg(qRound(w.gusts)) : QString())
                          + (w.windDir >= 0 ? QStringLiteral(" · ") + QString::fromLatin1(dirs[int((w.windDir + 22.5) / 45) % 8]) : QString()),
                      w.gusts >= 60 ? warnColor(2) : QColor()});
        tiles.append({QStringLiteral("FEUCHTE"), w.humidity >= 0 ? QStringLiteral("%1 %").arg(qRound(w.humidity)) : dash,
                      w.dew > -999 ? QStringLiteral("Taupunkt %1°").arg(qRound(w.dew)) : QString(), QColor()});
        tiles.append({QStringLiteral("SICHT"), w.visibility >= 0 ? (w.visibility >= 10000 ? QStringLiteral("> 10 km")
                                                                   : w.visibility >= 1000 ? QStringLiteral("%1 km").arg(qRound(w.visibility / 1000))
                                                                                          : QStringLiteral("%1 m").arg(qRound(w.visibility / 50) * 50)) : dash,
                      w.visibility >= 0 && w.visibility < 1000 ? QStringLiteral("Nebel!") : w.visibility >= 0 && w.visibility < 5000 ? QStringLiteral("dunstig") : QStringLiteral("klar"),
                      w.visibility >= 0 && w.visibility < 1000 ? warnColor(1) : QColor()});
        tiles.append({QStringLiteral("DRUCK"), w.pressure > 0 ? QString::number(qRound(w.pressure)) : dash,
                      w.pressureTrend <= -1.5 ? QStringLiteral("fällt ↘") : w.pressureTrend >= 1.5 ? QStringLiteral("steigt ↗") : QStringLiteral("gleich →"), QColor()});
        tiles.append({QStringLiteral("UV"), w.uv >= 0 ? QString::number(qRound(w.uv)) : dash, w.uv >= 0 ? uvText(w.uv) : QString(), QColor()});
        tiles.append({QStringLiteral("LUFT"), w.aqi >= 0 ? QString::number(qRound(w.aqi)) : dash, w.aqi >= 0 ? aqiText(w.aqi) : QStringLiteral("keine Daten"), QColor()});
        tiles.append({QStringLiteral("SONNE"), w.sunrise.isValid() ? QStringLiteral("↑ ") + w.sunrise.toString(QStringLiteral("HH:mm")) : dash,
                      w.sunset.isValid() ? QStringLiteral("↓ ") + w.sunset.toString(QStringLiteral("HH:mm")) : QString(), QColor()});
        tiles.append({QStringLiteral("STRASSE ≈"), w.road.isEmpty() ? dash : w.road, w.roadNote, // own estimate, not measured
                      w.road.startsWith(QStringLiteral("Gl")) ? warnColor(w.road == QLatin1String("Glatteis") ? 2 : 1) : QColor()});
        const int cols = 4, rows = 2;
        const int tw = (grid.width() - (cols - 1) * pad / 2) / cols, tgh = (grid.height() - (rows - 1) * pad / 2) / rows;
        for (int i = 0; i < tiles.size(); ++i) {
            const QRect tr(grid.left() + (i % cols) * (tw + pad / 2), grid.top() + (i / cols) * (tgh + pad / 2), tw, tgh);
            const Tile &t = tiles[i];
            card(tr, t.tint.isValid() ? t.tint : c.panel);
            const QColor onTint = t.tint.isValid() && t.tint.lightness() > 100 && t.tint.red() > 180 && t.tint.green() > 140 ? QColor(25, 25, 25) : QColor(255, 255, 255);
            const QRect in = tr.adjusted(pad * 2 / 3, pad / 4, -pad * 2 / 3, -pad / 4);
            font(qMin(bar * 9 / 40, in.height() / 5), true);
            p.setPen(t.tint.isValid() ? onTint : c.dim);
            p.drawText(QRect(in.left(), in.top(), in.width(), in.height() / 4), Qt::AlignLeft | Qt::AlignVCenter, t.label);
            font(qMin(bar * 2 / 5, in.height() * 2 / 5), true);
            p.setPen(t.tint.isValid() ? onTint : c.text);
            drawFit(p, QRect(in.left(), in.top() + in.height() / 4, in.width(), in.height() * 2 / 5), Qt::AlignLeft | Qt::AlignVCenter, t.value);
            font(qMin(bar * 9 / 40, in.height() / 5), false);
            p.setPen(t.tint.isValid() ? onTint : c.dim);
            drawFit(p, QRect(in.left(), in.top() + in.height() * 13 / 20, in.width(), in.height() * 7 / 20), Qt::AlignLeft | Qt::AlignVCenter, t.sub);
        }
        return;
    }

    if (m_wxTab == 1) {
        // 24 hours: temperature line, felt temperature dashed, rain bars with chance
        card(area, c.panel);
        const QVector<WeatherData::Hour> &hs = w.hours24;
        if (hs.size() < 2) return;
        const QRect ch = area.adjusted(pad * 3 / 2, pad, -pad * 3 / 2, -pad);
        font(bar * 9 / 40, false);
        const int lh = QFontMetrics(f).height();
        const int iconH = bar * 3 / 5;
        const QRect plot(ch.left(), ch.top() + iconH + lh + pad / 2, ch.width(), ch.height() - iconH - lh * 3 - pad);
        double lo = 1e9, hi = -1e9;
        for (const auto &h : hs) {
            lo = qMin(lo, qMin(h.temp, h.feels));
            hi = qMax(hi, qMax(h.temp, h.feels));
        }
        if (hi - lo < 6) { const double m = (hi + lo) / 2; lo = m - 3; hi = m + 3; }
        const int n = hs.size();
        auto xAt = [&](int i) { return plot.left() + plot.width() * (i + 0.5) / n; };
        auto yAt = [&](double t) { return plot.top() + plot.height() * 0.55 * (hi - t) / (hi - lo); };
        // Rain: bars in the lower part (chance as height, darker when it really rains)
        const double rainTop = plot.top() + plot.height() * 0.62;
        for (int i = 0; i < n; ++i) {
            if (hs[i].prob < 10 && hs[i].rain < 0.1) continue;
            const double hgt = (plot.bottom() - rainTop) * qMin(100, hs[i].prob) / 100.0;
            QColor rc = rainCol;
            rc.setAlpha(hs[i].rain >= 0.3 ? 230 : 120);
            p.setPen(Qt::NoPen);
            p.setBrush(rc);
            const double bw = double(plot.width()) / n;
            p.drawRect(QRectF(xAt(i) - bw * 0.38, plot.bottom() - hgt, bw * 0.76, hgt));
        }
        // 0° line
        if (lo < 0 && hi > 0) {
            p.setPen(QPen(QColor(120, 170, 255, 150), 1, Qt::DashLine));
            p.drawLine(QPointF(plot.left(), yAt(0)), QPointF(plot.right(), yAt(0)));
        }
        QPolygonF line, feel;
        for (int i = 0; i < n; ++i) {
            line << QPointF(xAt(i), yAt(hs[i].temp));
            feel << QPointF(xAt(i), yAt(hs[i].feels));
        }
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(c.accent, 2, Qt::DashLine));
        p.drawPolyline(feel);
        p.setPen(QPen(warmCol, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(line);
        // Every 3 hours: icon, temperature, time, chance
        for (int i = 0; i < n; i += 3) {
            const double x = xAt(i);
            drawWeatherIcon(p, QRectF(x - iconH / 2.0, ch.top(), iconH, iconH), hs[i].code, hs[i].day);
            font(bar * 3 / 10, true);
            p.setPen(c.text);
            p.drawText(QRectF(x - bar, line[i].y() - lh - 4, bar * 2, lh), Qt::AlignCenter, QString::number(qRound(hs[i].temp)) + QStringLiteral("°"));
            font(bar * 9 / 40, false);
            p.setPen(c.dim);
            p.drawText(QRectF(x - bar, plot.bottom() + 4, bar * 2, lh), Qt::AlignCenter,
                       i == 0 ? QStringLiteral("jetzt") : QStringLiteral("%1").arg(hs[i].hour));
            if (hs[i].prob >= 20) {
                p.setPen(rainCol);
                p.drawText(QRectF(x - bar, plot.bottom() + 4 + lh, bar * 2, lh), Qt::AlignCenter, QStringLiteral("%1 %").arg(hs[i].prob));
            }
        }
        return;
    }

    if (m_wxTab == 2) {
        // 7 days: icon, rain chance, low..high bar, models agree?
        card(area, c.panel);
        const int n = w.days.size();
        if (!n) return;
        double lo = 1e9, hi = -1e9;
        for (const auto &d : w.days) { lo = qMin(lo, d.min); hi = qMax(hi, d.max); }
        if (hi - lo < 1) hi = lo + 1;
        const QRect in = area.adjusted(pad, pad / 2, -pad, -pad / 2);
        const int rh = in.height() / n;
        static const char *dayNames[] = {"Mo", "Di", "Mi", "Do", "Fr", "Sa", "So"};
        const int nameW = bar * 3 / 2, iconW = rh, probW = bar * 6 / 5, tempW = bar, agreeW = bar * 2;
        const int barL = in.left() + nameW + iconW + probW + tempW + pad;
        const int barR = in.right() - tempW - agreeW - pad;
        for (int i = 0; i < n; ++i) {
            const auto &d = w.days[i];
            const QRect row(in.left(), in.top() + i * rh, in.width(), rh);
            int x = row.left();
            font(qMin(bar * 2 / 5, rh / 2), true);
            p.setPen(c.text);
            p.drawText(QRect(x, row.top(), nameW, rh), Qt::AlignLeft | Qt::AlignVCenter,
                       i == 0 ? QStringLiteral("Heute") : QString::fromLatin1(dayNames[(d.date.dayOfWeek() + 6) % 7]));
            x += nameW;
            const int is = rh * 4 / 5;
            drawWeatherIcon(p, QRectF(x, row.top() + (rh - is) / 2.0, is, is), d.code, true);
            x += iconW;
            p.setPen(rainCol);
            if (d.prob >= 10) p.drawText(QRect(x, row.top(), probW, rh), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("%1 %").arg(d.prob));
            x += probW;
            font(qMin(bar * 7 / 20, rh * 2 / 5), false);
            p.setPen(c.dim);
            p.drawText(QRect(x, row.top(), tempW, rh), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("%1°").arg(qRound(d.min)));
            const int bh = qMax(6, rh / 6);
            const QRect track(barL, row.center().y() - bh / 2, barR - barL, bh);
            p.setPen(Qt::NoPen);
            p.setBrush(c.bg);
            p.drawRoundedRect(track, bh / 2.0, bh / 2.0);
            const double a = (d.min - lo) / (hi - lo), b = (d.max - lo) / (hi - lo);
            const QRectF span(track.left() + track.width() * a, track.top(), qMax(double(bh), track.width() * (b - a)), bh);
            QLinearGradient g(track.topLeft(), track.topRight());
            g.setColorAt(0, QColor(90, 176, 255));
            g.setColorAt(1, warmCol);
            p.setBrush(g);
            p.drawRoundedRect(span, bh / 2.0, bh / 2.0);
            font(qMin(bar * 2 / 5, rh / 2), true);
            p.setPen(c.text);
            p.drawText(QRect(barR + pad, row.top(), tempW, rh), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("%1°").arg(qRound(d.max)));
            if (d.agree >= 0) {
                font(qMin(bar * 3 / 10, rh * 2 / 5), d.agree == 2);
                p.setPen(d.agree == 2 ? warnColor(1) : c.dim);
                p.drawText(QRect(in.right() - agreeW, row.top(), agreeW, rh), Qt::AlignRight | Qt::AlignVCenter,
                           d.agree == 0 ? QStringLiteral("sicher") : d.agree == 1 ? QStringLiteral("fast sicher") : QStringLiteral("⚠ unsicher"));
            }
        }
        return;
    }

    // Route: weather along the way at the time you get there
    card(area, c.panel);
    if (!m_routeWx.valid || m_routeWx.points.size() < 2) {
        font(bar * 2 / 5, true);
        p.setPen(c.dim);
        p.drawText(area.adjusted(pad * 2, 0, -pad * 2, 0), Qt::AlignCenter | Qt::TextWordWrap,
                   QStringLiteral("Keine Route aktiv.\nMit einem Ziel zeigt diese Seite das Wetter entlang der Strecke – zu der Zeit, wenn du dort bist."));
        return;
    }
    const QVector<RouteWeather::Point> &pts = m_routeWx.points;
    const QRect in = area.adjusted(pad, pad / 2, -pad, -pad / 2);
    font(bar * 9 / 40, true);
    p.setPen(c.dim);
    const int lh = QFontMetrics(f).height();
    p.drawText(QRect(in.left(), in.top(), in.width(), lh), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("WETTER ENTLANG DER ROUTE – ZUR ZEIT, WENN DU DORT BIST"));
    const int bottomH = in.height() * 30 / 100;
    const QRect tl(in.left(), in.top() + lh + pad / 2, in.width(), in.height() - lh - bottomH - pad);
    const double total = qMax(1.0, pts.last().km);
    const int colW = in.width() / pts.size();
    auto xAt = [&](int i) { // even spacing (readable), the km are in the labels
        return tl.left() + colW / 2.0 + (tl.width() - colW) * double(i) / (pts.size() - 1);
    };
    Q_UNUSED(total)
    const int iconS = qMin(colW * 3 / 4, tl.height() / 3);
    const int trackY = tl.top() + iconS + lh * 2 + pad / 2;
    const int bh = qMax(8, bar / 5);
    // Track: coloured by what you drive into
    for (int i = 0; i + 1 < pts.size(); ++i) {
        const RouteWeather::Point &a = pts[i + 1];
        QColor col = c.bg;
        if (a.warning.level > 0) col = warnColor(a.warning.level);
        else if (a.code >= 71 && a.code <= 86 && !(a.code >= 80 && a.code <= 82)) col = QColor(200, 214, 255);
        else if (a.rain >= 0.3 || (a.code >= 51 && a.code <= 67) || (a.code >= 80 && a.code <= 82)) col = rainCol;
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawRect(QRectF(xAt(i), trackY - bh / 2.0, xAt(i + 1) - xAt(i), bh));
    }
    for (int i = 0; i < pts.size(); ++i) {
        const RouteWeather::Point &pt = pts[i];
        const double x = xAt(i);
        drawWeatherIcon(p, QRectF(x - iconS / 2.0, tl.top(), iconS, iconS), pt.code, pt.day);
        font(bar * 7 / 20, true);
        p.setPen(pt.temp <= 1 ? QColor(150, 200, 255) : c.text);
        p.drawText(QRectF(x - colW / 2.0, tl.top() + iconS, colW, lh * 1.4), Qt::AlignCenter, QStringLiteral("%1°").arg(qRound(pt.temp)));
        p.setPen(Qt::NoPen);
        p.setBrush(i == 0 || i == pts.size() - 1 ? c.accent : (pt.warning.level ? warnColor(pt.warning.level) : c.dim));
        const double dot = (i == 0 || i == pts.size() - 1) ? bh * 1.3 : bh * 0.8;
        p.drawEllipse(QPointF(x, trackY), dot, dot);
        font(bar * 9 / 40, i == pts.size() - 1);
        p.setPen(c.text);
        const QString name = i == 0 ? QStringLiteral("jetzt") : pt.place.isEmpty() ? QStringLiteral("km %1").arg(qRound(pt.km)) : pt.place;
        drawFit(p, QRect(int(x - colW / 2.0) + 2, trackY + bh + 4, colW - 4, lh), Qt::AlignCenter, name);
        font(bar * 9 / 40, false);
        p.setPen(c.dim);
        p.drawText(QRect(int(x - colW / 2.0), trackY + bh + 4 + lh, colW, lh), Qt::AlignCenter, pt.eta.toString(QStringLiteral("HH:mm")));
    }
    // Bottom: at the destination + the one hint
    const QRect bot(in.left(), in.bottom() - bottomH, in.width(), bottomH);
    const QRect destR(bot.left(), bot.top(), bot.width() / 2 - pad / 4, bot.height());
    const QRect hintR(destR.right() + pad / 2, bot.top(), bot.right() - destR.right() - pad / 2, bot.height());
    const RouteWeather::Point &dst = pts.last();
    card(destR, c.panelPressed);
    font(bar * 9 / 40, true);
    p.setPen(c.dim);
    p.drawText(destR.adjusted(pad, pad / 4, -pad, 0), Qt::AlignLeft | Qt::AlignTop,
               QStringLiteral("AM ZIEL UM %1").arg(dst.eta.toString(QStringLiteral("HH:mm"))));
    font(bar * 2 / 5, true);
    p.setPen(c.text);
    drawFit(p, QRect(destR.left() + pad, destR.top() + lh, destR.width() - 2 * pad, destR.height() - lh * 2),
            Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("%1° · %2").arg(qRound(dst.temp)).arg(WeatherClient::describe(dst.code)));
    font(bar * 9 / 40, false);
    p.setPen(c.dim);
    p.drawText(QRect(destR.left() + pad, destR.bottom() - lh - pad / 4, destR.width() - 2 * pad, lh), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("Wind %1 km/h").arg(qRound(dst.wind)) + (dst.rain >= 0.1 ? QStringLiteral(" · %1 mm/h").arg(dst.rain, 0, 'f', 1) : QString()));
    const QColor hintBg = m_routeWx.hintLevel >= 2 ? warnColor(2) : m_routeWx.hintLevel == 1 ? c.panelPressed : QColor(30, 130, 80);
    card(hintR, hintBg);
    font(bar * 9 / 40, true);
    p.setPen(QColor(255, 255, 255, 200));
    p.drawText(hintR.adjusted(pad, pad / 4, -pad, 0), Qt::AlignLeft | Qt::AlignTop, QStringLiteral("UNTERWEGS"));
    font(bar * 7 / 20, true);
    p.setPen(QColor(255, 255, 255));
    p.drawText(QRect(hintR.left() + pad, hintR.top() + lh, hintR.width() - 2 * pad, hintR.height() - lh - pad / 4),
               Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, m_routeWx.hint);
}
