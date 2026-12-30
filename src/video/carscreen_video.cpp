// CarScreen: video app (Piped / YouTube)
#include "carscreen.h"
#include "carscreen_p.h"

#include <QColor>
#include <QDateTime>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QLatin1Char>
#include <QLatin1String>
#include <QPainter>
#include <QPainterPath>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSettings>
#include <QSize>
#include <QString>
#include <QVector>
#include <QtMath>

// ---- Video test app (Piped / YouTube) ----

static QString fmtDuration(qint64 secs)
{
    if (secs < 0) secs = 0;
    return secs >= 3600 ? QStringLiteral("%1:%2:%3").arg(secs / 3600).arg((secs / 60) % 60, 2, 10, QLatin1Char('0')).arg(secs % 60, 2, 10, QLatin1Char('0'))
                        : QStringLiteral("%1:%2").arg(secs / 60).arg(secs % 60, 2, 10, QLatin1Char('0'));
}

void CarScreen::openVideo()
{
    m_page = VideoPage;
    m_videoKb = false;
    m_videoFull = QSettings().value(QStringLiteral("video/full"), true).toBool();
    if (m_videoItems.isEmpty() && !m_videoLoading) emit videoCommand(QStringLiteral("trending"));
}

void CarScreen::setVideoList(const QVector<VideoItem> &items, const QString &note, bool loading)
{
    m_videoItems = items;
    m_videoNote = note;
    m_videoLoading = loading;
    m_videoListPage = 0;
}

void CarScreen::setVideoState(const VideoState &s)
{
    m_videoState = s;
}

void CarScreen::videoTap()
{
    if (m_videoKb) { // keyboard: search or the name of a new playlist
        for (const NavButton &b : m_navButtons)
            if (b.rect.contains(m_touch)) {
                if (b.kind == QLatin1String("search")) {
                    const QString t = m_navInput.trimmed();
                    if (t.isEmpty()) break;
                    m_videoKb = false;
                    m_navInput.clear();
                    if (m_videoKbMode == 1) {
                        m_videoPick = false;
                        emit videoCommand(QStringLiteral("newlist:") + t);
                    } else {
                        m_videoLoading = true;
                        m_videoItems.clear();
                        m_videoInList = false;
                        if (m_videoTab == 2) emit videoCommand(QStringLiteral("plsearch:") + t);
                        else {
                            m_videoTab = 0;
                            emit videoSearch(t);
                        }
                    }
                } else if (b.kind == QLatin1String("cancel")) {
                    m_videoKb = false;
                } else {
                    navButtonTapped(b); // keys, backspace
                }
                break;
            }
        return;
    }
    QString cmd;
    QRect hit;
    for (const auto &b : m_videoBtns)
        if (b.first.contains(m_touch)) { cmd = b.second; hit = b.first; break; }
    if (m_videoView == 1 && m_videoPick) { // the picker is on top: outside closes it
        if (!(cmd.startsWith(QStringLiteral("addto:")) || cmd == QLatin1String("newlist") || cmd == QLatin1String("pickdone")))
            cmd = QStringLiteral("pickdone");
    } else if (m_videoView == 1) {
        const bool controlsShown = !m_videoState.playing || !m_parked || handAtVideo() || (m_videoTouch.isValid() && m_videoTouch.elapsed() < 4000);
        if (!controlsShown) cmd.clear(); // first touch only brings the controls
        m_videoTouch.start();
    }
    if (cmd == QLatin1String("search")) {
        m_videoKb = true;
        m_videoKbMode = 0;
        m_kbHint = m_videoTab == 2 ? QStringLiteral("YouTube-Playlist suchen") : QStringLiteral("Video suchen");
        m_navInput.clear();
    } else if (cmd == QLatin1String("show")) {
        m_videoView = 1;
        m_videoTouch.start();
    } else if (cmd.startsWith(QStringLiteral("page:"))) {
        m_videoListPage += cmd.mid(5).toInt();
    } else if (cmd.startsWith(QStringLiteral("open:"))) {
        const int i = cmd.mid(5).toInt();
        if (i < 0 || i >= m_videoItems.size()) return;
        const VideoItem v = m_videoItems[i];
        if (!v.kind.isEmpty()) { // a playlist: its videos
            m_videoInList = true;
            m_videoListTitle = v.title;
            m_videoLoading = true;
            m_videoItems.clear();
            emit videoCommand(QStringLiteral("list:%1:%2").arg(v.kind, v.id));
            return;
        }
        m_videoView = 1;
        m_videoTouch.start();
        m_videoFrame = QImage();
        m_videoState.title = v.title;
        emit videoOpen(v.id, v.title);
    } else if (cmd == QLatin1String("seek")) {
        emit videoCommand(QStringLiteral("seekto:%1").arg(double(m_touch.x() - hit.left()) / qMax(1, hit.width())));
    } else if (cmd == QLatin1String("trending") || cmd == QLatin1String("favorites") || cmd == QLatin1String("lists")) {
        m_videoTab = cmd == QLatin1String("trending") ? 0 : cmd == QLatin1String("favorites") ? 1 : 2;
        m_videoInList = false;
        m_videoLoading = true;
        m_videoItems.clear();
        emit videoCommand(cmd);
    } else if (cmd == QLatin1String("full")) {
        m_videoFull = !m_videoFull;
        QSettings().setValue(QStringLiteral("video/full"), m_videoFull);
    } else if (cmd == QLatin1String("pick")) {
        m_videoPick = true;
    } else if (cmd == QLatin1String("pickdone")) {
        m_videoPick = false;
    } else if (cmd == QLatin1String("newlist")) {
        m_videoKb = true;
        m_videoKbMode = 1;
        m_kbHint = QStringLiteral("Name der neuen Liste");
        m_navInput.clear();
    } else if (!cmd.isEmpty()) {
        emit videoCommand(cmd); // toggle, back, fwd, next, fav, addto:<name>, delay+/-
    }
}

void CarScreen::drawVideoPage(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    const int pad = padding();
    QFont f = p.font();
    auto font = [&](int px, bool bold) {
        f.setPixelSize(qMax(9, px));
        f.setBold(bold);
        p.setFont(f);
    };
    auto button = [&](const QRect &r, const QString &cmd, const QString &icon, const QString &label, bool accent) {
        p.setPen(Qt::NoPen);
        p.setBrush(accent ? c.accent : c.panel);
        p.drawRoundedRect(r, r.height() / 2.0, r.height() / 2.0);
        const QColor fg = accent ? onAccent() : c.text;
        font(qMin(bar * 7 / 20, r.height() * 9 / 20), true);
        const int is = icon.isEmpty() ? 0 : r.height() / 2;
        const int tw = label.isEmpty() ? 0 : qMin(QFontMetrics(f).width(label) + 2, r.width() - is - 16);
        const int x0 = r.center().x() - (is + (is && tw ? 8 : 0) + tw) / 2;
        if (is) drawMdi(p, QRectF(x0, r.center().y() - is / 2.0, is, is), icon, fg);
        if (tw) {
            p.setPen(fg);
            drawFit(p, QRect(x0 + is + (is ? 8 : 0), r.top(), tw + 4, r.height()), Qt::AlignLeft | Qt::AlignVCenter, label);
        }
        m_videoBtns.append(qMakePair(r, cmd));
    };
    m_videoBtns.clear();

    if (m_videoKb) { // search / list name: the keyboard of the destination search
        const int saved = m_navView;
        m_navView = 1;
        drawNavChoose(p, body);
        m_navView = saved;
        return;
    }

    // Turning dots with a line below; ten steps a second, so waiting costs little encoding
    auto waiting = [&](const QRect &r, const QString &text, int percent, const QColor &fg) {
        const double rad = bar * 0.55, dot = bar * 0.09;
        const int textH = bar * 3 / 5;
        const QPointF mid(r.center().x(), r.center().y() - textH / 2.0);
        const int step = int(QDateTime::currentMSecsSinceEpoch() / 100 % 12);
        p.setPen(Qt::NoPen);
        for (int k = 0; k < 12; ++k) {
            QColor col = fg;
            col.setAlpha(255 - ((step - k + 12) % 12) * 19);
            p.setBrush(col);
            const double a = k * M_PI / 6;
            p.drawEllipse(QPointF(mid.x() + rad * std::sin(a), mid.y() - rad * std::cos(a)), dot, dot);
        }
        p.setPen(fg);
        if (percent >= 0) {
            font(bar * 3 / 10, true);
            p.drawText(QRectF(mid.x() - rad, mid.y() - rad, rad * 2, rad * 2), Qt::AlignCenter, QStringLiteral("%1%").arg(percent));
        }
        font(bar * 2 / 5, true);
        drawFit(p, QRect(r.left() + pad, int(mid.y() + rad + dot) + 6, r.width() - 2 * pad, textH), Qt::AlignCenter, text);
    };

    if (m_videoView == 1) {
        // Player: the picture as large as possible, controls after a touch / while paused
        p.fillRect(body, Qt::black);
        if (!m_parked) {
            font(bar / 2, true);
            p.setPen(QColor(230, 230, 230));
            p.drawText(body, Qt::AlignCenter | Qt::TextWordWrap,
                       QStringLiteral("Video nur im Stand\n(P oder Handbremse)\n\nPausiert – geht im Stand mit ▶ weiter."));
        } else if (!m_videoFrame.isNull()) {
            const QSize sz = m_videoFrame.size().scaled(body.size(), m_videoState.fill ? Qt::KeepAspectRatioByExpanding : Qt::KeepAspectRatio);
            const QRect vr(body.center().x() - sz.width() / 2, body.center().y() - sz.height() / 2, sz.width(), sz.height());
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.save();
            p.setClipRect(body, Qt::IntersectClip);
            p.drawImage(vr, m_videoFrame);
            p.restore();
        }
        if (!m_videoState.hold.isEmpty() && m_parked) {
            font(bar * 2 / 5, true);
            p.setPen(QColor(255, 255, 255));
            p.drawText(body.adjusted(0, 0, 0, -bar * 2), Qt::AlignCenter, QStringLiteral("Pause: ") + m_videoState.hold);
        } else if (m_parked && (!m_videoState.wait.isEmpty() || m_videoFrame.isNull())) {
            const QRect r = body.adjusted(0, bar * 3 / 4, 0, -bar * 3 / 2); // between the two bands
            if (!m_videoFrame.isNull()) { // readable on any picture
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0, 0, 0, 150));
                p.drawRoundedRect(QRect(r.center().x() - bar * 5 / 2, r.center().y() - bar * 5 / 4, bar * 5, bar * 5 / 2), kCorner, kCorner);
            }
            waiting(r, m_videoState.wait.isEmpty() ? QStringLiteral("Lädt …") : m_videoState.wait, m_videoState.waitPercent, Qt::white);
        }
        const bool controls = m_videoPick || !m_videoState.playing || !m_parked || handAtVideo() || (m_videoTouch.isValid() && m_videoTouch.elapsed() < 4000);
        if (!controls) return;
        // Top: title, favourite, playlist, full screen, picture delay
        QColor band(0, 0, 0, 170);
        const QRect top(body.left(), body.top(), body.width(), bar * 3 / 4);
        p.fillRect(top, band);
        const int sh = top.height() - 10;
        const QRect dMinus(top.right() - pad - sh * 6, top.top() + 5, sh, sh);
        const QRect dPlus(top.right() - pad - sh, top.top() + 5, sh, sh);
        button(dMinus, QStringLiteral("delay-"), QString(), QStringLiteral("−"), false);
        button(dPlus, QStringLiteral("delay+"), QString(), QStringLiteral("+"), false);
        font(sh * 2 / 5, false);
        p.setPen(QColor(230, 230, 230));
        p.drawText(QRect(dMinus.right(), top.top(), dPlus.left() - dMinus.right(), top.height()), Qt::AlignCenter,
                   QStringLiteral("Bild +%1 ms").arg(m_videoState.delayMs));
        int ix = dMinus.left() - pad - sh;
        button(QRect(ix, top.top() + 5, sh, sh), QStringLiteral("full"), m_videoFull ? QStringLiteral("fullscreen_exit") : QStringLiteral("fullscreen"), QString(), false);
        ix -= sh * 5 / 2 + 8;
        button(QRect(ix, top.top() + 5, sh * 5 / 2, sh), QStringLiteral("fill"), QString(), m_videoState.fill ? QStringLiteral("Füllen") : QStringLiteral("Ganz"), m_videoState.fill);
        ix -= sh + 8;
        button(QRect(ix, top.top() + 5, sh, sh), QStringLiteral("pick"), QStringLiteral("playlist_add"), QString(), !m_videoState.inLists.isEmpty());
        ix -= sh + 8;
        button(QRect(ix, top.top() + 5, sh, sh), QStringLiteral("fav"), m_videoState.fav ? QStringLiteral("star") : QStringLiteral("star_outline"), QString(), m_videoState.fav);
        font(bar * 3 / 10, true);
        p.setPen(QColor(255, 255, 255));
        drawFit(p, QRect(top.left() + pad, top.top(), ix - pad * 2 - top.left(), top.height()), Qt::AlignLeft | Qt::AlignVCenter, m_videoState.title);
        // Bottom: -10, play/pause, +10, next, progress, time
        const QRect bot(body.left(), body.bottom() - bar * 3 / 2, body.width(), bar * 3 / 2);
        p.fillRect(bot, band);
        const int bh = bar;
        int x = bot.left() + pad;
        const int y = bot.top() + (bot.height() - bh) / 2;
        button(QRect(x, y, bh * 3 / 2, bh), QStringLiteral("back"), QString(), QStringLiteral("−10"), false);
        x += bh * 3 / 2 + pad / 2;
        button(QRect(x, y, bh * 3 / 2, bh), QStringLiteral("toggle"), m_videoState.playing ? QStringLiteral("pause") : QStringLiteral("play"), QString(), true);
        x += bh * 3 / 2 + pad / 2;
        button(QRect(x, y, bh * 3 / 2, bh), QStringLiteral("fwd"), QString(), QStringLiteral("+10"), false);
        x += bh * 3 / 2 + pad / 2;
        if (m_videoState.hasNext) {
            button(QRect(x, y, bh * 5 / 4, bh), QStringLiteral("next"), QStringLiteral("next"), QString(), false);
            x += bh * 5 / 4 + pad / 2;
        }
        x += pad / 2;
        font(bar * 3 / 10, false);
        const QString t = fmtDuration(m_videoState.posMs / 1000) + QStringLiteral(" / ") + fmtDuration(m_videoState.durMs / 1000);
        const int tw = QFontMetrics(f).width(t) + 8;
        p.setPen(QColor(230, 230, 230));
        p.drawText(QRect(bot.right() - pad - tw, bot.top(), tw, bot.height()), Qt::AlignRight | Qt::AlignVCenter, t);
        const QRect track(x, bot.center().y() - 4, bot.right() - pad - tw - pad - x, 8);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, 70));
        p.drawRoundedRect(track, 4, 4);
        if (m_videoState.durMs > 0) {
            p.setBrush(c.accent);
            p.drawRoundedRect(QRect(track.left(), track.top(), int(track.width() * qMin(1.0, double(m_videoState.posMs) / m_videoState.durMs)), 8), 4, 4);
        }
        m_videoBtns.append(qMakePair(track.adjusted(0, -20, 0, 20), QStringLiteral("seek")));

        if (m_videoPick) { // own playlists: tap adds / removes the current video
            const int rowH = bar * 3 / 5;
            const int shown = qMin(4, m_videoState.lists.size());
            const int ph = pad * 2 + bar / 2 + shown * (rowH + 6) + bar * 4 / 5 + pad;
            const int pw = qMin(body.width() - pad * 2, bar * 8);
            const QRect panel(body.center().x() - pw / 2, body.center().y() - ph / 2, pw, ph);
            p.setPen(Qt::NoPen);
            p.setBrush(c.bg);
            p.drawRoundedRect(panel, kCorner, kCorner);
            font(bar * 7 / 20, true);
            p.setPen(c.text);
            p.drawText(QRect(panel.left() + pad, panel.top() + pad, panel.width() - pad * 2, bar / 2), Qt::AlignLeft | Qt::AlignVCenter,
                       shown ? QStringLiteral("In Liste speichern") : QStringLiteral("Noch keine eigene Liste"));
            int ry = panel.top() + pad + bar / 2 + 6;
            for (int k = 0; k < shown; ++k) {
                const QString name = m_videoState.lists[k];
                const bool in = m_videoState.inLists.contains(name);
                const QRect r(panel.left() + pad, ry, panel.width() - pad * 2, rowH);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panel);
                p.drawRoundedRect(r, kCorner, kCorner);
                const int is = rowH * 3 / 5;
                if (in) drawMdi(p, QRectF(r.right() - pad - is, r.center().y() - is / 2.0, is, is), QStringLiteral("check"), c.accent);
                font(rowH * 2 / 5, true);
                p.setPen(c.text);
                drawFit(p, r.adjusted(pad, 0, -pad * 2 - is, 0), Qt::AlignLeft | Qt::AlignVCenter, name);
                m_videoBtns.append(qMakePair(r, QStringLiteral("addto:") + name));
                ry += rowH + 6;
            }
            const int bw = (panel.width() - pad * 3) / 2;
            button(QRect(panel.left() + pad, ry + pad / 2, bw, bar * 4 / 5 - pad / 2), QStringLiteral("newlist"), QStringLiteral("playlist_add"), QStringLiteral("Neue Liste"), false);
            button(QRect(panel.left() + pad * 2 + bw, ry + pad / 2, bw, bar * 4 / 5 - pad / 2), QStringLiteral("pickdone"), QString(), QStringLiteral("Fertig"), true);
        }
        return;
    }

    // List: search, then tabs Trends / Favoriten / Listen
    const int headH = m_videoInList ? -pad / 2 : bar * 4 / 5; // inside a list: the title bar has back + name
    if (!m_videoInList) {
        const int sw = body.width() * 26 / 100;
        button(QRect(body.left(), body.top(), sw, headH), QStringLiteral("search"), QStringLiteral("search"), QStringLiteral("Suchen"), false);
        const QString cmds[3] = {QStringLiteral("trending"), QStringLiteral("favorites"), QStringLiteral("lists")};
        const QString names[3] = {QStringLiteral("Trends"), QStringLiteral("Favoriten"), QStringLiteral("Listen")};
        const QString icons[3] = {QString(), QStringLiteral("star"), QStringLiteral("playlist")};
        const int tw = (body.width() - sw - pad / 2 * 3) / 3;
        for (int k = 0; k < 3; ++k)
            button(QRect(body.left() + sw + pad / 2 + k * (tw + pad / 2), body.top(), tw, headH), cmds[k], icons[k], names[k], m_videoTab == k);
    }
    if (m_videoState.active) { // a video runs in the background (paused): back to it
        const QRect r(body.left(), body.top() + headH + pad / 2, body.width(), bar * 3 / 5);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panelPressed);
        p.drawRoundedRect(r, kCorner, kCorner);
        font(r.height() * 2 / 5, true);
        p.setPen(c.text);
        drawFit(p, r.adjusted(pad, 0, -pad, 0), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("▶ Weiter: ") + m_videoState.title);
        m_videoBtns.append(qMakePair(r, QStringLiteral("show")));
    }
    const int listTop = body.top() + headH + pad / 2 + (m_videoState.active ? bar * 3 / 5 + pad / 2 : 0);
    const QRect area(body.left(), listTop, body.width(), body.bottom() - listTop);
    if (m_videoLoading) {
        waiting(area, QStringLiteral("Lädt …"), -1, c.dim);
        return;
    }
    if (m_videoItems.isEmpty()) {
        font(bar * 2 / 5, true);
        p.setPen(c.dim);
        p.drawText(area.adjusted(pad, 0, -pad, 0), Qt::AlignCenter | Qt::TextWordWrap,
                   m_videoNote.isEmpty() ? QStringLiteral("Nichts gefunden") : m_videoNote);
        return;
    }
    const int per = 3;
    const int pages = (m_videoItems.size() + per - 1) / per;
    m_videoListPage = qBound(0, m_videoListPage, pages - 1);
    QRect upR, downR;
    const QRect list = pagerColumn(area, &upR, &downR);
    const int rh = (list.height() - (per - 1) * 8) / per;
    for (int k = 0; k < per && m_videoListPage * per + k < m_videoItems.size(); ++k) {
        const VideoItem &v = m_videoItems[m_videoListPage * per + k];
        const bool isList = !v.kind.isEmpty();
        const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
        const QRect th(r.left() + 6, r.top() + 6, (rh - 12) * 16 / 9, rh - 12);
        const QImage img = m_videoThumbs.value(v.thumbnail);
        if (!img.isNull() && img.width() > 1) {
            p.save();
            QPainterPath clip;
            clip.addRoundedRect(th, 8, 8);
            p.setClipPath(clip);
            p.drawImage(th, img.scaled(th.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
            p.restore();
        } else {
            p.setBrush(c.bg);
            p.drawRoundedRect(th, 8, 8);
            drawMdi(p, QRectF(th.center().x() - th.height() / 4.0, th.center().y() - th.height() / 4.0, th.height() / 2.0, th.height() / 2.0),
                    isList ? QStringLiteral("playlist") : QStringLiteral("play"), c.dim);
        }
        // duration (videos) or count (playlists) on the picture
        font(rh / 6, true);
        const QString d = isList ? (v.count >= 0 ? QStringLiteral("%1 Videos").arg(v.count) : QString()) : fmtDuration(v.seconds);
        if (!d.isEmpty()) {
            const int dw = QFontMetrics(f).width(d) + 10;
            const QRect dr(th.right() - dw - 4, th.bottom() - rh / 5 - 4, dw, rh / 5);
            p.setBrush(QColor(0, 0, 0, 180));
            p.drawRoundedRect(dr, 4, 4);
            p.setPen(QColor(255, 255, 255));
            p.drawText(dr, Qt::AlignCenter, d);
        }
        const QRect tr(th.right() + pad, r.top() + 6, r.right() - th.right() - pad * 2, rh - 12);
        font(qMin(bar * 7 / 20, rh / 4), true);
        p.setPen(c.text);
        p.drawText(QRect(tr.left(), tr.top(), tr.width(), tr.height() * 2 / 3), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                   QFontMetrics(f).elidedText(v.title, Qt::ElideRight, tr.width() * 2 - 20));
        font(qMin(bar * 3 / 10, rh / 5), false);
        p.setPen(c.dim);
        QString sub = v.kind == QLatin1String("pl") ? QStringLiteral("Eigene Liste") : v.kind == QLatin1String("yt") ? QStringLiteral("YouTube-Playlist") : QString();
        if (!v.uploader.isEmpty()) sub += (sub.isEmpty() ? QString() : QStringLiteral(" · ")) + v.uploader;
        if (v.views >= 0) sub += QStringLiteral(" · ") + (v.views >= 1000000 ? QStringLiteral("%1 Mio. Aufrufe").arg(v.views / 1000000.0, 0, 'f', 1)
                                                         : v.views >= 1000 ? QStringLiteral("%1 Tsd. Aufrufe").arg(v.views / 1000)
                                                                           : QStringLiteral("%1 Aufrufe").arg(v.views));
        p.drawText(QRect(tr.left(), tr.bottom() - tr.height() / 3, tr.width(), tr.height() / 3), Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetrics(f).elidedText(sub, Qt::ElideRight, tr.width()));
        m_videoBtns.append(qMakePair(r, QStringLiteral("open:%1").arg(m_videoListPage * per + k)));
    }
    drawPager(p, upR, true, m_videoListPage > 0);
    drawPager(p, downR, false, m_videoListPage + 1 < pages);
    m_videoBtns.append(qMakePair(upR, QStringLiteral("page:-1")));
    m_videoBtns.append(qMakePair(downR, QStringLiteral("page:1")));
}
