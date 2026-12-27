// CarScreen: the car's own radio, page and station list
#include "carscreen.h"
#include "carscreen_p.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QStringLiteral>

Palette CarScreen::radioPal() const
{
    Palette c = pal();
    // a chosen look wins; only "Standard" takes the colour of the station logo
    if (m_look == Themes::Standard && m_radioAccent.isValid()) c.accent = Themes::readable(m_radioAccent, c.panel);
    return c;
}

// Small radio picture: cover fills, a logo sits inset on the panel colour, else the radio icon
void CarScreen::drawRadioThumb(QPainter &p, const QRect &r, const QColor &back, const QColor &accent)
{
    QPainterPath clip;
    clip.addRoundedRect(QRectF(r), r.width() / 6.0, r.width() / 6.0);
    p.save();
    p.setClipPath(clip);
    p.fillRect(r, back);
    if (!m_radioArt.isNull()) {
        const double q = m_radioArtKind == QLatin1String("logo") ? r.width() / 8.0 : 0;
        const QRectF ir = QRectF(r).adjusted(q, q, -q, -q);
        const QSizeF sz = QSizeF(m_radioArt.size()).scaled(ir.size(), Qt::KeepAspectRatio);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(QRectF(ir.center().x() - sz.width() / 2, ir.center().y() - sz.height() / 2, sz.width(), sz.height()), m_radioArt);
    } else {
        drawMdi(p, QRectF(r).adjusted(r.width() / 5.0, r.width() / 5.0, -r.width() / 5.0, -r.width() / 5.0), QStringLiteral("radio"), accent);
    }
    p.restore();
}

// Autoradio app, laid out like the music player: picture left (song cover,
// else station logo, else a radio), station / title / artist right, round
// buttons below, volume across. Buttons the car does not offer are dimmed.
void CarScreen::drawCarRadioPage(QPainter &p, const QRect &body)
{
    const Palette c = radioPal();
    const int bar = m_safe.height() / 8;
    const int pad = padding();
    m_radioBtns.clear();
    QFont g = p.font();
    auto font = [&](int px, bool bold) {
        g.setPixelSize(px);
        g.setBold(bold);
        p.setFont(g);
    };
    const bool down0 = m_pressClock.isValid() && m_pressClock.elapsed() < 250;
    if (m_radioListOn) {
        drawCarRadioList(p, body);
        return;
    }

    // picture
    const int volH = qMin(bar, body.height() / 5);
    const int side = qMin(body.height() - volH - pad, body.width() * 2 / 5);
    const QRect art(body.left(), body.top(), side, side);
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(art, kCorner, kCorner);
    if (!m_radioArt.isNull()) {
        const bool logo = m_radioArtKind == QLatin1String("logo");
        const QRect in = logo ? art.adjusted(side / 8, side / 8, -side / 8, -side / 8) : art;
        const QSize sz = m_radioArt.size().scaled(in.size(), Qt::KeepAspectRatio);
        const QRect r(in.center().x() - sz.width() / 2, in.center().y() - sz.height() / 2, sz.width(), sz.height());
        p.save();
        QPainterPath clip;
        clip.addRoundedRect(art, kCorner, kCorner);
        p.setClipPath(clip);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(r, m_radioArt);
        p.restore();
    } else {
        drawMdi(p, QRectF(art).adjusted(side / 4.0, side / 4.0, -side / 4.0, -side / 4.0), QStringLiteral("radio"), c.accent);
    }

    // text
    const QRect col(art.right() + pad * 3 / 2, body.top(), body.right() - art.right() - pad * 3 / 2, side);
    const bool any = !m_radioStation.isEmpty() || !m_radioSong.isEmpty() || !m_radioExtra.isEmpty();
    int y = col.top();
    font(bar * 7 / 20, true);
    p.setPen(c.dim);
    p.drawText(QRect(col.left(), y, col.width(), bar / 2), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("AUTORADIO"));
    { // "Senderliste" pill, top right
        font(bar * 7 / 20, true);
        const QString t = QStringLiteral("Senderliste");
        const int pw = p.fontMetrics().width(t) + bar * 3 / 4 + pad;
        const QRect pill(col.right() - pw + 1, y, pw, bar * 5 / 8);
        const bool down = down0 && pill.adjusted(-pad / 2, -pad / 2, pad / 2, pad / 2).contains(m_touch);
        p.setPen(Qt::NoPen);
        p.setBrush(down ? c.panelPressed : c.panel);
        p.drawRoundedRect(pill, pill.height() / 2.0, pill.height() / 2.0);
        const int is = pill.height() * 3 / 5;
        drawMdi(p, QRectF(pill.left() + pad / 2, pill.center().y() - is / 2.0, is, is), QStringLiteral("playlist"), c.accent);
        p.setPen(c.text);
        p.drawText(pill.adjusted(pad / 2 + is + pad / 3, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, t);
        m_radioBtns.append(qMakePair(pill.adjusted(-pad / 2, -pad / 2, pad / 2, pad / 2), QStringLiteral("list")));
    }
    y += bar / 2;
    font(bar * 3 / 5, true);
    p.setPen(c.accent);
    drawFit(p, QRect(col.left(), y, col.width(), bar * 3 / 4), Qt::AlignLeft | Qt::AlignVCenter,
            m_radioStation.isEmpty() ? (any ? QStringLiteral("Radio") : QStringLiteral("Kein Radiotext")) : m_radioStation);
    y += bar * 3 / 4 + pad / 3;
    if (!m_radioSong.isEmpty()) {
        // heart, right of title and artist: keep this song
        const int hs = bar;
        const QRect heart(col.right() - hs + 1, y + bar / 12, hs, hs);
        const bool heartDown = down0 && heart.adjusted(-pad / 2, -pad / 2, pad / 2, pad / 2).contains(m_touch);
        p.setPen(Qt::NoPen);
        p.setBrush(heartDown ? c.panelPressed : c.panel);
        p.drawEllipse(heart);
        drawMdi(p, QRectF(heart).adjusted(hs / 4.5, hs / 4.5, -hs / 4.5, -hs / 4.5),
                m_radioLiked ? QStringLiteral("heart") : QStringLiteral("heart_outline"), c.accent);
        m_radioBtns.append(qMakePair(heart.adjusted(-pad / 2, -pad / 2, pad / 2, pad / 2), QStringLiteral("like")));
        const int textW = col.width() - hs - pad / 2;
        font(bar / 2, true);
        p.setPen(c.text);
        drawFit(p, QRect(col.left(), y, textW, bar * 2 / 3), Qt::AlignLeft | Qt::AlignVCenter, m_radioSong);
        y += bar * 2 / 3;
        font(bar * 2 / 5, false);
        p.setPen(c.dim);
        drawFit(p, QRect(col.left(), y, textW, bar / 2), Qt::AlignLeft | Qt::AlignVCenter, m_radioArtist);
        y += bar / 2 + pad / 3;
        // how far the song is: estimate (song start seen in the radio text, length from the cover search)
        const qint64 now = radioSongNow();
        auto mmss = [](qint64 ms) { return QStringLiteral("%1:%2").arg(ms / 60000).arg((ms / 1000) % 60, 2, 10, QLatin1Char('0')); };
        QString label;
        if (now >= 0 && m_radioSongLen > 0) label = QStringLiteral("ca. %1 / %2").arg(mmss(qMin(now, m_radioSongLen)), mmss(m_radioSongLen));
        else if (now >= 0) label = QStringLiteral("läuft seit ca. %1").arg(mmss(now));
        else if (m_radioSongLen > 0) label = QStringLiteral("Länge %1").arg(mmss(m_radioSongLen));
        if (!label.isEmpty()) {
            font(bar * 3 / 10, false);
            const int lw = p.fontMetrics().width(label) + pad / 2;
            const bool bar2 = now >= 0 && m_radioSongLen > 0;
            if (bar2) {
                const int th = qMax(4, bar / 12);
                const QRect track(col.left(), y + bar * 3 / 20 - th / 2, col.width() - lw - pad / 2, th);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panel);
                p.drawRoundedRect(track, th / 2.0, th / 2.0);
                p.setBrush(c.accent);
                p.drawRoundedRect(QRect(track.left(), track.top(), int(track.width() * qMin(1.0, double(now) / m_radioSongLen)), th),
                                  th / 2.0, th / 2.0);
            }
            p.setPen(c.dim);
            p.drawText(QRect(bar2 ? col.right() - lw + 1 : col.left(), y, bar2 ? lw : col.width(), bar * 3 / 10),
                       (bar2 ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, label);
        }
    } else {
        font(bar * 2 / 5, false);
        p.setPen(c.dim);
        const QString t = !m_radioExtra.isEmpty() ? m_radioExtra
                          : any ? QString()
                          : (m_radioCmds.isEmpty() ? QStringLiteral("Noch keine Daten vom Auto. Radio im Auto einschalten.")
                                                   : QStringLiteral("Der Sender schickt keinen Text."));
        p.drawText(QRect(col.left(), y, col.width(), bar * 6 / 5), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, t);
    }

    // the car plays something else (or a traffic announcement runs): say so, offer "Radio an"
    const bool otherSource = !m_radioSource.isEmpty() && m_radioSource.compare(QLatin1String("radio"), Qt::CaseInsensitive) != 0;
    if (otherSource || m_radioTraffic) {
        const int nh = bar * 5 / 8;
        const int big0 = qMin(bar * 5 / 4, col.width() / 4);
        const QRect note(col.left(), col.bottom() - big0 - pad / 2 - nh, col.width(), nh);
        p.setPen(Qt::NoPen);
        p.setBrush(m_radioTraffic ? QColor(240, 170, 40) : c.panel);
        p.drawRoundedRect(note, nh / 2.0, nh / 2.0);
        font(bar * 3 / 10, true);
        QString t;
        if (m_radioTraffic) {
            t = QStringLiteral("Verkehrsfunk läuft");
        } else {
            static const QHash<QString, QString> names = {
                {QStringLiteral("media"), QStringLiteral("Medien")}, {QStringLiteral("phone"), QStringLiteral("Telefon")},
                {QStringLiteral("tv"), QStringLiteral("TV")}, {QStringLiteral("navigation"), QStringLiteral("Navigation")}};
            t = QStringLiteral("Im Auto läuft: ") + names.value(m_radioSource.toLower(), m_radioSource);
        }
        QRect tr = note.adjusted(nh / 2, 0, -nh / 2, 0);
        if (otherSource && !m_radioTraffic && m_radioCmds.contains(QStringLiteral("radioon"))) {
            const QString bt = QStringLiteral("Radio an");
            const int bw = p.fontMetrics().width(bt) + nh;
            const QRect br(note.right() - bw - 2, note.top() + 3, bw, nh - 6);
            const bool down = down0 && br.adjusted(-pad / 2, -pad / 2, pad / 2, pad / 2).contains(m_touch);
            p.setBrush(down ? c.panelPressed : c.accent);
            p.drawRoundedRect(br, br.height() / 2.0, br.height() / 2.0);
            p.setPen(c.bg);
            p.drawText(br, Qt::AlignCenter, bt);
            m_radioBtns.append(qMakePair(br.adjusted(-pad / 2, -pad / 2, pad / 2, pad / 2), QStringLiteral("radioon")));
            tr.setRight(br.left() - pad / 2);
        }
        p.setPen(m_radioTraffic ? QColor(30, 30, 30) : c.text);
        drawFit(p, tr, Qt::AlignLeft | Qt::AlignVCenter, t);
    }

    // round buttons under the text: seek back, station back, station next, seek on
    auto roundButton = [&](const QRect &r, const QString &cmd, bool accent, const std::function<void(const QRectF &, const QColor &)> &icon) {
        const bool on = m_radioCmds.contains(cmd);
        const bool down = on && down0 && r.contains(m_touch);
        p.setPen(Qt::NoPen);
        p.setBrush(down ? c.panelPressed : (accent && on) ? c.accent : c.panel);
        p.drawEllipse(r);
        const QColor fg = !on ? c.dim : (accent ? c.bg : c.text);
        const double m = r.width() * 0.27;
        icon(QRectF(r).adjusted(m, m, -m, -m), fg);
        m_radioBtns.append(qMakePair(r.adjusted(-pad / 3, -pad / 3, pad / 3, pad / 3), cmd));
    };
    auto mdi = [&](const QString &name) {
        return [&p, name](const QRectF &r, const QColor &col) { drawMdi(p, r, name, col); };
    };
    auto twice = [&](const QString &name, bool left) { // seek: double arrow
        return [&p, name, left](const QRectF &r, const QColor &col) {
            const double o = r.width() * 0.22;
            drawMdi(p, r.translated(left ? -o : o, 0), name, col);
            drawMdi(p, r.translated(left ? o : -o, 0), name, col);
        };
    };
    const int big = qMin(bar * 5 / 4, col.width() / 4), small = big * 4 / 5;
    const int rowY = col.bottom() - big;
    const int gap = qMax(pad / 2, (col.width() - 2 * big - 2 * small) / 3);
    int x = col.left();
    roundButton(QRect(x, rowY + (big - small) / 2, small, small), QStringLiteral("seekback"), false, twice(QStringLiteral("previous"), true));
    x += small + gap;
    roundButton(QRect(x, rowY, big, big), QStringLiteral("previous"), true, mdi(QStringLiteral("previous")));
    x += big + gap;
    roundButton(QRect(x, rowY, big, big), QStringLiteral("next"), true, mdi(QStringLiteral("next")));
    x += big + gap;
    roundButton(QRect(x, rowY + (big - small) / 2, small, small), QStringLiteral("seekfwd"), false, twice(QStringLiteral("next"), false));

    // volume across: mute, minus, level, plus
    const int vy = body.bottom() - volH + 1;
    const int vb = volH;
    auto line = [&p](const QRectF &r, const QColor &col, bool plus) {
        p.setPen(QPen(col, qMax(3.0, r.width() / 7), Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y()));
        if (plus) p.drawLine(QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()));
    };
    roundButton(QRect(body.left(), vy, vb, vb), QStringLiteral("mute"), m_radioMuted, [&](const QRectF &r, const QColor &col) {
        drawMdi(p, r, QStringLiteral("volume"), col);
        if (m_radioMuted) {
            p.setPen(QPen(col, qMax(3.0, r.width() / 8), Qt::SolidLine, Qt::RoundCap));
            p.drawLine(r.topLeft(), r.bottomRight());
        }
    });
    roundButton(QRect(body.left() + vb + pad, vy, vb, vb), QStringLiteral("voldown"), false,
                [&](const QRectF &r, const QColor &col) { line(r.adjusted(r.width() / 8, 0, -r.width() / 8, 0), col, false); });
    roundButton(QRect(body.right() - vb + 1, vy, vb, vb), QStringLiteral("volup"), false,
                [&](const QRectF &r, const QColor &col) { line(r.adjusted(r.width() / 8, r.height() / 8, -r.width() / 8, -r.height() / 8), col, true); });
    const QRect level(body.left() + 2 * vb + 2 * pad, vy, body.width() - 3 * vb - 3 * pad, vb);
    const int numW = bar * 3 / 2;
    const QRect track(level.left(), level.center().y() - qMax(4, vb / 10), level.width() - numW, 2 * qMax(4, vb / 10));
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(track, track.height() / 2.0, track.height() / 2.0);
    if (m_radioVol >= 0) {
        const double f = qBound(0.0, double(m_radioVol) / qMax(1, m_radioVolMax), 1.0);
        const int fill = qMax(track.height(), int(track.width() * f));
        p.setBrush(m_radioMuted ? c.dim : c.accent);
        p.drawRoundedRect(QRect(track.left(), track.top(), fill, track.height()), track.height() / 2.0, track.height() / 2.0);
        p.drawEllipse(QPointF(track.left() + fill - track.height() / 2.0, track.center().y() + 0.5), track.height() * 1.1, track.height() * 1.1);
    }
    font(bar * 9 / 20, true);
    p.setPen(m_radioMuted ? c.dim : c.text);
    p.drawText(QRect(track.right() + pad / 2, vy, numW - pad / 2, vb), Qt::AlignCenter,
               m_radioVol < 0 ? QStringLiteral("–") : m_radioMuted ? QStringLiteral("stumm") : QString::number(m_radioVol));
}

// Station list: the stations SailAuto has heard. Tap tunes (steps "next" until
// the name shows), hold removes. The car itself sends no list.
void CarScreen::drawCarRadioList(QPainter &p, const QRect &body)
{
    const Palette c = radioPal();
    const int bar = m_safe.height() / 8;
    const int pad = padding();
    const bool down0 = m_pressClock.isValid() && m_pressClock.elapsed() < 250;
    QFont g = p.font();
    g.setPixelSize(bar * 9 / 20);
    g.setBold(true);
    p.setFont(g);
    p.setPen(c.text);
    const QRect head(body.left(), body.top(), body.width(), bar * 3 / 4);
    p.drawText(head, Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("Senderliste"));
    const int titleW = p.fontMetrics().width(QStringLiteral("Senderliste"));
    // close pill
    g.setPixelSize(bar * 7 / 20);
    p.setFont(g);
    const QString ct = QStringLiteral("Fertig");
    const int pw = p.fontMetrics().width(ct) + bar;
    const QRect close(head.right() - pw + 1, head.top() + bar / 12, pw, head.height() - bar / 6);
    p.setPen(Qt::NoPen);
    p.setBrush(down0 && close.contains(m_touch) ? c.panelPressed : c.accent);
    p.drawRoundedRect(close, close.height() / 2.0, close.height() / 2.0);
    p.setPen(c.bg);
    p.drawText(close, Qt::AlignCenter, ct);
    m_radioBtns.append(qMakePair(close.adjusted(-pad / 2, -pad / 2, pad / 2, pad / 2), QStringLiteral("listclose")));
    // hint
    g.setPixelSize(bar * 7 / 20);
    g.setBold(false);
    p.setFont(g);
    p.setPen(c.dim);
    QString searchName;
    const int si = m_radioStationKeys.indexOf(m_radioSearching);
    if (si >= 0) searchName = m_radioStations.value(si);
    const QString hint = !searchName.isEmpty() ? QStringLiteral("Suche %1 …").arg(searchName)
                         : m_radioStations.isEmpty() ? QString()
                         : m_radioListFromCar ? QStringLiteral("Sender, die das Auto gerade empfängt")
                                              : QStringLiteral("Tippen: Sender suchen · Halten: entfernen");
    const int hl = head.left() + titleW + pad * 3 / 2;
    drawFit(p, QRect(hl, head.top(), close.left() - pad - hl, head.height()), Qt::AlignLeft | Qt::AlignVCenter, hint);
    const QRect area(body.left(), head.bottom() + pad / 2, body.width(), body.bottom() - head.bottom() - pad / 2);
    if (m_radioStations.isEmpty()) {
        p.drawText(area.adjusted(0, pad, 0, 0), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                   QStringLiteral("Noch keine Sender. Das Auto hat noch keine Senderliste geschickt – SailAuto merkt sich solange jeden Sender, "
                                  "der eine halbe Minute läuft. Dann hier antippen, und SailAuto schaltet weiter, bis er kommt."));
        return;
    }
    const int cols = 4, rowH = bar * 4 / 5, gap = pad / 2;
    const int rows = qMax(1, (area.height() + gap) / (rowH + gap));
    const int cw = (area.width() - (cols - 1) * gap) / cols;
    const int total = m_radioStations.size();
    const bool paged = total > rows * cols;
    const int per = paged ? rows * cols - 1 : rows * cols; // last cell: next page
    const int pages = (total + per - 1) / per;
    if (m_radioListPage >= pages) m_radioListPage = 0;
    const int first = m_radioListPage * per;
    const int n = qMin(total - first, per);
    auto cell = [&](int i) {
        return QRect(area.left() + (i % cols) * (cw + gap), area.top() + (i / cols) * (rowH + gap), cw, rowH);
    };
    for (int i = 0; i < n; ++i) {
        const int k = first + i;
        const QString &name = m_radioStations.at(k);
        const QString key = m_radioStationKeys.value(k);
        const QString sub = m_radioStationSubs.value(k);
        const QRect r = cell(i);
        const bool cur = !m_radioStationCur.isEmpty() && key == m_radioStationCur;
        const bool searching = key == m_radioSearching;
        const bool down = down0 && r.contains(m_touch);
        p.setPen(searching ? QPen(c.accent, 3) : Qt::NoPen);
        p.setBrush(down ? c.panelPressed : cur ? c.accent : c.panel);
        p.drawRoundedRect(r.adjusted(1, 1, -1, -1), kCorner, kCorner);
        QRect in = r.adjusted(pad / 2, 2, -pad / 2, -2);
        const QImage logo = m_radioLogos.value(k);
        if (!logo.isNull()) { // logo on a white tile left, text beside it
            const int ls = rowH - 10;
            const QRect lr(r.left() + 5, r.top() + 5, ls, ls);
            p.setPen(Qt::NoPen);
            p.setBrush(Qt::white);
            p.drawRoundedRect(lr, ls / 5.0, ls / 5.0);
            const QSizeF sz = QSizeF(logo.size()).scaled(QSizeF(ls - 4, ls - 4), Qt::KeepAspectRatio);
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(QRectF(lr.center().x() + 0.5 - sz.width() / 2, lr.center().y() + 0.5 - sz.height() / 2, sz.width(), sz.height()), logo);
            in.setLeft(lr.right() + pad / 3);
        }
        g.setPixelSize(bar * 7 / 20);
        g.setBold(true);
        p.setFont(g);
        p.setPen(cur ? c.bg : c.text);
        if (sub.isEmpty()) {
            drawFit(p, in, Qt::AlignCenter, name);
        } else {
            drawFit(p, QRect(in.left(), in.top(), in.width(), in.height() * 3 / 5), Qt::AlignHCenter | Qt::AlignBottom, name);
            g.setPixelSize(bar * 9 / 40);
            g.setBold(false);
            p.setFont(g);
            p.setPen(cur ? c.bg : c.dim);
            p.drawText(QRect(in.left(), in.top() + in.height() * 3 / 5, in.width(), in.height() * 2 / 5), Qt::AlignHCenter | Qt::AlignTop, sub);
        }
        m_radioBtns.append(qMakePair(r, QStringLiteral("tune:") + key));
    }
    if (paged) {
        const QRect r = cell(per);
        p.setPen(Qt::NoPen);
        p.setBrush(down0 && r.contains(m_touch) ? c.panelPressed : c.panel);
        p.drawRoundedRect(r.adjusted(1, 1, -1, -1), kCorner, kCorner);
        g.setPixelSize(bar * 7 / 20);
        g.setBold(true);
        p.setFont(g);
        p.setPen(c.accent);
        p.drawText(r, Qt::AlignCenter, QStringLiteral("Seite %1/%2 ›").arg(m_radioListPage + 1).arg(pages));
        m_radioBtns.append(qMakePair(r, QStringLiteral("listpage")));
    }
}
