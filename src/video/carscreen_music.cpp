// CarScreen: music page, track list, small player on the map
#include "carscreen.h"
#include "carscreen_p.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QRect>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QStringLiteral>
#include <QVector>

// Music: what plays, else the car's radio or the apps to start
void CarScreen::drawMusicPage(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    auto drawRound = [&](const QRect &r, bool accent) {
        p.setPen(Qt::NoPen);
        p.setBrush(accent ? c.accent : c.panel);
        p.drawEllipse(r);
    };
    auto drawIconIn = [&](const QRect &btn, const QString &icon, const QColor &col) {
        const double m = btn.width() * 0.26;
        drawMdi(p, QRectF(btn).adjusted(m, m, -m, -m), icon, col);
    };

    if (m_musicKb) {
        const int saved = m_navView;
        m_navView = 1;
        drawNavChoose(p, body); // same keyboard as for destinations
        m_navView = saved;
        return;
    }
    if (m_musicListOn) {
        drawMusicList(p, body);
        return;
    }
    m_listButton = QRect();
    if (!m_hasPlayer) {
        // Friendly empty state: note, short text, the music apps to start.
        m_musicAppButtons.clear();
        const int note = body.height() / 4;
        QFont g = p.font();
        m_radioPrev = m_radioNext = m_radioCard = QRect();
        if (!m_radioStation.isEmpty() || !m_radioSong.isEmpty()) {
            // The car's own radio plays: what the RDS/DAB text says
            const int pad = padding();
            const QRect card(body.left() + bar * 4 + pad, body.top(), body.width() - bar * 4 - pad, note + 10 + bar * 2 / 3);
            m_radioCard = card;
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(card, kCorner, kCorner);
            const int is = qMin(card.height() - 2 * pad, bar * 3 / 2);
            const QRect ir(card.left() + pad, card.center().y() - is / 2, is, is);
            drawRadioThumb(p, ir, c.panelPressed, c.accent);
            // station back / next (ExLAP commands to the car), on the right
            int textRight = card.right() - pad;
            m_radioPrev = m_radioNext = QRect();
            if (m_radioControls) {
                const int bs = qMin(bar * 9 / 10, (card.height() - 2 * pad));
                m_radioNext = QRect(card.right() - pad - bs, card.center().y() - bs / 2, bs, bs);
                m_radioPrev = m_radioNext.translated(-bs - pad / 2, 0);
                for (const QRect &b : {m_radioPrev, m_radioNext}) {
                    const bool down = m_pressClock.isValid() && m_pressClock.elapsed() < 250 && b.contains(m_touch);
                    p.setPen(Qt::NoPen);
                    p.setBrush(down ? c.accent : c.bg);
                    p.drawEllipse(b);
                    const double m = b.width() * 0.24;
                    drawMdi(p, QRectF(b).adjusted(m, m, -m, -m), b == m_radioPrev ? QStringLiteral("previous") : QStringLiteral("next"),
                            down ? c.bg : c.text);
                }
                textRight = m_radioPrev.left() - pad / 2;
            }
            const QRect tr(ir.right() + pad, card.top() + pad / 2, textRight - ir.right() - pad, card.height() - pad);
            g.setPixelSize(bar * 7 / 20);
            g.setBold(false);
            p.setFont(g);
            p.setPen(c.dim);
            const int l1 = bar / 2;
            p.drawText(QRect(tr.left(), tr.top(), tr.width(), l1), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("Autoradio"));
            g.setPixelSize(bar * 3 / 5);
            g.setBold(true);
            p.setFont(g);
            p.setPen(c.text);
            const int l2 = bar * 3 / 4;
            drawFit(p, QRect(tr.left(), tr.top() + l1, tr.width(), l2), Qt::AlignLeft | Qt::AlignVCenter,
                    m_radioStation.isEmpty() ? QStringLiteral("Radio") : m_radioStation);
            const int l3 = (tr.bottom() - tr.top() - l1 - l2) / 2;
            g.setPixelSize(qMin(bar * 2 / 5, l3 * 9 / 10));
            if (!m_radioSong.isEmpty()) { // title, artist below
                g.setBold(true);
                p.setFont(g);
                p.setPen(c.text);
                drawFit(p, QRect(tr.left(), tr.top() + l1 + l2, tr.width(), l3), Qt::AlignLeft | Qt::AlignVCenter, m_radioSong);
                g.setBold(false);
                p.setFont(g);
                p.setPen(c.dim);
                drawFit(p, QRect(tr.left(), tr.top() + l1 + l2 + l3, tr.width(), l3), Qt::AlignLeft | Qt::AlignVCenter, m_radioArtist);
            } else if (!m_radioExtra.isEmpty()) {
                g.setBold(false);
                p.setFont(g);
                p.setPen(c.dim);
                p.drawText(QRect(tr.left(), tr.top() + l1 + l2, tr.width(), 2 * l3),
                           Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, m_radioExtra);
            }
        } else {
            g.setPixelSize(note);
            p.setFont(g);
            drawMdi(p, QRectF(body.center().x() - note / 2.0, body.top() + 5, note, note), QStringLiteral("music"), c.accent);
            g.setPixelSize(bar / 2);
            g.setBold(true);
            p.setFont(g);
            p.setPen(c.text);
            p.drawText(QRect(body.left(), body.top() + note + 10, body.width(), bar * 2 / 3), Qt::AlignCenter,
                       QStringLiteral("Gerade läuft keine Musik"));
        }
        QVector<CarApp> media;
        for (const CarApp &a : m_apps)
            if (a.media && media.size() < 4) media.append(a);
        g.setPixelSize(bar * 2 / 5);
        g.setBold(false);
        p.setFont(g);
        p.setPen(c.dim);
        const int textBottom = body.top() + note + 10 + bar * 2 / 3;
        // Own sources: radio and music files
        m_listButton = QRect(body.left(), body.top(), bar * 4, bar); // driver side
        p.setPen(Qt::NoPen);
        p.setBrush(c.accent);
        p.drawRoundedRect(m_listButton, kCorner, kCorner);
        g.setPixelSize(bar * 2 / 5);
        g.setBold(true);
        p.setFont(g);
        p.setPen(onAccent());
        p.drawText(m_listButton, Qt::AlignCenter, QStringLiteral("Radio & Musik"));
        g.setBold(false);
        p.setFont(g);
        p.setPen(c.dim);
        p.drawText(QRect(body.left(), textBottom, body.width(), bar / 2), Qt::AlignCenter,
                   media.isEmpty() ? QStringLiteral("Starte eine Musik- oder Podcast-App am Telefon")
                                   : QStringLiteral("Antippen startet die App"));
        if (!media.isEmpty()) {
            const int gap = 14;
            const int th = body.bottom() - textBottom - bar / 2 - 12;
            const int tw = qMin(th, (body.width() - (media.size() - 1) * gap) / media.size());
            const int x0 = body.center().x() - (media.size() * tw + (media.size() - 1) * gap) / 2;
            for (int i = 0; i < media.size(); ++i) {
                const QRect r(x0 + i * (tw + gap), textBottom + bar / 2 + 8, tw, th);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panel);
                p.drawRoundedRect(r, kCorner, kCorner);
                const int is = qMin(r.width(), r.height()) * 11 / 20;
                const QRect ir(r.center().x() - is / 2, r.top() + r.height() / 10, is, is);
                if (!media[i].icon.isNull()) p.drawImage(ir, media[i].icon);
                g.setPixelSize(qMin(bar * 2 / 5, r.height() / 6));
                g.setBold(true);
                p.setFont(g);
                p.setPen(c.text);
                drawFit(p, QRect(r.left() + 4, ir.bottom() + 2, r.width() - 8, r.bottom() - ir.bottom() - 4),
                        Qt::AlignCenter, media[i].name);
                m_musicAppButtons.append(qMakePair(r, media[i].id));
            }
        }
        return;
    }
    // Cover left, text right, progress, buttons.
    const int artSize = qMin(body.height() - m_playButton.height() - 30, body.width() / 3);
    const QRect artRect(body.left(), body.top(), artSize, artSize);
    if (!m_art.isNull()) {
        QPainterPath clip;
        clip.addRoundedRect(QRectF(artRect), kCorner, kCorner);
        p.save();
        p.setClipPath(clip);
        p.drawImage(artRect, m_art);
        p.restore();
    } else {
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(artRect, kCorner, kCorner);
        drawMdi(p, QRectF(artRect).adjusted(artSize / 4.0, artSize / 4.0, -artSize / 4.0, -artSize / 4.0), QStringLiteral("music"), c.accent);
    }
    const QRect textRect(artRect.right() + 20, artRect.top(), body.right() - artRect.right() - 20, artSize);
    QFont t = p.font();
    t.setPixelSize(bar * 2 / 3);
    t.setBold(true);
    p.setFont(t);
    p.setPen(c.text);
    const QFontMetrics fmTitle(t);
    drawFit(p, textRect.adjusted(0, 0, 0, -artSize * 2 / 3), Qt::AlignLeft | Qt::AlignVCenter,
               m_title.isEmpty() ? QStringLiteral("(ohne Titel)") : m_title);
    t.setBold(false);
    t.setPixelSize(bar / 2);
    p.setFont(t);
    const QFontMetrics fm(t);
    drawFit(p, textRect.adjusted(0, artSize / 3, 0, -artSize / 3), Qt::AlignLeft | Qt::AlignVCenter,
               m_artist);
    p.setPen(c.dim);
    drawFit(p, textRect.adjusted(0, artSize * 2 / 3, 0, 0), Qt::AlignLeft | Qt::AlignVCenter,
               m_album.isEmpty() ? m_player : m_album + QStringLiteral(" · ") + m_player);
    // Progress bar (position extrapolated between polls while playing) and
    // time. Some players (podcasts) give no length: then only the time.
    {
        qint64 pos = m_posMs + (m_mediaPlaying && m_posClock.isValid() ? m_posClock.elapsed() : 0);
        if (m_lenMs > 0) pos = qMin(pos, m_lenMs);
        auto fmt = [](qint64 ms) {
            const qint64 sec = ms / 1000;
            return sec >= 3600 ? QStringLiteral("%1:%2:%3").arg(sec / 3600).arg((sec / 60) % 60, 2, 10, QLatin1Char('0'))
                                     .arg(sec % 60, 2, 10, QLatin1Char('0'))
                               : QStringLiteral("%1:%2").arg(sec / 60).arg(sec % 60, 2, 10, QLatin1Char('0'));
        };
        const QRect bar2(body.left(), artRect.bottom() + 12, body.width(), 6);
        if (m_lenMs > 0) {
            m_progressRect = bar2;
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(bar2, 3, 3);
            p.setBrush(c.accent);
            p.drawRoundedRect(QRect(bar2.left(), bar2.top(), int(bar2.width() * pos / m_lenMs), bar2.height()), 3, 3);
        } else {
            m_progressRect = QRect();
        }
        if (pos > 0 || m_lenMs > 0) {
            QFont tf = p.font();
            tf.setPixelSize(bar * 3 / 10);
            tf.setBold(false);
            p.setFont(tf);
            p.setPen(c.dim);
            const QRect tr(bar2.left(), bar2.bottom() + 4, bar2.width(), bar / 2);
            p.drawText(tr, Qt::AlignLeft | Qt::AlignTop, fmt(pos));
            if (m_lenMs > 0)
                p.drawText(tr, Qt::AlignRight | Qt::AlignTop,
                           (m_lenEstimated ? QStringLiteral("noch ca. ") : QStringLiteral("-")) + fmt(m_lenMs - pos));
        }
    }
    // Next turn between progress and buttons while a route runs
    if (m_nav.running) {
        const int top = artRect.bottom() + 12 + 6 + 4 + bar / 2 + 4;
        const int bottom = m_prevButton.top() - 8;
        const int nh = qMin(bar * 5 / 4, bottom - top);
        if (nh >= bar * 4 / 5) {
            drawMusicNav(p, QRect(body.left(), top + (bottom - top - nh) / 2, body.width(), nh));
            m_musicNavShown = true;
        }
    }
    drawRound(m_prevButton, false);
    drawIconIn(m_prevButton, QStringLiteral("previous"), c.text);
    drawRound(m_nextButton, false);
    drawIconIn(m_nextButton, QStringLiteral("next"), c.text);
    drawRound(m_playButton, true);
    drawIconIn(m_playButton, m_mediaPlaying ? QStringLiteral("pause") : QStringLiteral("play"), onAccent());
    // "Liste": playlists / track list of the player (if it offers them)
    // Driver sits left: "Liste" left of the previous button
    m_listButton = QRect(body.left(), m_prevButton.top() + m_prevButton.height() / 6, bar * 5 / 2, m_prevButton.height() * 2 / 3);
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(m_listButton, kCorner, kCorner);
    {
        QFont lf = p.font();
        lf.setPixelSize(bar * 2 / 5);
        lf.setBold(true);
        p.setFont(lf);
        p.setPen(c.text);
        const int is = m_listButton.height() / 2;
        const int tw = QFontMetrics(lf).width(QStringLiteral("Liste"));
        const int x0 = m_listButton.center().x() - (is + 8 + tw) / 2;
        drawMdi(p, QRectF(x0, m_listButton.center().y() - is / 2.0, is, is), QStringLiteral("playlist"), c.accent);
        p.drawText(QRect(x0 + is + 8, m_listButton.top(), tw + 4, m_listButton.height()), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("Liste"));
    }
}

bool CarScreen::miniPlayerWanted() const
{
    return ((m_hasPlayer && !m_title.isEmpty()) || radioMini()) && !m_navChoosing;
}

// Compact player on the map: cover (tap: music page) and play/pause, nothing else
void CarScreen::drawMiniPlayer(QPainter &p, const QRect &r)
{
    const Palette c = pal();
    mapCard(p, r);
    const int in = 6;
    const QRect cover(r.left() + in, r.top() + in, r.height() - 2 * in, r.height() - 2 * in);
    if (radioMini()) { // car radio: picture (tap: Autoradio page), next station
        QPainterPath clip;
        clip.addRoundedRect(QRectF(cover), 9, 9);
        p.save();
        p.setClipPath(clip);
        p.fillRect(cover, c.panel);
        const double q = m_radioArt.isNull() || m_radioArtKind == QLatin1String("logo") ? cover.width() / 7.0 : 0;
        if (!m_radioArt.isNull()) {
            const QRectF ir = QRectF(cover).adjusted(q, q, -q, -q);
            const QSizeF sz = QSizeF(m_radioArt.size()).scaled(ir.size(), Qt::KeepAspectRatio);
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(QRectF(ir.center().x() - sz.width() / 2, ir.center().y() - sz.height() / 2, sz.width(), sz.height()), m_radioArt);
        } else {
            drawMdi(p, QRectF(cover).adjusted(cover.width() / 4.0, cover.width() / 4.0, -cover.width() / 4.0, -cover.width() / 4.0),
                    QStringLiteral("radio"), c.accent);
        }
        p.restore();
        const qint64 now = radioSongNow();
        if (now >= 0 && m_radioSongLen > 0) {
            p.fillRect(QRect(cover.left(), cover.bottom() - 3, cover.width(), 4), QColor(0, 0, 0, 120));
            p.fillRect(QRect(cover.left(), cover.bottom() - 3, int(cover.width() * qMin(1.0, double(now) / m_radioSongLen)), 4), c.accent);
        }
        m_navButtons.append({QRect(r.left(), r.top(), cover.right() - r.left() + in / 2, r.height()), QStringLiteral("openradio"), QString()});
        const int bs = r.height() - 2 * in - 6;
        const QRect nx(r.right() - in - bs - 2, r.center().y() - bs / 2, bs, bs);
        const bool on = m_radioCmds.contains(QStringLiteral("next"));
        p.setPen(Qt::NoPen);
        p.setBrush(on ? c.accent : c.panel);
        p.drawEllipse(nx);
        const double m = bs * 0.27;
        drawMdi(p, QRectF(nx).adjusted(m, m, -m, -m), QStringLiteral("next"), on ? onAccent() : c.dim);
        m_navButtons.append({QRect(cover.right() + in / 2, r.top(), r.right() - cover.right() - in / 2 + 1, r.height()),
                             on ? QStringLiteral("radio:next") : QStringLiteral("openradio"), QString()});
        return;
    }
    {
        QPainterPath clip;
        clip.addRoundedRect(QRectF(cover), 9, 9);
        p.save();
        p.setClipPath(clip);
        if (!m_art.isNull()) {
            p.drawImage(cover, m_art);
        } else {
            p.fillRect(cover, c.panel);
            drawMdi(p, QRectF(cover).adjusted(cover.width() / 4.0, cover.width() / 4.0, -cover.width() / 4.0, -cover.width() / 4.0),
                    QStringLiteral("music"), c.accent);
        }
        // progress as a thin bar along the cover's bottom edge
        if (m_lenMs > 0) {
            qint64 pos = m_posMs + (m_mediaPlaying && m_posClock.isValid() ? m_posClock.elapsed() : 0);
            pos = qBound<qint64>(0, pos, m_lenMs);
            p.fillRect(QRect(cover.left(), cover.bottom() - 3, cover.width(), 4), QColor(0, 0, 0, 120));
            p.fillRect(QRect(cover.left(), cover.bottom() - 3, int(cover.width() * pos / m_lenMs), 4), c.accent);
        }
        p.restore();
    }
    m_navButtons.append({QRect(r.left(), r.top(), cover.right() - r.left() + in / 2, r.height()), QStringLiteral("openmusic"), QString()});
    const int bs = r.height() - 2 * in - 6;
    const QRect play(r.right() - in - bs - 2, r.center().y() - bs / 2, bs, bs);
    p.setPen(Qt::NoPen);
    p.setBrush(c.accent);
    p.drawEllipse(play);
    const double m = bs * 0.27;
    drawMdi(p, QRectF(play).adjusted(m, m, -m, -m), m_mediaPlaying ? QStringLiteral("pause") : QStringLiteral("play"), onAccent());
    m_navButtons.append({QRect(cover.right() + in / 2, r.top(), r.right() - cover.right() - in / 2 + 1, r.height()),
                         QStringLiteral("media:playpause"), QString()});
}

// Next turn on the music page: maneuver, distance, street | arrival. Tap: map.
void CarScreen::drawMusicNav(QPainter &p, const QRect &r)
{
    const Palette c = pal();
    m_musicNavRect = r;
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(r, kCorner, kCorner);
    const int h = r.height();
    const int is = h - 14;
    drawManeuver(p, QRect(r.left() + 8, r.top() + 7, is, is), false);
    const int rightW = r.width() * 30 / 100;
    const QRect tr(r.left() + is + 20, r.top() + 4, r.width() - is - 28 - rightW, h - 10);
    const QRect ar(r.right() - rightW - 10, r.top() + 4, rightW, h - 10);
    QFont f = p.font();
    f.setPixelSize(h * 34 / 100);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    drawFit(p, QRect(tr.left(), tr.top(), tr.width(), tr.height() * 11 / 20), Qt::AlignLeft | Qt::AlignVCenter, m_nav.manDist);
    drawFit(p, QRect(ar.left(), ar.top(), ar.width(), ar.height() * 11 / 20), Qt::AlignRight | Qt::AlignVCenter,
            QStringLiteral("Ankunft %1").arg(m_nav.destEta));
    f.setPixelSize(h * 23 / 100);
    f.setBold(false);
    p.setFont(f);
    p.setPen(c.dim);
    const QString street = m_nav.street.isEmpty() ? m_nav.narrative : m_nav.street;
    drawFit(p, QRect(tr.left(), tr.top() + tr.height() * 11 / 20, tr.width(), tr.height() * 9 / 20), Qt::AlignLeft | Qt::AlignVCenter, street);
    if (!m_nav.destDelay.isEmpty()) p.setPen(lightUi() ? QColor(185, 95, 0) : QColor(240, 170, 40));
    drawFit(p, QRect(ar.left(), ar.top() + ar.height() * 11 / 20, ar.width(), ar.height() * 9 / 20), Qt::AlignRight | Qt::AlignVCenter,
            QStringLiteral("%1 · %2").arg(m_nav.destDist, m_nav.destTime)
                + (m_nav.destDelay.isEmpty() ? QString() : QStringLiteral(" · ") + m_nav.destDelay));
    p.setBrush(c.accent);
    p.drawRoundedRect(QRect(r.left() + 14, r.bottom() - 4, (r.width() - 28) * qBound(0, m_nav.progress, 100) / 100, 3), 1.5, 1.5);
}

void CarScreen::drawMusicList(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    m_musicRows.clear();
    const int per = 5;
    // App strip (switch / close app): icons with a short name, on the first page only
    QVector<int> tiles, rows;
    for (int i = 0; i < m_musicList.size(); ++i) (m_musicList[i].tile ? tiles : rows).append(i);
    const int stripRows = tiles.isEmpty() ? 0 : 2;
    const int first = per - stripRows;
    const int pages = rows.size() <= first ? 1 : 1 + (rows.size() - first + per - 1) / per;
    m_musicListPage = qBound(0, m_musicListPage, pages - 1);
    const QRect list = pagerColumn(body, &m_mlUp, &m_mlDown);
    const int rh = (list.height() - (per - 1) * 8) / per;
    QFont f = p.font();
    int slot = 0, startRow = 0, count = first;
    if (m_musicListPage == 0 && stripRows) {
        const int sh = stripRows * rh + 8;
        const int gap = 10;
        const int n = tiles.size();
        const int tw = qMin(sh, (list.width() - (n - 1) * gap) / qMax(1, n));
        for (int k = 0; k < n; ++k) {
            const ListItem &it = m_musicList[tiles[k]];
            const QRect r(list.left() + k * (tw + gap), list.top(), tw, sh);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, kCorner, kCorner);
            const int is = qMin(r.width(), r.height()) * 9 / 20;
            const QRect ir(r.center().x() - is / 2, r.top() + r.height() / 8, is, is);
            if (!it.image.isNull()) p.drawImage(ir, it.image);
            else drawMdi(p, QRectF(ir), it.icon.isEmpty() ? QStringLiteral("apps") : it.icon,
                         it.icon == QLatin1String("close") ? QColor(220, 90, 80) : c.accent);
            f.setPixelSize(qMax(12, qMin(bar * 3 / 10, r.height() / 7)));
            f.setBold(false);
            p.setFont(f);
            p.setPen(it.icon == QLatin1String("close") ? QColor(220, 90, 80) : c.text);
            drawFit(p, QRect(r.left() + 4, ir.bottom() + 4, r.width() - 8, r.bottom() - ir.bottom() - 8),
                    Qt::AlignHCenter | Qt::AlignTop, it.title);
            m_musicRows.append(qMakePair(r, tiles[k]));
        }
        slot = stripRows;
    } else if (m_musicListPage > 0) {
        startRow = first + (m_musicListPage - 1) * per;
        count = per;
    }
    for (int k = 0; k < count && startRow + k < rows.size(); ++k, ++slot) {
        const int idx = rows[startRow + k];
        const ListItem &it = m_musicList[idx];
        const QRect r(list.left(), list.top() + slot * (rh + 8), list.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
        f.setPixelSize(qMin(bar * 2 / 5, rh * 2 / 5));
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        const QString title = it.title.isEmpty() ? QStringLiteral("(ohne Titel)") : it.title;
        int textLeft = 14;
        if (!it.icon.isEmpty()) {
            const int is = rh / 2;
            drawMdi(p, QRectF(r.left() + 14, r.center().y() - is / 2.0, is, is), it.icon,
                    it.icon == QLatin1String("close") ? QColor(220, 90, 80) : c.accent);
            textLeft = 14 + is + 14;
        }
        const QRect tr = r.adjusted(textLeft, it.sub.isEmpty() ? 0 : 4, -14, it.sub.isEmpty() ? 0 : -rh * 9 / 20);
        drawFit(p, tr, Qt::AlignLeft | Qt::AlignVCenter, title);
        if (!it.sub.isEmpty()) {
            f.setBold(false);
            f.setPixelSize(qMin(bar * 3 / 10, rh * 3 / 10));
            p.setFont(f);
            p.setPen(c.dim);
            const QRect sr = r.adjusted(textLeft, rh * 11 / 20, -14, -4);
            drawFit(p, sr, Qt::AlignLeft | Qt::AlignVCenter, it.sub);
        }
        m_musicRows.append(qMakePair(r, idx));
    }
    for (const QRect &ar : {m_mlUp, m_mlDown}) {
        const bool up = ar == m_mlUp;
        const bool enabled = up ? m_musicListPage > 0 : m_musicListPage + 1 < pages;
        drawPager(p, ar, up, enabled);
    }
}
