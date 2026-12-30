#include "carscreen.h"
#include "carscreen_p.h"
#include "themes.h"
#include "../ui/mdi.h"

#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QOpenGLPaintDevice>

#include <QDateTime>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QSettings>
#include <QPainterPath>
#include <QSvgRenderer>
#include <QLocale>
#include <QtMath>

#include <algorithm>


static void drawTileIcon(QPainter &p, const QRectF &r, int page, const QColor &col);

void drawFit(QPainter &p, const QRect &r, int flags, const QString &t)
{
    p.save();
    QFont f = p.font();
    const int orig = f.pixelSize() > 0 ? f.pixelSize() : 16;
    const int minPx = qMax(9, orig * 55 / 100);
    auto oneLine = [&](int px) {
        f.setPixelSize(px);
        return QFontMetrics(f).width(t) <= r.width();
    };
    auto wrapped = [&](int px) { // room for more lines, and the wrapped text fits
        f.setPixelSize(px);
        const QFontMetrics m(f);
        return r.height() >= m.height() * 2
               && m.boundingRect(r, (flags | Qt::TextWordWrap) & ~Qt::AlignVertical_Mask, t).height() <= r.height()
               && m.boundingRect(r, Qt::TextWordWrap, t).width() <= r.width();
    };
    // a little smaller on one line first; then wrap at a readable size
    // rather than shrinking to a single tiny line
    int px = orig;
    bool wrap = false, done = false;
    for (int q = orig; q >= orig * 4 / 5 && !done; --q)
        if (oneLine(q)) { px = q; done = true; }
    for (int q = orig; q > minPx && !done; --q) {
        if (oneLine(q)) { px = q; done = true; }
        else if (wrapped(q)) { px = q; wrap = done = true; }
    }
    if (!done) { // too long even small: as many lines as fit, the last one cut with "…"
        f.setPixelSize(minPx);
        p.setFont(f);
        const QFontMetrics fm(f);
        const int n = qMax(1, r.height() / fm.lineSpacing());
        QStringList lines;
        QString rest = t.simplified();
        while (!rest.isEmpty() && lines.size() < n) {
            if (lines.size() == n - 1 || fm.width(rest) <= r.width()) {
                lines << fm.elidedText(rest, Qt::ElideRight, r.width());
                break;
            }
            int cut = rest.length();
            while (cut > 1 && fm.width(rest.left(cut)) > r.width()) --cut;
            const int sp = rest.lastIndexOf(QLatin1Char(' '), cut);
            if (sp > 0) cut = sp;
            lines << rest.left(cut).trimmed();
            rest = rest.mid(cut).trimmed();
        }
        p.drawText(r, (flags & ~Qt::TextWordWrap), lines.join(QLatin1Char('\n')));
        p.restore();
        return;
    }
    f.setPixelSize(px);
    p.setFont(f);
    if (wrap) flags |= Qt::TextWordWrap;
    p.drawText(r, flags, t);
    p.restore();
}

CarScreen::CarScreen(QObject *parent) : QObject(parent)
{
    setGeometry(800, 480, 0, 0);
}

void CarScreen::setGeometry(int width, int height, int marginWidth, int marginHeight)
{
    m_image = QImage(width, height, QImage::Format_RGB32);
    // The HU crops the margins away; keep all content inside the safe area.
    m_safe = QRect(marginWidth / 2, marginHeight / 2, width - marginWidth, height - marginHeight);
    layout();
}

void CarScreen::setNight(bool night) { m_night = night; }

// Colours of the chosen look (day or night variant); the radio pages get the station logo's colour
Palette CarScreen::pal() const
{
    return Themes::palette(m_look, m_night, m_ambience);
}

void CarScreen::setInfo(const QString &headUnit, const QString &encoder)
{
    m_headUnit = headUnit;
    m_encoder = encoder;
}

void CarScreen::setStats(double fps, double kbps)
{
    m_fps = fps;
    m_kbps = kbps;
}

void CarScreen::layout()
{
    const int h = m_safe.height();
    // Strip on the driver side (left), about 84 px on 800x480
    const int rwFull = barSize();
    const int rw = int(rwFull * m_layoutFrac + 0.5); // slides in / out (hidden bar)
    const Page pages[] = {Home, Navigation, Music, Phone, Apps};
    const int pad = padding();
    m_railItems.clear();
    if (m_bottomBar) {
        // Bar at the bottom: clock + status | five pages | next turn / music / weather
        if (m_barPos == 2) { // top: slides in from above
            m_rail = QRect(m_safe.left(), m_safe.top() - (rwFull - rw), m_safe.width(), rwFull);
            m_area = m_safe.adjusted(0, rw, 0, 0);
        } else {
            m_rail = QRect(m_safe.left(), m_safe.bottom() + 1 - rw, m_safe.width(), rwFull);
            m_area = m_safe.adjusted(0, 0, 0, -rw);
        }
        m_body = m_area.adjusted(pad, pad, -pad, -pad);
        const int clockW = h * 96 / 480;
        const int itemW = h * 80 / 480, itemH = rwFull - h * 10 / 480, gap = h * 4 / 480;
        for (int i = 0; i < 5; ++i)
            m_railItems.append({QRect(m_rail.left() + clockW + i * (itemW + gap), m_rail.top() + (rwFull - itemH) / 2, itemW, itemH), pages[i]});
        m_statusRect = QRect(m_rail.left(), m_rail.top(), clockW, rwFull);
    } else {
    m_rail = QRect(m_safe.left() - (rwFull - rw), m_safe.top(), rwFull, h);
    m_area = m_safe.adjusted(rw, 0, 0, 0);
    m_body = m_area.adjusted(pad, pad, -pad, -pad);
    const int itemW = rw * 88 / 104, itemH = h * 58 / 480, gap = h * 2 / 480;
    const int top = m_safe.top() + h * 78 / 480;
    for (int i = 0; i < 5; ++i)
        m_railItems.append({QRect(m_rail.left() + (rwFull - itemW) / 2, top + i * (itemH + gap), itemW, itemH), pages[i]});
    m_statusRect = QRect(m_rail.left(), m_safe.top(), rwFull, top - m_safe.top() - gap);
    }

    m_tiles.clear();
    const QRect area = m_body;
    const int tgap = pad;
    const struct { Page p; const char *t; } defs[] = {{Navigation, "Navigation"}, {Music, "Musik"}, {Phone, "Telefon"}};
    const int n = 3;
    const int w = (area.width() - (n - 1) * tgap) / n;
    for (int i = 0; i < n; ++i)
        m_tiles.append({QRect(area.left() + i * (w + tgap), area.top(), w, area.height()), defs[i].p,
                        QString::fromUtf8(defs[i].t), QString()});
    // Music page: "Liste" on the driver side, transport buttons centred in the rest
    const int pb = h / 5;
    const int listW = m_safe.height() / 8 * 5 / 2;
    const int cx = (m_body.left() + listW + pad + m_body.right()) / 2;
    m_playButton = QRect(cx - pb / 2, m_body.bottom() - pb, pb, pb);
    m_prevButton = m_playButton.translated(-pb * 2, 0);
    m_nextButton = m_playButton.translated(pb * 2, 0);
    layoutApps();
}

bool CarScreen::subLevel() const
{
    switch (m_page) {
    case Navigation: return m_navView != 0 || (m_map && m_navChoosing);
    case Music: return m_musicKb || m_musicListOn;
    case Phone: return m_phoneDetail >= 0;
    case NotesPage: return m_noteOpen >= 0;
    case VideoPage: return m_videoKb || m_videoView == 1 || m_videoInList;
    case GamesPage: return m_games.game() != MiniGames::Menu;
    default: return false;
    }
}

QString CarScreen::subTitle() const
{
    if (m_page == Navigation)
        return m_navView == 4 ? QStringLiteral("Fahrzeug") : m_navView == 1 ? QStringLiteral("Adresse") : m_navView == 2 ? QStringLiteral("Kontakte")
               : m_navView == 3 ? (m_fuelList ? QStringLiteral("Tankstellen") : QStringLiteral("Suchergebnisse")) : QStringLiteral("Ziel wählen");
    if (m_page == Music) return m_musicKb ? QStringLiteral("Suche") : QStringLiteral("Liste");
    if (m_page == Phone) return m_contacts.value(m_phoneDetail).name;
    if (m_page == VideoPage) return m_videoKb ? m_kbHint : m_videoView == 1 ? m_videoState.title : m_videoListTitle;
    if (m_page == GamesPage) return m_games.title();
    if (m_page == NotesPage) return m_noteReplying ? QStringLiteral("Schnellantwort") : QStringLiteral("Benachrichtigung");
    return QString();
}

// Back to the top level of the current page (tap on its own button in the strip)
void CarScreen::leaveSubLevel()
{
    m_navView = 0;
    m_navChoosing = false;
    m_musicKb = false;
    m_musicListOn = false;
    m_phoneDetail = -1;
    m_noteOpen = -1;
    m_noteReplying = false;
    if (m_videoView == 1) emit videoCommand(QStringLiteral("pause")); // leaving the player: picture would be gone
    m_videoKb = false;
    m_videoView = 0;
    m_videoPick = false;
    if (m_page == VideoPage && m_videoInList) {
        m_videoInList = false;
        emit videoCommand(QStringLiteral("lists"));
    }
}

void CarScreen::infoLines(QStringList *keys, QStringList *vals) const
{
    *keys = QStringList{QStringLiteral("SailAuto"), QStringLiteral("Auto"), QStringLiteral("Bild"),
             QStringLiteral("Anzeige"), QStringLiteral("Dienste"), QStringLiteral("Fahrzeug")};
    *vals = QStringList{m_version, m_headUnit.isEmpty() ? QStringLiteral("?") : m_headUnit,
             QStringLiteral("%1×%2 · %3 · %4 fps · %5 kbit/s").arg(m_image.width()).arg(m_image.height())
                 .arg(m_encoder).arg(m_fps, 0, 'f', 1).arg(m_kbps, 0, 'f', 0),
             (m_night ? QStringLiteral("dunkel") : QStringLiteral("hell"))
                 + (m_nightWhy.isEmpty() || m_themeChoice == 1 || m_themeChoice == 2 ? QString() : QStringLiteral(" · ") + m_nightWhy),
             m_servicesInfo.isEmpty() ? QStringLiteral("?") : m_servicesInfo,
             m_carInfo.isEmpty() ? QStringLiteral("keine Daten") : m_carInfo};
}

void CarScreen::showNotification(const QString &app, const QString &title, const QString &body, const QString &action)
{
    if (m_banners.size() >= 5) m_banners.removeFirst(); // flood: keep the newest
    m_banners.append({app, title, body, action});
    if (m_banners.size() == 1) m_bannerClock.start();
}

double CarScreen::controlsOpacity() const
{
    if (!m_hideControls || !m_handKnown || m_parked) return 1.0;
    const double t = m_handClock.isValid() ? m_handClock.elapsed() / 1000.0 : 99;
    if (m_handNear) return qMin(1.0, 0.15 + t / 0.25);       // in fast
    return t < 4.0 ? 1.0 : qMax(0.0, 1.0 - (t - 4.0) / 0.8); // out slowly after 4 s
}

void CarScreen::drawBell(QPainter &p)
{
    m_bellRect = QRect();
    if ((m_unread <= 0 && !m_reading) || callFullScreen()) return;
    if (m_page == NotesPage && !m_reading) return; // the page itself shows them (and has buttons there)
    const Palette c = pal();
    const int d = qMax(48, m_safe.height() / 8);
    const int pad = padding();
    QRect r(m_area.right() - pad - d, m_area.bottom() - pad - d - m_safe.height() / 14, d, d);
    const bool onMap = m_page == Navigation && m_map && !m_navChoosing;
    // above the small player, not on its button
    if (onMap && m_miniPlayerShown) r.moveTop(m_area.bottom() - pad - m_safe.height() / 32 - mapCardHeight() - uiGap() - d);
    m_bellRect = r.adjusted(-6, -6, 6, 6); // easy to hit
    p.save();
    p.setPen(Qt::NoPen);
    if (!onMap) {
        p.setBrush(QColor(0, 0, 0, 70));
        p.drawEllipse(QRectF(r).translated(0, 3));
    }
    p.setBrush(onMap ? mapGlass(m_reading ? c.accent : QColor()) : m_reading ? c.accent : c.panel);
    p.drawEllipse(r);
    drawMdi(p, QRectF(r).adjusted(d * 0.25, d * 0.25, -d * 0.25, -d * 0.25),
            m_reading ? QStringLiteral("pause") : QStringLiteral("bell"), m_reading ? onAccent() : c.accent);
    if (!m_reading && m_unread > 0) { // count badge
        const int bd = d * 9 / 20;
        const QRect br(r.right() - bd * 2 / 3, r.top() - bd / 4, bd, bd);
        p.setBrush(QColor(220, 60, 50));
        p.drawEllipse(br);
        QFont f = p.font();
        f.setBold(true);
        f.setPixelSize(bd * 3 / 5);
        p.setFont(f);
        p.setPen(Qt::white);
        p.drawText(br, Qt::AlignCenter, m_unread > 9 ? QStringLiteral("9+") : QString::number(m_unread));
    }
    p.restore();
}

void CarScreen::showSummary(const QString &title, const QStringList &lines, int score, const QString &tip)
{
    m_summary.title = title;
    m_summary.lines = lines;
    m_summary.score = score;
    m_summary.tip = tip;
    m_summaryClock.start();
}

void CarScreen::drawSummary(QPainter &p)
{
    m_summaryRect = QRect();
    if (!m_summaryClock.isValid() || m_summaryClock.elapsed() > 45000 || callFullScreen()) return;
    const Palette c = pal();
    const QRect full(m_safe);
    p.fillRect(full, QColor(0, 0, 0, 140));
    const int pad = padding();
    const QRect r = full.adjusted(full.width() / 10, full.height() / 9, -full.width() / 10, -full.height() / 9);
    m_summaryRect = r;
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(r, 20, 20);
    QFont f = p.font();
    const int bar = qMax(40, full.height() / 8);
    // title
    f.setBold(true);
    f.setPixelSize(bar * 9 / 20);
    p.setFont(f);
    p.setPen(c.text);
    const int is = bar * 3 / 5;
    drawMdi(p, QRectF(r.left() + pad * 2, r.top() + pad * 2, is, is), QStringLiteral("marker"), c.accent);
    drawFit(p, QRect(r.left() + pad * 3 + is, r.top() + pad * 2, r.width() - pad * 5 - is, is), Qt::AlignLeft | Qt::AlignVCenter, m_summary.title);
    const int top = r.top() + pad * 3 + is;
    const int bottomTip = m_summary.tip.isEmpty() ? 0 : bar * 3 / 4;
    // score circle
    int left = r.left() + pad * 2;
    if (m_summary.score >= 0) {
        const int d = qMin(r.height() - (top - r.top()) - bottomTip - pad * 3, r.width() / 3);
        const QRectF cr(left, top + pad, d, d);
        const QColor sc = m_summary.score >= 75 ? QColor(60, 180, 110) : m_summary.score >= 50 ? c.accent : QColor(224, 160, 48);
        p.setPen(QPen(c.panelPressed, d / 10.0));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(cr.adjusted(d / 20.0, d / 20.0, -d / 20.0, -d / 20.0));
        p.setPen(QPen(sc, d / 10.0, Qt::SolidLine, Qt::RoundCap));
        p.drawArc(cr.adjusted(d / 20.0, d / 20.0, -d / 20.0, -d / 20.0), 90 * 16, -int(360 * 16 * m_summary.score / 100.0));
        f.setPixelSize(d * 2 / 5);
        p.setFont(f);
        p.setPen(c.text);
        p.drawText(cr.adjusted(0, -d / 12.0, 0, -d / 12.0), Qt::AlignCenter, QString::number(m_summary.score));
        f.setPixelSize(qMax(12, d / 9));
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        p.drawText(cr.adjusted(0, d * 0.22, 0, d * 0.22), Qt::AlignCenter, QStringLiteral("Effizienz"));
        left += d + pad * 3;
    }
    // facts
    f.setBold(false);
    const int lh = qMax(22, (r.bottom() - top - bottomTip - pad * 2) / qMax(1, int(m_summary.lines.size())));
    f.setPixelSize(qMin(bar * 2 / 5, lh * 2 / 3));
    p.setFont(f);
    p.setPen(c.text);
    for (int i = 0; i < m_summary.lines.size(); ++i)
        drawFit(p, QRect(left, top + i * lh, r.right() - pad * 2 - left, lh), Qt::AlignLeft | Qt::AlignVCenter, m_summary.lines[i]);
    if (!m_summary.tip.isEmpty()) {
        f.setPixelSize(bar * 7 / 20);
        p.setFont(f);
        p.setPen(c.accent);
        drawFit(p, QRect(r.left() + pad * 2, r.bottom() - bottomTip - pad, r.width() - pad * 4, bottomTip), Qt::AlignLeft | Qt::AlignVCenter,
                QStringLiteral("Tipp: ") + m_summary.tip);
    }
}

void CarScreen::drawBanner(QPainter &p)
{
    if (m_banners.isEmpty()) return;
    if (m_bannerClock.elapsed() > 8000) {
        m_banners.removeFirst();
        m_bannerClock.start();
        if (m_banners.isEmpty()) {
            m_bannerRect = QRect();
            return;
        }
    }
    const Palette c = pal();
    const Banner &b = m_banners.first();
    const int bar = m_safe.height() / 8;
    m_bannerRect = QRect(m_body.left(), m_body.top(), m_body.width(), bar * 2 + bar / 2);
    p.setPen(QPen(c.accent, 2));
    p.setBrush(c.panelPressed);
    p.drawRoundedRect(m_bannerRect, kCorner, kCorner);
    const QRect in = m_bannerRect.adjusted(bar / 3, bar / 6, -bar / 3, -bar / 6);
    QFont f = p.font();
    f.setPixelSize(bar * 3 / 10);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.accent);
    const QString head = b.app + (m_banners.size() > 1 ? QStringLiteral("  (+%1)").arg(m_banners.size() - 1) : QString());
    {
        const int is = bar * 2 / 5;
        drawMdi(p, QRectF(in.left(), in.top() + (bar / 2 - is) / 2.0, is, is), QStringLiteral("bell"), c.accent);
        drawFit(p, QRect(in.left() + is + 8, in.top(), in.width() - is - 8, bar / 2), Qt::AlignLeft | Qt::AlignVCenter, head);
    }
    f.setPixelSize(bar * 9 / 20);
    p.setFont(f);
    p.setPen(c.text);
    const QRect titleR(in.left(), in.top() + bar / 2, in.width(), bar * 2 / 3);
    drawFit(p, titleR, Qt::AlignLeft | Qt::AlignVCenter, b.title);
    f.setBold(false);
    f.setPixelSize(bar * 2 / 5);
    p.setFont(f);
    p.setPen(m_parked ? c.text : c.dim);
    const QString body = m_parked ? b.body : (b.body.isEmpty() ? QString() : QStringLiteral("Text nur im Stand"));
    const QRect bodyR(in.left(), titleR.bottom(), in.width(), in.bottom() - titleR.bottom());
    drawFit(p, bodyR, Qt::AlignLeft | Qt::AlignVCenter,
               QString(body).replace(QLatin1Char('\n'), QLatin1Char(' ')));
}

// Everything lying on the map looks the same: one see-through ground, one corner
// radius, no frames. Two heights: cards (turn, arrival, player, speed) and rows
// (lanes, warning, buttons, 1/8 of the screen).

// Live state on the strip buttons: route running (Karte), music playing (Musik)
void CarScreen::drawRailBadge(QPainter &p, const QRect &item, int index, bool on)
{
    if (on) return;
    const Palette c = pal();
    const int s = qMax(8, item.height() / 6);
    const QPoint corner(item.center().x() + item.height() * 15 / 58, item.top() + item.height() * 6 / 58);
    if (index == 1 && m_nav.running) {
        p.setPen(QPen(lightUi() ? c.bg : c.panel, 2));
        p.setBrush(QColor(40, 170, 80));
        p.drawEllipse(QRect(corner.x() - s / 2, corner.y() - s / 2, s, s));
    } else if (index == 2 && m_hasPlayer && m_mediaPlaying) {
        // three small bars, moving
        const qint64 t = QDateTime::currentMSecsSinceEpoch();
        const int bw = qMax(2, s / 4), bh = s + 2;
        p.setPen(Qt::NoPen);
        p.setBrush(c.accent);
        for (int k = 0; k < 3; ++k) {
            const double ph = std::sin(t / 160.0 + k * 2.1) * 0.5 + 0.5;
            const int hh = qMax(2, int(bh * (0.3 + 0.7 * ph)));
            p.drawRect(QRect(corner.x() - bw * 2 + k * (bw + 1), corner.y() + bh / 2 - hh, bw, hh));
        }
    }
}

void CarScreen::drawVolume(QPainter &p)
{
    if (m_volume < 0 || !m_volumeClock.isValid() || m_volumeClock.elapsed() > 2000) return;
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    const QRect box(m_area.center().x() - m_area.width() * 3 / 10, m_body.bottom() - bar * 3 / 2, m_area.width() * 3 / 5, bar * 3 / 2);
    QColor bg = c.bg;
    bg.setAlpha(250);
    p.setPen(Qt::NoPen);
    p.setBrush(bg);
    p.setPen(QPen(c.accent, 2));
    p.drawRoundedRect(box, kCorner, kCorner);
    p.setPen(Qt::NoPen);
    const int is = box.height() / 2;
    drawMdi(p, QRectF(box.left() + 14, box.center().y() - is / 2.0, is, is),
            m_volume == 0 ? QStringLiteral("volume_off") : QStringLiteral("volume"), c.accent);
    const QRect track(box.left() + 28 + is, box.center().y() - 4, box.width() - 56 - is - bar * 3 / 2, 8);
    p.setBrush(c.panel);
    p.drawRoundedRect(track, 4, 4);
    p.setBrush(c.accent);
    p.drawRoundedRect(QRect(track.left(), track.top(), track.width() * qBound(0, m_volume, 100) / 100, track.height()), 4, 4);
    QFont f = p.font();
    f.setPixelSize(bar * 2 / 5);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    p.drawText(QRect(track.right() + 10, box.top(), box.right() - track.right() - 14, box.height()), Qt::AlignCenter,
               QStringLiteral("%1 %").arg(m_volume));
}

void CarScreen::showLoading(const QString &name, const QImage &icon)
{
    m_loadingName = name;
    m_loadingIcon = icon;
    m_loadingClock.start();
}

void CarScreen::drawLoading(QPainter &p)
{
    if (m_loadingName.isEmpty()) return;
    if (m_loadingClock.elapsed() > 15000) {
        m_loadingName.clear();
        return;
    }
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    const QRect area = m_area;
    p.fillRect(area, c.bg);
    const int is = area.height() / 3;
    const QRect iconR(area.center().x() - is / 2, area.top() + area.height() / 6, is, is);
    if (!m_loadingIcon.isNull()) p.drawImage(iconR, m_loadingIcon);
    // Spinner around the icon
    const int pad = is / 6;
    p.setPen(QPen(c.accent, qMax(4, is / 18), Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    const int start = int((m_loadingClock.elapsed() % 1200) * 360 / 1200);
    p.drawArc(iconR.adjusted(-pad, -pad, pad, pad), -start * 16, 100 * 16);
    QFont f = p.font();
    f.setPixelSize(bar / 2);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    drawFit(p, QRect(area.left() + 20, iconR.bottom() + pad + 16, area.width() - 40, bar), Qt::AlignCenter,
            m_loadingName + QStringLiteral(" wird gestartet"));
}

void CarScreen::setApps(const QVector<CarApp> &apps)
{
    m_apps = apps;
    m_appPage = 0;
    layoutApps();
}

void CarScreen::layoutApps()
{
    const QRect body = m_body;
    const int perPage = 8;
    const int pages = qMax(1, (m_apps.size() + perPage - 1) / perPage);
    m_appPage = qBound(0, m_appPage, pages - 1);
    m_appPrev = m_appNext = QRect();
    const QRect grid = pages > 1 ? pagerColumn(body, &m_appPrev, &m_appNext) : body;
    const int gap = uiGap();
    const int cw = (grid.width() - 3 * gap) / 4;
    const int ch = (grid.height() - gap) / 2;
    m_appRects.clear();
    const int first = m_appPage * perPage;
    for (int i = first; i < qMin(m_apps.size(), first + perPage); ++i) {
        const int k = i - first;
        m_appRects.append(QRect(grid.left() + (k % 4) * (cw + gap), grid.top() + (k / 4) * (ch + gap), cw, ch));
    }
}

void CarScreen::setNowPlaying(bool hasPlayer, const QString &player, const QString &title, const QString &artist,
                              const QString &album, const QImage &art, bool playing, qint64 posMs, qint64 lenMs)
{
    m_hasPlayer = hasPlayer;
    m_player = player;
    m_title = title;
    m_artist = artist;
    m_album = album;
    m_art = art;
    m_mediaPlaying = playing;
    m_posMs = posMs;
    m_lenMs = lenMs;
    m_posClock.start();
}

void CarScreen::touch(int action, int x, int y)
{
    m_touch = QPoint(x, y);
    if (m_page == Phone && m_phoneDetail < 0 && !callFullScreen()) {
        if (action == 0) {
            m_dragStartY = y;
            m_dragStartScroll = m_phoneScroll;
            m_dragMoved = false;
        } else if (action == 2 && m_phoneList.contains(QPoint(x, m_dragStartY))) {
            if (qAbs(y - m_dragStartY) > 12) m_dragMoved = true;
            if (m_dragMoved) m_phoneScroll = m_dragStartScroll - (y - m_dragStartY);
        }
    }
    if (action == 0 && m_hideRail && m_railFrac < 0.5 && !videoFullscreen()
        && (m_barPos == 2 ? y < m_safe.top() + barSize() : m_bottomBar ? y > m_safe.bottom() - barSize()
                                                                        : x < m_safe.left() + barSize())) {
        m_lastPress.start(); // the bar was hidden: this touch only brings it
        m_railBlocked = 1;
        return;
    }
    if (m_railBlocked) { // rest of that touch
        if (action == 1) m_railBlocked = 0;
        return;
    }
    // the games get the whole touch (press, drags, release) when it starts on them
    if (action == 0 && m_page == GamesPage && m_body.contains(m_touch) && !(!m_subBack.isNull() && m_subBack.contains(m_touch)))
        m_gameTouch = true;
    if (m_gameTouch) {
        if (action == 0) m_lastPress.start();
        m_games.touch(action, m_touch);
        if (action == 1) m_gameTouch = false;
        return;
    }
    if (action == 0) { // press
        m_lastPress.start();
        m_pressClock.start();
        m_pressedTile = -1;
        m_pressedApp = -1;
        if (m_page == Home)
            for (int i = 0; i < m_tiles.size(); ++i)
                if (m_tiles[i].rect.contains(m_touch)) m_pressedTile = i;
        if (m_page == Apps)
            for (int i = 0; i < m_appRects.size(); ++i)
                if (m_appRects[i].contains(m_touch)) m_pressedApp = i;
    } else if (action == 1) { // release
        for (const CallButton &b : m_callButtons) {
            if (b.rect.contains(m_touch)) {
                emit callAction(b.action);
                m_pressedTile = -1;
                m_pressedApp = -1;
                return;
            }
        }
        if (callFullScreen()) return; // nothing else is reachable while it rings
        if (!m_loadingName.isEmpty()) { // tap closes the loading screen
            m_loadingName.clear();
            m_pressedTile = -1;
            return;
        }
        if (m_summaryClock.isValid() && !m_summaryRect.isNull()) { // tap anywhere closes the summary
            m_summaryClock.invalidate();
            m_summaryRect = QRect();
            m_pressedTile = -1;
            m_pressedApp = -1;
            return;
        }
        if (!m_bellRect.isNull() && m_bellRect.contains(m_touch)) {
            emit readRequested();
            m_pressedTile = -1;
            m_pressedApp = -1;
            return;
        }
        if (!m_banners.isEmpty() && m_bannerRect.contains(m_touch)) {
            const Banner b = m_banners.first();
            const QString action = b.action;
            m_banners.removeFirst();
            if (action == QLatin1String("fuel")) openFuel();
            else if (action.startsWith(QStringLiteral("note:"))) {
                openNotes(action.mid(5).toInt());
                emit readOne(b.app, b.title, b.body); // read aloud too, if switched on
            }
            else if (action.startsWith(QStringLiteral("emit:"))) emit bannerAction(action.mid(5));
            else if (action == QLatin1String("weather")) { openWeather(0); m_wxWarnOpen = !m_weather.warnings.isEmpty(); }
            else if (action.isEmpty()) emit readOne(b.app, b.title, b.body); // read this one aloud
            m_bannerClock.start();
            m_pressedTile = -1;
            m_pressedApp = -1;
            return;
        }
        if (videoFullscreen()) { // the whole screen is the player
            videoTap();
            m_pressedTile = -1;
            return;
        }
        if (m_statusRect.contains(m_touch)) {
            m_page = Info;
            m_pressedTile = -1;
            return;
        }
        if (!m_ctxRect.isNull() && m_ctxRect.contains(m_touch)) {
            if (m_ctxKind == 1) {
                m_page = Navigation;
                m_navChoosing = false;
                m_navView = 0;
            } else if (m_ctxKind == 2) {
                // tap: play/pause, hold: music page
                if (m_pressClock.isValid() && m_pressClock.elapsed() > 600) m_page = Music;
                else emit mediaCommand(QStringLiteral("playpause"));
            } else if (m_ctxKind == 4) {
                // tap: next station, hold: Autoradio page
                if (m_pressClock.isValid() && m_pressClock.elapsed() > 600) m_page = CarRadioPage;
                else if (m_radioCmds.contains(QStringLiteral("next"))) emit carRadioCommand(QStringLiteral("next"));
                else m_page = CarRadioPage;
            } else if (m_ctxKind == 3) {
                m_page = WeatherPage;
                emit tapped(QStringLiteral("Wetter"));
            }
            m_pressedTile = -1;
            return;
        }
        for (const RailItem &it : m_railItems)
            if (it.rect.contains(m_touch)) {
                if (it.page == m_page) {
                    leaveSubLevel(); // own button again: back to the top level
                } else {
                    m_page = it.page;
                    if (m_page == Navigation) { m_navChoosing = false; m_navView = 0; } // map first
                }
                m_pressedTile = -1;
                m_pressedApp = -1;
                return;
            }
        if (m_page == Home && !m_homeButtons.isEmpty()) {
            for (const HomeButton &b : m_homeButtons)
                if (b.rect.contains(m_touch)) {
                    homeAction(b.action);
                    break;
                }
        } else if (m_page == Home) {
            if (m_pressedTile >= 0 && m_tiles[m_pressedTile].rect.contains(m_touch)) {
                m_page = m_tiles[m_pressedTile].page;
                if (m_page == Navigation) { m_navChoosing = false; m_navView = 0; } // map first
                emit tapped(m_tiles[m_pressedTile].title);
            }
        } else if (!m_subBack.isNull() && m_subBack.contains(m_touch)) {
            if (m_page == Navigation && m_navView == 4) { // vehicles: opened from the map
                m_navView = 0;
                m_navChoosing = false;
            } else if (m_page == Navigation && m_navView != 0) {
                m_navView = 0;
            } else if (m_page == Navigation && m_map && m_navChoosing) {
                m_navChoosing = false;
            } else if (m_page == Music && m_musicKb) {
                m_musicKb = false;
            } else if (m_page == Music && m_musicListOn) {
                emit musicListBack();
            } else if (m_page == Phone && m_phoneDetail >= 0) {
                m_phoneDetail = -1; // back to the list first
            } else if (m_page == VideoPage && (m_videoKb || m_videoView == 1 || m_videoInList)) {
                if (m_videoKb) m_videoKb = false;
                else if (m_videoView == 1) { m_videoView = 0; m_videoPick = false; emit videoCommand(QStringLiteral("pause")); }
                else { m_videoInList = false; m_videoLoading = true; emit videoCommand(QStringLiteral("lists")); }
            } else if (m_page == GamesPage && m_games.game() != MiniGames::Menu) {
                m_games.back();
            } else if (m_page == NotesPage && m_noteOpen >= 0) {
                if (m_noteReplying) m_noteReplying = false; // replies -> the note -> the list
                else m_noteOpen = -1;
            } else {
                m_page = Home;
                emit tapped(QStringLiteral("Zurück"));
            }
        } else if (m_page == Info) {
            for (int k = 0; k < 3; ++k)
                if (m_infoTabs[k].contains(m_touch)) m_infoTab = k;
            if (m_setUp.contains(m_touch)) --m_settingsPage;
            else if (m_setDown.contains(m_touch)) ++m_settingsPage;
            for (const SettingSeg &sg : m_settingSegs)
                if (sg.rect.contains(m_touch)) {
                    for (SettingRow &sr : m_settingRows) // show the choice at once
                        if (sr.key == sg.key) sr.current = sr.values.indexOf(sg.value);
                    emit settingPicked(sg.key, sg.value);
                    break;
                }
        } else if (m_page == VideoPage) {
            videoTap();
        } else if (m_page == NotesPage) {
            for (const auto &b : m_noteBtns)
                if (b.first.contains(m_touch)) {
                    noteAction(b.second);
                    break;
                }
        } else if (m_page == WeatherPage) {
            for (int k = 0; k < 4; ++k)
                if (m_wxTabs[k].contains(m_touch)) { m_wxTab = k; m_wxWarnOpen = false; }
            if (m_wxTab == 0 && !m_wxWarnRect.isNull() && m_wxWarnRect.contains(m_touch)) m_wxWarnOpen = !m_wxWarnOpen;
            else if (m_wxTab == 0 && m_wxWarnOpen && m_body.contains(m_touch) && !m_wxTabs[0].contains(m_touch)) m_wxWarnOpen = false;
        } else if (m_page == Phone) {
            if (!m_dragMoved) phoneTap(m_touch);
            m_dragMoved = false;
        } else if (m_page == Navigation) {
            for (const NavButton &b : m_navButtons)
                if (b.rect.contains(m_touch)) {
                    navButtonTapped(b);
                    break;
                }
        } else if (m_page == Apps) {
            if (m_appPrev.contains(m_touch) && m_appPage > 0) {
                --m_appPage;
                layoutApps();
            } else if (m_appNext.contains(m_touch) && (m_appPage + 1) * 8 < m_apps.size()) {
                ++m_appPage;
                layoutApps();
            } else if (m_pressedApp >= 0 && m_pressedApp < m_appRects.size() && m_appRects[m_pressedApp].contains(m_touch)) {
                const CarApp &a = m_apps[m_appPage * 8 + m_pressedApp];
                emit launchApp(a.id);
                if (a.media && !a.id.startsWith(QLatin1String("sailauto:"))) m_page = Music; // its player shows up there
            }
            m_pressedApp = -1;
        } else if (m_page == Music && m_musicKb) {
            for (const NavButton &b : m_navButtons)
                if (b.rect.contains(m_touch)) {
                    if (b.kind == QLatin1String("search")) {
                        const QString t = m_navInput.trimmed();
                        if (!t.isEmpty()) { m_musicKb = false; m_navInput.clear(); emit radioSearch(t); }
                    } else if (b.kind == QLatin1String("cancel")) {
                        m_musicKb = false;
                    } else {
                        navButtonTapped(b); // keys, backspace
                    }
                    break;
                }
        } else if (m_page == Music && m_musicListOn) {
            if (m_mlUp.contains(m_touch)) --m_musicListPage;
            else if (m_mlDown.contains(m_touch)) ++m_musicListPage;
            else
                for (const auto &row : m_musicRows)
                    if (row.first.contains(m_touch)) {
                        m_musicListOn = false;          // the controller may open the next level
                        emit musicListPicked(row.second);
                        break;
                    }
        } else if (m_page == Music && m_listButton.contains(m_touch)) {
            emit musicListRequested();
        } else if (m_page == Music && m_hasPlayer && !m_musicNavRect.isNull() && m_musicNavRect.contains(m_touch)) {
            m_page = Navigation;
            m_navChoosing = false;
            m_navView = 0;
        } else if (m_page == Music && m_hasPlayer) {
            if (m_playButton.contains(m_touch)) emit mediaCommand(QStringLiteral("playpause"));
            else if (m_prevButton.contains(m_touch)) emit mediaCommand(QStringLiteral("previous"));
            else if (m_nextButton.contains(m_touch)) emit mediaCommand(QStringLiteral("next"));
            else if (m_lenMs > 0 && m_progressRect.adjusted(0, -24, 0, 24).contains(m_touch))
                emit mediaSeek(double(m_touch.x() - m_progressRect.left()) / qMax(1, m_progressRect.width()));
        } else if (m_page == CarRadioPage) {
            for (const auto &b : m_radioBtns)
                if (b.first.contains(m_touch)) {
                    const bool hold = m_pressClock.isValid() && m_pressClock.elapsed() > 700;
                    if (b.second == QLatin1String("list")) { m_radioListOn = true; m_radioListPage = 0; }
                    else if (b.second == QLatin1String("listclose")) m_radioListOn = false;
                    else if (b.second == QLatin1String("listpage")) ++m_radioListPage;
                    else if (b.second.startsWith(QLatin1String("tune:")))
                        emit carRadioCommand(hold && b.second.startsWith(QLatin1String("tune:h:")) ? QStringLiteral("forget:") + b.second.mid(5)
                                                                                                    : b.second);
                    else if (b.second == QLatin1String("like") || m_radioCmds.contains(b.second)) emit carRadioCommand(b.second);
                    break;
                }
        } else if (m_page == Music && !m_hasPlayer) {
            if (!m_radioPrev.isNull() && m_radioPrev.contains(m_touch)) emit carRadioCommand(QStringLiteral("previous"));
            else if (!m_radioNext.isNull() && m_radioNext.contains(m_touch)) emit carRadioCommand(QStringLiteral("next"));
            else if (!m_radioCard.isNull() && m_radioCard.contains(m_touch)) m_page = CarRadioPage;
            // No player: start one of the music apps
            for (const auto &b : m_musicAppButtons)
                if (b.first.contains(m_touch)) {
                    emit launchApp(b.second);
                    break;
                }
        }
        m_pressedTile = -1;
    }
}

static QColor railColor(bool light, const QColor &bg)
{
    return light ? QColor(255, 255, 255) : bg.darker(150);
}

int CarScreen::barSize() const
{
    const int h = m_safe.height();
    return m_bottomBar ? qMax(48, h * 68 / 480) : qMax(76, qMin(m_safe.width() * 2 / 15, h * 104 / 480));
}

void CarScreen::drawRail(QPainter &p)
{
    const Palette c = pal();
    const int h = m_safe.height();
    p.fillRect(m_rail, railColor(lightUi(), c.bg));
    QFont f = p.font();
    if (m_bottomBar) {
        drawBottomBar(p);
        return;
    }
    // Clock and phone status (tap: Info)
    f.setPixelSize(h * 28 / 480);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    p.drawText(QRect(m_rail.left(), m_safe.top() + h * 6 / 480, m_rail.width(), h * 38 / 480), Qt::AlignCenter,
               QTime::currentTime().toString(QStringLiteral("HH:mm")));
    drawRailStatus(p, QRect(m_rail.left(), m_safe.top() + h * 46 / 480, m_rail.width(), h * 22 / 480));

    // Pages
    static const char *icons[] = {"home", "map", "music", "phone", "apps"};
    static const char *names[] = {"Start", "Karte", "Musik", "Telefon", "Apps"};
    for (int i = 0; i < m_railItems.size(); ++i) {
        const RailItem &it = m_railItems[i];
        const bool on = it.page == railPage(m_page);
        if (on) {
            p.setPen(Qt::NoPen);
            p.setBrush(c.panelPressed);
            p.drawRoundedRect(it.rect, it.rect.height() / 4, it.rect.height() / 4);
        }
        const int is = it.rect.height() * 30 / 58;
        const QColor col = on ? c.accent : c.dim;
        drawMdi(p, QRectF(it.rect.center().x() - is / 2.0, it.rect.top() + it.rect.height() * 5 / 58, is, is),
                QString::fromLatin1(icons[i]), col);
        drawRailBadge(p, it.rect, i, on);
        f.setPixelSize(qMax(11, h * 14 / 480));
        f.setBold(true);
        p.setFont(f);
        p.setPen(on ? c.accent : c.text);
        p.drawText(QRect(it.rect.left(), it.rect.top() + it.rect.height() * 36 / 58, it.rect.width(), it.rect.height() * 20 / 58),
                   Qt::AlignCenter, QString::fromUtf8(names[i]));
    }

    // What this page does not show: next turn, music, else the weather
    m_ctxKind = 0;
    m_ctxRect = QRect();
    const bool homeSplit = m_page == Home && m_map; // shows both itself
    const bool turn = m_nav.running && m_page != Navigation && !homeSplit && !(m_page == Music && m_musicNavShown);
    const bool music = m_hasPlayer && !m_title.isEmpty() && m_page != Music && !homeSplit
                       && !(m_page == Navigation && m_miniPlayerShown);
    const bool radio = radioMini() && m_page != Music && m_page != CarRadioPage && !homeSplit
                       && !(m_page == Navigation && m_miniPlayerShown);
    if (turn) m_ctxKind = 1;
    else if (music) m_ctxKind = 2;
    else if (radio) m_ctxKind = 4;
    else if (m_weather.valid && m_page != WeatherPage && !homeSplit) m_ctxKind = 3;
    if (!m_ctxKind) return;
    const int cw = m_railItems.first().rect.width(), ch = h * 82 / 480;
    m_ctxRect = QRect(m_rail.left() + (m_rail.width() - cw) / 2, m_safe.bottom() - padding() - ch + 1, cw, ch);
    p.setPen(Qt::NoPen);
    p.setBrush(lightUi() ? c.bg : c.panel); // the light strip is white already
    p.drawRoundedRect(m_ctxRect, cw / 5, cw / 5);
    const QRect in = m_ctxRect.adjusted(cw / 10, ch / 12, -cw / 10, -ch / 12);
    f.setPixelSize(h * 18 / 480);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    if (m_ctxKind == 1) {
        const int is = in.height() * 11 / 20;
        drawManeuver(p, QRect(in.center().x() - is / 2, in.top(), is, is), true);
        drawFit(p, QRect(in.left(), in.top() + is, in.width(), in.height() - is), Qt::AlignCenter, m_nav.manDist);
    } else if (m_ctxKind == 2) {
        const int is = qMin(in.width(), in.height() * 7 / 10);
        const QRect cr(in.center().x() - is / 2, in.top(), is, is);
        QPainterPath clip;
        clip.addRoundedRect(QRectF(cr), is / 6.0, is / 6.0);
        p.save();
        p.setClipPath(clip);
        if (!m_art.isNull()) {
            p.drawImage(cr, m_art);
        } else {
            QLinearGradient g(cr.topLeft(), cr.bottomRight());
            g.setColorAt(0, c.accent);
            g.setColorAt(1, c.panelPressed);
            p.fillRect(cr, g);
        }
        p.fillRect(cr, QColor(0, 0, 0, 70));
        p.restore();
        const int pi = is / 2;
        drawMdi(p, QRectF(cr.center().x() - pi / 2.0, cr.center().y() - pi / 2.0, pi, pi),
                m_mediaPlaying ? QStringLiteral("pause") : QStringLiteral("play"), Qt::white);
        f.setPixelSize(qMax(9, h * 12 / 480));
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        drawFit(p, QRect(in.left() - cw / 20, cr.bottom() + 1, in.width() + cw / 10, in.bottom() - cr.bottom()), Qt::AlignCenter, m_title);
    } else if (m_ctxKind == 4) {
        const int is = qMin(in.width(), in.height() * 7 / 10);
        const QRect cr(in.center().x() - is / 2, in.top(), is, is);
        drawRadioThumb(p, cr, c.panelPressed, c.accent);
        f.setPixelSize(qMax(9, h * 12 / 480));
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        drawFit(p, QRect(in.left() - cw / 20, cr.bottom() + 1, in.width() + cw / 10, in.bottom() - cr.bottom()), Qt::AlignCenter,
                m_radioStation.isEmpty() ? m_radioSong : m_radioStation);
    } else {
        const int is = in.height() * 11 / 20;
        drawWeatherIcon(p, QRectF(in.center().x() - is / 2.0, in.top(), is, is), m_weather.code, m_weather.day);
        drawFit(p, QRect(in.left(), in.top() + is, in.width(), in.height() - is), Qt::AlignCenter,
                QString::number(qRound(m_weather.temp)) + QStringLiteral("°"));
    }
}

void CarScreen::drawBottomBar(QPainter &p)
{
    const Palette c = pal();
    const int h = m_safe.height();
    const int bh = m_rail.height();
    QFont f = p.font();
    p.setPen(QPen(lightUi() ? QColor(0, 0, 0, 30) : QColor(255, 255, 255, 25), 1));
    if (m_barPos == 2) p.drawLine(m_rail.bottomLeft(), m_rail.bottomRight());
    else p.drawLine(m_rail.topLeft(), m_rail.topRight());
    // clock + status
    f.setPixelSize(h * 26 / 480);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    p.drawText(QRect(m_statusRect.left(), m_rail.top() + bh * 8 / 68, m_statusRect.width(), bh * 34 / 68), Qt::AlignCenter,
               QTime::currentTime().toString(QStringLiteral("HH:mm")));
    drawRailStatus(p, QRect(m_statusRect.left(), m_rail.top() + bh * 42 / 68, m_statusRect.width(), bh * 18 / 68));
    // pages
    static const char *icons[] = {"home", "map", "music", "phone", "apps"};
    static const char *names[] = {"Start", "Karte", "Musik", "Telefon", "Apps"};
    for (int i = 0; i < m_railItems.size(); ++i) {
        const RailItem &it = m_railItems[i];
        const bool on = it.page == railPage(m_page);
        if (on) {
            p.setPen(Qt::NoPen);
            p.setBrush(c.panelPressed);
            p.drawRoundedRect(it.rect, it.rect.height() / 4, it.rect.height() / 4);
        }
        const int is = it.rect.height() * 28 / 58;
        drawMdi(p, QRectF(it.rect.center().x() - is / 2.0, it.rect.top() + it.rect.height() * 5 / 58, is, is),
                QString::fromLatin1(icons[i]), on ? c.accent : c.dim);
        drawRailBadge(p, it.rect, i, on);
        f.setPixelSize(qMax(11, h * 13 / 480));
        p.setFont(f);
        p.setPen(on ? c.accent : c.text);
        p.drawText(QRect(it.rect.left(), it.rect.top() + it.rect.height() * 36 / 58, it.rect.width(), it.rect.height() * 20 / 58),
                   Qt::AlignCenter, QString::fromUtf8(names[i]));
    }
    // right: next turn / music / weather
    m_ctxKind = 0;
    m_ctxRect = QRect();
    const bool homeSplit = m_page == Home && m_map;
    if (m_nav.running && m_page != Navigation && !homeSplit && !(m_page == Music && m_musicNavShown)) m_ctxKind = 1;
    else if (m_hasPlayer && !m_title.isEmpty() && m_page != Music && !homeSplit && !(m_page == Navigation && m_miniPlayerShown))
        m_ctxKind = 2;
    else if (radioMini() && m_page != Music && m_page != CarRadioPage && !homeSplit && !(m_page == Navigation && m_miniPlayerShown))
        m_ctxKind = 4;
    else if (m_weather.valid && m_page != WeatherPage && !homeSplit) m_ctxKind = 3;
    if (!m_ctxKind) return;
    const int left = m_railItems.last().rect.right() + padding();
    m_ctxRect = QRect(left, m_rail.top() + bh / 8, m_rail.right() - padding() - left, bh * 3 / 4);
    if (m_ctxRect.width() < bh * 2) { m_ctxRect = QRect(); m_ctxKind = 0; return; }
    p.setPen(Qt::NoPen);
    p.setBrush(lightUi() ? c.bg : c.panel);
    p.drawRoundedRect(m_ctxRect, kCorner, kCorner);
    const QRect in = m_ctxRect.adjusted(10, 4, -10, -4);
    const int is = in.height() * 4 / 5;
    const QRect ir(in.left(), in.center().y() - is / 2, is, is);
    QString l1, l2;
    if (m_ctxKind == 1) {
        drawManeuver(p, ir, true);
        l1 = m_nav.manDist;
        l2 = m_nav.street;
    } else if (m_ctxKind == 2) {
        if (!m_art.isNull()) p.drawImage(ir, m_art);
        else drawMdi(p, QRectF(ir), QStringLiteral("music"), c.accent);
        l1 = m_title;
        l2 = m_artist;
    } else if (m_ctxKind == 4) {
        drawRadioThumb(p, ir, c.panelPressed, c.accent);
        l1 = m_radioSong.isEmpty() ? m_radioStation : m_radioSong;
        l2 = m_radioSong.isEmpty() ? QStringLiteral("Autoradio") : (m_radioArtist.isEmpty() ? m_radioStation : m_radioArtist);
    } else {
        drawWeatherIcon(p, QRectF(ir), m_weather.code, m_weather.day);
        l1 = QString::number(qRound(m_weather.temp)) + QStringLiteral("°");
        l2 = m_weather.place;
    }
    const QRect tr = in.adjusted(is + 10, 0, 0, 0);
    f.setPixelSize(in.height() * 2 / 5);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    drawFit(p, QRect(tr.left(), tr.top(), tr.width(), tr.height() / 2), Qt::AlignLeft | Qt::AlignBottom, l1);
    f.setBold(false);
    f.setPixelSize(in.height() * 3 / 10);
    p.setFont(f);
    p.setPen(c.dim);
    drawFit(p, QRect(tr.left(), tr.center().y() + 2, tr.width(), tr.height() / 2), Qt::AlignLeft | Qt::AlignTop, l2);
}

// Mobile network (technology + 4 bars) and battery, centred in r
void CarScreen::drawRailStatus(QPainter &p, const QRect &r)
{
    const Palette c = pal();
    QFont f = p.font();
    f.setPixelSize(qMax(8, r.height() * 11 / 18));
    f.setBold(true);
    const QFontMetrics fm(f);
    const int bh = r.height() * 11 / 18, bw = qMax(2, bh / 4);
    const QString tech = m_phone.signal >= 0 ? m_phone.tech + (m_phone.roaming ? QStringLiteral(" R") : QString()) : QString();
    const int techW = tech.isEmpty() ? 0 : fm.width(tech) + 3;
    const int barsW = m_phone.signal >= 0 ? 4 * bw + 3 * 2 : 0;
    const int battW = m_phone.battery >= 0 ? bh * 2 + 3 : 0;
    const int gap = r.height() / 3;
    const int total = techW + barsW + battW + ((barsW && battW) ? gap : 0);
    int x = r.center().x() - total / 2;
    const int base = r.center().y() + bh / 2;
    if (techW) {
        p.setFont(f);
        p.setPen(c.dim);
        p.drawText(QRect(x, r.top(), techW, r.height()), Qt::AlignLeft | Qt::AlignVCenter, tech);
        x += techW;
    }
    if (barsW) {
        const int bars = m_phone.signal >= 80 ? 4 : m_phone.signal >= 55 ? 3 : m_phone.signal >= 30 ? 2 : m_phone.signal > 5 ? 1 : 0;
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 4; ++i) {
            const int hh = bh * (i + 1) / 4;
            p.setBrush(i < bars ? c.text : c.panelPressed);
            p.drawRect(QRect(x + i * (bw + 2), base - hh, bw, hh));
        }
        x += barsW + gap;
    }
    if (battW) {
        const QRect body(x, base - bh, bh * 2, bh);
        const QColor fill = m_phone.charging ? QColor(60, 200, 90) : m_phone.battery < 20 ? QColor(230, 60, 50) : c.text;
        p.setPen(QPen(c.dim, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(body).adjusted(0.75, 0.75, -0.75, -0.75), 2.5, 2.5);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawRoundedRect(QRectF(body.left() + 2.5, body.top() + 2.5, (body.width() - 5) * qBound(0, m_phone.battery, 100) / 100.0,
                                 body.height() - 5), 1.5, 1.5);
        p.setBrush(c.dim);
        p.drawRect(QRect(body.right() + 1, body.center().y() - bh / 5, 2, bh * 2 / 5));
    }
}

void drawMdi(QPainter &p, const QRectF &r, const QString &name, const QColor &col)
{
    drawMdiIcon(p, r, name, col);
}

static void drawTileIcon(QPainter &p, const QRectF &r, int page, const QColor &col)
{
    drawMdi(p, r, page == 1 ? QStringLiteral("navigation") : page == 2 ? QStringLiteral("music")
                  : page == 4 ? QStringLiteral("phone") : QStringLiteral("info"), col);
}

// Page up / down button: panel with a chevron
// Page buttons: always on the driver's side, same width everywhere. Returns what is left for the list.
QRect CarScreen::pagerColumn(const QRect &area, QRect *up, QRect *down) const
{
    const int w = m_safe.height() / 8 + 10, gap = uiGap(), h = (area.height() - gap) / 2;
    *up = QRect(area.left(), area.top(), w, h);
    *down = QRect(area.left(), area.bottom() + 1 - h, w, h);
    return area.adjusted(w + gap, 0, 0, 0);
}

// Text on the accent colour
QColor CarScreen::onAccent() const { return lightUi() ? QColor(255, 255, 255) : pal().bg; }

// A page with nothing to show
void CarScreen::drawEmpty(QPainter &p, const QRect &r, const QString &text)
{
    p.save();
    QFont f = p.font();
    f.setPixelSize(m_safe.height() / 20);
    f.setBold(true);
    p.setFont(f);
    p.setPen(pal().dim);
    p.drawText(r.adjusted(padding(), 0, -padding(), 0), Qt::AlignCenter | Qt::TextWordWrap, text);
    p.restore();
}

void CarScreen::drawPager(QPainter &p, const QRect &r, bool up, bool enabled)
{
    const Palette c = pal();
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(r, kCorner, kCorner);
    const int is = qMin(r.width(), r.height()) * 3 / 5;
    drawMdi(p, QRectF(r.center().x() - is / 2.0, r.center().y() - is / 2.0, is, is), up ? QStringLiteral("up") : QStringLiteral("down"),
            enabled ? c.text : c.dim);
}

void CarScreen::drawHome(QPainter &p)
{
    const Palette c = pal();
    m_homeButtons.clear();
    if (m_map) {
        drawHomeSplit(p);
        return;
    }
    for (int i = 0; i < m_tiles.size(); ++i) {
        const Tile &t = m_tiles[i];
        p.setPen(Qt::NoPen);
        p.setBrush(i == m_pressedTile ? c.panelPressed : c.panel);
        p.drawRoundedRect(t.rect, kCorner, kCorner);
        QFont f = p.font();
        const int is = qMin(t.rect.width() * 2 / 5, t.rect.height() / 4);
        drawTileIcon(p, QRectF(t.rect.center().x() - is / 2.0, t.rect.top() + t.rect.height() * 0.28 - is / 2.0, is, is),
                     t.page == Navigation ? 1 : t.page == Music ? 2 : t.page == Phone ? 4 : 0, c.accent);
        f.setPixelSize(qMax(12, qMin(m_safe.height() / 16, t.rect.width() / 7)));
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        drawFit(p, t.rect.adjusted(6, t.rect.height() / 2, -6, 0), Qt::AlignCenter, t.title);
    }
}

void CarScreen::drawHomeSplit(QPainter &p)
{
    const Palette c = pal();
    const int h = m_safe.height(), bar = h / 8, pad = padding();
    const int colW = m_area.width() * 256 / 716;
    const QRect mapR(m_area.left(), m_area.top(), m_area.width() - colW, m_area.height());
    const QRect col(mapR.right() + 1 + pad, m_area.top() + pad, colW - 2 * pad, m_area.height() - 2 * pad);
    QFont f = p.font();

    // Map, with the next turn on it
    const QRect turnR(mapR.left() + pad, mapR.top() + pad, mapR.width() * 3 / 5, mapCardHeight());
    m_map->setCovered(m_nav.running ? QVector<QRectF>{QRectF(0, 0, turnR.width() + pad * 2, turnR.height() + pad * 2)}
                                    : QVector<QRectF>());
    styleMap();
    m_map->paint(p, mapR);
    m_homeButtons.append({mapR, QStringLiteral("map")});
    if (m_nav.running) {
        mapCard(p, turnR);
        const int is = turnR.height() - 16;
        drawManeuver(p, QRect(turnR.left() + 8, turnR.top() + 8, is, is), false);
        const QRect tr(turnR.left() + is + 18, turnR.top() + 6, turnR.width() - is - 26, turnR.height() - 12);
        f.setPixelSize(turnR.height() * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        drawFit(p, QRect(tr.left(), tr.top(), tr.width(), tr.height() * 11 / 20), Qt::AlignLeft | Qt::AlignVCenter, m_nav.manDist);
        f.setPixelSize(turnR.height() / 4);
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        drawFit(p, QRect(tr.left(), tr.top() + tr.height() * 11 / 20, tr.width(), tr.height() * 9 / 20), Qt::AlignLeft | Qt::AlignVCenter,
                m_nav.street.isEmpty() ? m_nav.narrative : m_nav.street);
    }

    // Cards on the right
    auto cardAt = [&](const QRect &r) {
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
    };
    const int cp = pad * 7 / 8; // inner padding
    int y = col.top();
    // 1. Music
    {
        const bool radio = radioMini();
        const int ch = (m_hasPlayer || radio) ? h * 190 / 480 : bar * 3 / 2;
        const QRect r(col.left(), y, col.width(), ch);
        cardAt(r);
        const QRect in = r.adjusted(cp, cp, -cp, -cp);
        if (radio) { // car radio: picture, station / song, station back / Autoradio / next
            const int cs = in.height() * 76 / 160;
            const QRect cr(in.left(), in.top(), cs, cs);
            drawRadioThumb(p, cr, c.panelPressed, c.accent);
            const QRect tr(cr.right() + cp, cr.top(), in.right() - cr.right() - cp, cs);
            f.setPixelSize(h * 19 / 480);
            f.setBold(true);
            p.setFont(f);
            p.setPen(c.text);
            const QString head = m_radioSong.isEmpty() ? m_radioStation : m_radioSong;
            // a one-line title leaves the line below room for artist and station on two lines
            const int split = QFontMetrics(f).width(head) <= tr.width() ? tr.height() * 2 / 5 : tr.height() * 3 / 5;
            drawFit(p, QRect(tr.left(), tr.top(), tr.width(), split), Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap, head);
            f.setPixelSize(h * 16 / 480);
            f.setBold(false);
            p.setFont(f);
            p.setPen(c.dim);
            drawFit(p, QRect(tr.left(), tr.top() + split + 2, tr.width(), tr.height() - split - 2), Qt::AlignLeft | Qt::AlignTop,
                    m_radioSong.isEmpty() ? QStringLiteral("Autoradio")
                                          : (m_radioStation.isEmpty() ? m_radioArtist : m_radioArtist + QStringLiteral(" · ") + m_radioStation));
            const int top = cr.bottom() + cp;
            const int bs = qMin(in.bottom() - top, h * 60 / 480);
            const int sb = bs * 52 / 60;
            const int cy = top + (in.bottom() - top) / 2;
            const QRect midR(in.center().x() - bs / 2, cy - bs / 2, bs, bs);
            const QRect prevR(in.left() + cp / 2, cy - sb / 2, sb, sb), nextR(in.right() - cp / 2 - sb, cy - sb / 2, sb, sb);
            const bool ctl = m_radioCmds.contains(QStringLiteral("next"));
            p.setPen(Qt::NoPen);
            p.setBrush(c.panelPressed);
            p.drawEllipse(prevR);
            p.drawEllipse(nextR);
            p.setBrush(c.accent);
            p.drawEllipse(midR);
            drawMdi(p, QRectF(prevR).adjusted(sb / 4.5, sb / 4.5, -sb / 4.5, -sb / 4.5), QStringLiteral("previous"), ctl ? c.text : c.dim);
            drawMdi(p, QRectF(nextR).adjusted(sb / 4.5, sb / 4.5, -sb / 4.5, -sb / 4.5), QStringLiteral("next"), ctl ? c.text : c.dim);
            drawMdi(p, QRectF(midR).adjusted(bs / 4.0, bs / 4.0, -bs / 4.0, -bs / 4.0), QStringLiteral("radio"), onAccent());
            if (ctl) {
                m_homeButtons.append({prevR.adjusted(-6, -6, 6, 6), QStringLiteral("radio:previous")});
                m_homeButtons.append({nextR.adjusted(-6, -6, 6, 6), QStringLiteral("radio:next")});
            }
            m_homeButtons.append({midR.adjusted(-6, -6, 6, 6), QStringLiteral("radio")});
            m_homeButtons.append({QRect(in.left(), in.top(), in.width(), cs), QStringLiteral("radio")});
        } else if (m_hasPlayer) {
            const int cs = in.height() * 76 / 160;
            const QRect cr(in.left(), in.top(), cs, cs);
            QPainterPath clip;
            clip.addRoundedRect(QRectF(cr), cs / 7.0, cs / 7.0);
            p.save();
            p.setClipPath(clip);
            if (!m_art.isNull()) {
                p.drawImage(cr, m_art);
            } else {
                p.fillRect(cr, c.panelPressed);
                drawMdi(p, QRectF(cr).adjusted(cs / 4.0, cs / 4.0, -cs / 4.0, -cs / 4.0), QStringLiteral("music"), c.accent);
            }
            p.restore();
            const QRect tr(cr.right() + cp, cr.top(), in.right() - cr.right() - cp, cs);
            f.setPixelSize(h * 19 / 480);
            f.setBold(true);
            p.setFont(f);
            p.setPen(c.text);
            drawFit(p, QRect(tr.left(), tr.top(), tr.width(), tr.height() * 3 / 5), Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap,
                    m_title.isEmpty() ? m_player : m_title);
            f.setPixelSize(h * 16 / 480);
            f.setBold(false);
            p.setFont(f);
            p.setPen(c.dim);
            drawFit(p, QRect(tr.left(), tr.top() + tr.height() * 3 / 5 + 2, tr.width(), tr.height() * 2 / 5 - 2),
                    Qt::AlignLeft | Qt::AlignTop, m_artist.isEmpty() ? m_player : m_artist);
            // progress
            const QRect pr(in.left(), cr.bottom() + cp * 3 / 4, in.width(), qMax(4, h / 96));
            if (m_lenMs > 0) {
                qint64 pos = m_posMs + (m_mediaPlaying && m_posClock.isValid() ? m_posClock.elapsed() : 0);
                pos = qMin(pos, m_lenMs);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panelPressed);
                p.drawRoundedRect(pr, pr.height() / 2.0, pr.height() / 2.0);
                p.setBrush(c.accent);
                p.drawRoundedRect(QRect(pr.left(), pr.top(), int(pr.width() * pos / m_lenMs), pr.height()), pr.height() / 2.0,
                                  pr.height() / 2.0);
            }
            // buttons
            const int top = pr.bottom() + cp * 3 / 4;
            const int bs = qMin(in.bottom() - top, h * 60 / 480);
            const int sb = bs * 52 / 60;
            const int cy = top + (in.bottom() - top) / 2;
            const QRect playR(in.center().x() - bs / 2, cy - bs / 2, bs, bs);
            const QRect prevR(in.left() + cp / 2, cy - sb / 2, sb, sb), nextR(in.right() - cp / 2 - sb, cy - sb / 2, sb, sb);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panelPressed);
            p.drawEllipse(prevR);
            p.drawEllipse(nextR);
            p.setBrush(c.accent);
            p.drawEllipse(playR);
            drawMdi(p, QRectF(prevR).adjusted(sb / 4.5, sb / 4.5, -sb / 4.5, -sb / 4.5), QStringLiteral("previous"), c.text);
            drawMdi(p, QRectF(nextR).adjusted(sb / 4.5, sb / 4.5, -sb / 4.5, -sb / 4.5), QStringLiteral("next"), c.text);
            drawMdi(p, QRectF(playR).adjusted(bs / 4.0, bs / 4.0, -bs / 4.0, -bs / 4.0),
                    m_mediaPlaying ? QStringLiteral("pause") : QStringLiteral("play"), onAccent());
            m_homeButtons.append({prevR.adjusted(-6, -6, 6, 6), QStringLiteral("previous")});
            m_homeButtons.append({nextR.adjusted(-6, -6, 6, 6), QStringLiteral("next")});
            m_homeButtons.append({playR.adjusted(-6, -6, 6, 6), QStringLiteral("playpause")});
            m_homeButtons.append({QRect(in.left(), in.top(), in.width(), cs), QStringLiteral("music")});
        } else {
            const int is = in.height() * 3 / 5;
            drawMdi(p, QRectF(in.left(), in.center().y() - is / 2.0, is, is), QStringLiteral("music"), c.accent);
            f.setPixelSize(h * 17 / 480);
            f.setBold(true);
            p.setFont(f);
            p.setPen(c.text);
            drawFit(p, in.adjusted(is + cp, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("Musik wählen"));
            m_homeButtons.append({r, QStringLiteral("music")});
        }
        y = r.bottom() + 1 + pad * 3 / 4;
    }
    // 2. Destination: arrival when driving, else Home / Work
    {
        const int ch = h * 90 / 480;
        const QRect r(col.left(), y, col.width(), ch);
        const QRect in = r.adjusted(cp, cp * 3 / 4, -cp, -cp * 3 / 4);
        if (m_nav.running) {
            cardAt(r);
            const int is = in.height() * 2 / 5;
            drawMdi(p, QRectF(in.left(), in.center().y() - is / 2.0, is, is), QStringLiteral("marker"), c.accent);
            const QRect tr = in.adjusted(is + cp, 0, 0, 0);
            const int rows = m_nav.destDelay.isEmpty() ? 2 : 3;
            f.setPixelSize(h * 24 / 480);
            f.setBold(true);
            p.setFont(f);
            p.setPen(c.text);
            const int l1 = tr.height() * (rows == 2 ? 11 : 9) / 20;
            drawFit(p, QRect(tr.left(), tr.top(), tr.width(), l1), Qt::AlignLeft | Qt::AlignVCenter, m_nav.destEta);
            f.setPixelSize(h * 15 / 480);
            p.setFont(f);
            p.setPen(c.dim);
            const int l2 = (tr.height() - l1) / (rows - 1);
            drawFit(p, QRect(tr.left(), tr.top() + l1, tr.width(), l2), Qt::AlignLeft | Qt::AlignVCenter,
                    QStringLiteral("%1 · %2").arg(m_nav.destDist, m_nav.destTime));
            if (rows == 3) {
                p.setPen(lightUi() ? QColor(185, 95, 0) : QColor(240, 170, 40));
                drawFit(p, QRect(tr.left(), tr.top() + l1 + l2, tr.width(), l2), Qt::AlignLeft | Qt::AlignVCenter, m_nav.destDelay);
            }
            m_homeButtons.append({r, QStringLiteral("map")});
        } else {
            const int gap = pad / 2;
            const int w = (r.width() - gap) / 2;
            const struct { const char *icon, *label, *action; bool on; } bs[] = {
                {"home", "Zuhause", "home", !m_home.isEmpty()}, {"work", "Arbeit", "work", !m_work.isEmpty()}};
            for (int i = 0; i < 2; ++i) {
                const QRect br(r.left() + i * (w + gap), r.top(), w, r.height());
                cardAt(br);
                const int is = br.height() * 2 / 5;
                drawMdi(p, QRectF(br.center().x() - is / 2.0, br.top() + br.height() / 7.0, is, is), QString::fromLatin1(bs[i].icon),
                        bs[i].on ? c.accent : c.dim);
                f.setPixelSize(h * 16 / 480);
                f.setBold(true);
                p.setFont(f);
                p.setPen(bs[i].on ? c.text : c.dim);
                drawFit(p, QRect(br.left() + 4, br.top() + br.height() / 7 + is, br.width() - 8, br.bottom() - br.top() - br.height() / 7 - is),
                        Qt::AlignCenter, QString::fromUtf8(bs[i].label));
                m_homeButtons.append({br, QString::fromLatin1(bs[i].action)});
            }
        }
        y = r.bottom() + 1 + pad * 3 / 4;
    }
    // 3. Weather, at the bottom
    if (m_weather.valid) {
        const int ch = h * 70 / 480;
        const QRect r(col.left(), qMax(y, col.bottom() + 1 - ch), col.width(), ch);
        if (r.bottom() <= col.bottom() + 1) {
            cardAt(r);
            const QRect in = r.adjusted(cp, cp / 2, -cp, -cp / 2);
            const int is = in.height() * 4 / 5;
            drawWeatherIcon(p, QRectF(in.left(), in.center().y() - is / 2.0, is, is), m_weather.code, m_weather.day);
            const QRect tr = in.adjusted(is + cp, 0, 0, 0);
            f.setPixelSize(h * 24 / 480);
            f.setBold(true);
            p.setFont(f);
            p.setPen(c.text);
            drawFit(p, QRect(tr.left(), tr.top(), tr.width(), tr.height() * 11 / 20), Qt::AlignLeft | Qt::AlignVCenter,
                    QString::number(qRound(m_weather.temp)) + QStringLiteral("°"));
            f.setPixelSize(h * 15 / 480);
            p.setFont(f);
            p.setPen(c.dim);
            drawFit(p, QRect(tr.left(), tr.top() + tr.height() * 11 / 20, tr.width(), tr.height() * 9 / 20), Qt::AlignLeft | Qt::AlignVCenter,
                    WeatherClient::describe(m_weather.code) + (m_weather.place.isEmpty() ? QString() : QStringLiteral(" · ") + m_weather.place));
            m_homeButtons.append({r, QStringLiteral("weather")});
        }
    }
    // the map comes last: cards are on top of it
    std::rotate(m_homeButtons.begin(), m_homeButtons.begin() + 1, m_homeButtons.end());
}

void CarScreen::homeAction(const QString &a)
{
    if (a == QLatin1String("map")) {
        m_page = Navigation;
        m_navChoosing = false;
        m_navView = 0;
    } else if (a == QLatin1String("music")) {
        m_page = Music;
    } else if (a == QLatin1String("radio")) {
        m_page = CarRadioPage;
    } else if (a.startsWith(QLatin1String("radio:"))) {
        emit carRadioCommand(a.mid(6));
    } else if (a == QLatin1String("weather")) {
        m_page = WeatherPage;
        emit tapped(QStringLiteral("Wetter"));
    } else if (a == QLatin1String("playpause") || a == QLatin1String("next") || a == QLatin1String("previous")) {
        emit mediaCommand(a);
    } else if (a == QLatin1String("home") || a == QLatin1String("work")) {
        m_page = Navigation;
        m_navChoosing = true; // results show on the destination view
        navButtonTapped({QRect(), a, a == QLatin1String("home") ? m_home : m_work});
    }
}

void CarScreen::drawPage(QPainter &p)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    QFont f = p.font();
    f.setPixelSize(bar / 2);
    f.setBold(true);
    p.setFont(f);
    QRect body = m_body;
    m_subBack = QRect();
    m_miniPlayerShown = false;
    m_musicNavShown = false;
    m_musicNavRect = QRect();
    if (subLevel()) {
        // Inside a page: back button + title, the rest below
        m_subBack = QRect(body.left(), body.top(), bar * 5 / 2, bar * 4 / 5);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(m_subBack, m_subBack.height() / 2, m_subBack.height() / 2);
        const int is = m_subBack.height() * 3 / 5;
        drawMdi(p, QRectF(m_subBack.left() + is / 3, m_subBack.center().y() - is / 2.0, is, is), QStringLiteral("back"), c.text);
        QFont bf = f;
        bf.setPixelSize(bar * 7 / 20);
        p.setFont(bf);
        p.setPen(c.text);
        p.drawText(m_subBack.adjusted(is + is / 3, 0, -is / 3, 0), Qt::AlignCenter, QStringLiteral("Zurück"));
        bf.setPixelSize(bar * 9 / 20);
        p.setFont(bf);
        p.setPen(c.dim);
        drawFit(p, QRect(m_subBack.right() + padding(), body.top(), body.right() - m_subBack.right() - padding(), m_subBack.height()),
                Qt::AlignLeft | Qt::AlignVCenter, subTitle());
        body.setTop(m_subBack.bottom() + padding() * 3 / 4);
        p.setFont(f);
    }

    f.setPixelSize(bar * 2 / 3);
    p.setFont(f);
    switch (m_page) {
    case Navigation:
        drawNavPage(p, body);
        break;
    case Music:
        drawMusicPage(p, body);
        break;
    case Apps: {
        if (m_apps.isEmpty()) {
            drawEmpty(p, body, QStringLiteral("Keine Apps gewählt.\nAm Telefon: SailAuto → Apps fürs Auto"));
            break;
        }
        QFont nf = p.font();
        nf.setPixelSize(bar * 2 / 5);
        nf.setBold(true);
        for (int px = bar * 2 / 5; px > bar / 5; --px) { // one size for all names, so the longest one fits
            nf.setPixelSize(px);
            bool fits = true;
            for (int i = 0; i < m_appRects.size(); ++i) {
                const QString &name = m_apps[m_appPage * 8 + i].name;
                for (const QString &word : name.split(QLatin1Char(' ')))
                    if (QFontMetrics(nf).width(word) > m_appRects[i].width() - 12) fits = false;
            }
            if (fits) break;
        }
        for (int i = 0; i < m_appRects.size(); ++i) {
            const QRect r = m_appRects[i];
            const CarApp &a = m_apps[m_appPage * 8 + i];
            p.setPen(Qt::NoPen);
            p.setBrush(i == m_pressedApp ? c.panelPressed : c.panel);
            p.drawRoundedRect(r, kCorner, kCorner);
            const int is = qMin(r.width(), r.height()) * 11 / 20;
            const QRect ir(r.center().x() - is / 2, r.top() + r.height() / 10, is, is);
            if (!a.icon.isNull()) {
                p.drawImage(ir, a.icon);
            } else {
                p.setBrush(c.accent);
                p.drawEllipse(ir);
                p.setPen(onAccent());
                QFont lf = nf;
                lf.setPixelSize(is / 2);
                p.setFont(lf);
                p.drawText(ir, Qt::AlignCenter, a.name.left(1).toUpper());
            }
            p.setFont(nf);
            p.setPen(c.text);
            const QRect tr(r.left() + 6, ir.bottom() + 4, r.width() - 12, r.bottom() - ir.bottom() - 6);
            drawFit(p, tr, Qt::AlignCenter, a.name);
        }
        if (!m_appPrev.isNull()) {
            const int pages = (m_apps.size() + 7) / 8;
            for (const QRect &ar : {m_appPrev, m_appNext}) {
                const bool up = ar == m_appPrev;
                const bool enabled = up ? m_appPage > 0 : m_appPage + 1 < pages;
                drawPager(p, ar, up, enabled);
            }
        }
        break;
    }
    case Phone:
        drawPhonePage(p, body);
        break;
    case WeatherPage:
        drawWeatherPage(p, body);
        break;
    case NotesPage:
        drawNotesPage(p, body);
        break;
    case VideoPage:
        drawVideoPage(p, body);
        break;
    case CarRadioPage:
        drawCarRadioPage(p, body);
        break;
    case GamesPage:
        m_games.setPaused(!m_parked);
        m_games.paint(p, body, MiniGames::Colors{c.bg, c.panel, c.panelPressed, c.text, c.dim, c.accent}, bar);
        break;
    case Info: {
        // Tabs: Info | Einstellungen
        const int th = bar * 4 / 5;
        const QRect tabs(body.left(), body.top(), qMin(body.width(), bar * 17 / 2), th);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(tabs, th / 2.0, th / 2.0);
        static const char *tabText[] = {"Info", "Einstellungen", "Statistik"};
        f.setPixelSize(bar * 7 / 20);
        f.setBold(true);
        p.setFont(f);
        for (int k = 0; k < 3; ++k) {
            m_infoTabs[k] = QRect(tabs.left() + k * tabs.width() / 3, tabs.top(), tabs.width() / 3, th);
            if (k == m_infoTab) {
                p.setPen(Qt::NoPen);
                p.setBrush(c.accent);
                p.drawRoundedRect(m_infoTabs[k].adjusted(3, 3, -3, -3), (th - 6) / 2.0, (th - 6) / 2.0);
            }
            p.setPen(k == m_infoTab ? onAccent() : c.text);
            p.drawText(m_infoTabs[k], Qt::AlignCenter, QString::fromUtf8(tabText[k]));
        }
        const QRect area = body.adjusted(0, th + 10, 0, 0);
        m_settingSegs.clear();
        m_setUp = m_setDown = QRect();
        if (m_infoTab == 0) {
            QStringList keys, vals;
            infoLines(&keys, &vals);
            static const char *infoIcons[] = {"info", "car", "monitor", "night", "link", "fuel"};
            const int rh = qMin(bar, (area.height() + 8) / keys.size());
            f.setPixelSize(rh * 2 / 5);
            f.setBold(true);
            int keyW = 0;
            for (const QString &k : keys) keyW = qMax(keyW, QFontMetrics(f).width(k));
            for (int i = 0; i < keys.size(); ++i) {
                const QRect r(area.left(), area.top() + i * rh, area.width(), rh - 8);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panel);
                p.drawRoundedRect(r, kCorner, kCorner);
                f.setBold(true);
                p.setFont(f);
                const int is = r.height() / 2;
                drawMdi(p, QRectF(r.left() + 14, r.center().y() - is / 2.0, is, is), QString::fromLatin1(infoIcons[i]), c.accent);
                p.setPen(c.dim);
                p.drawText(r.adjusted(28 + is, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, keys[i]);
                f.setBold(false);
                p.setFont(f);
                p.setPen(c.text);
                drawFit(p, r.adjusted(28 + is + keyW + 24, 0, -16, 0), Qt::AlignLeft | Qt::AlignVCenter, vals[i]);
            }
        } else if (m_infoTab == 2) {
            // Statistics: consumption of the last trips as bars (newest right)
            QVector<QPair<QString, double>> st;
            for (const auto &t : m_tripStats) if (t.second > 0) st.prepend(t);
            while (st.size() > 12) st.removeFirst();
            f.setBold(true);
            f.setPixelSize(bar * 2 / 5);
            p.setFont(f);
            p.setPen(c.text);
            const QRect head(area.left(), area.top(), area.width(), bar * 3 / 5);
            if (st.isEmpty()) {
                drawEmpty(p, area, QStringLiteral("Noch keine Fahrten mit Verbrauch.\nDer Verbrauch kommt vom Auto (VW, ExLAP)."));
                break;
            }
            double maxV = 0, sum = 0;
            for (const auto &t : st) { maxV = qMax(maxV, t.second); sum += t.second; }
            p.drawText(head, Qt::AlignLeft | Qt::AlignVCenter,
                       QStringLiteral("Verbrauch pro Fahrt · Ø %1 l/100 km").arg(QLocale(QLocale::German).toString(sum / st.size(), 'f', 1)));
            int extra = 0;
            if (!m_statsLine.isEmpty()) {
                f.setBold(false);
                f.setPixelSize(bar * 7 / 20);
                p.setFont(f);
                p.setPen(c.dim);
                extra = bar / 2;
                drawFit(p, QRect(area.left(), head.bottom() + 2, area.width(), extra), Qt::AlignLeft | Qt::AlignVCenter, m_statsLine);
            }
            const QRect chart = area.adjusted(0, head.height() + extra + 8, 0, -(bar / 2));
            const int n = st.size();
            const double bw = double(chart.width()) / n;
            const double top = qCeil(maxV + 0.5);
            f.setBold(false);
            f.setPixelSize(qMax(12, bar / 4));
            p.setFont(f);
            for (int i = 0; i < n; ++i) {
                const double v = st[i].second;
                const double hgt = (chart.height() - bar * 0.45) * v / top;
                const QRectF b(chart.left() + i * bw + bw * 0.15, chart.bottom() - hgt, bw * 0.7, hgt);
                p.setPen(Qt::NoPen);
                p.setBrush(i == n - 1 ? c.accent : c.panelPressed);
                p.drawRoundedRect(b, 6, 6);
                p.setPen(c.text);
                p.drawText(QRectF(b.left() - 10, b.top() - bar * 0.45, b.width() + 20, bar * 0.45), Qt::AlignCenter,
                           QLocale(QLocale::German).toString(v, 'f', 1));
                p.setPen(c.dim);
                p.drawText(QRectF(b.left() - 10, chart.bottom() + 2, b.width() + 20, bar / 2.0), Qt::AlignHCenter | Qt::AlignTop, st[i].first);
            }
        } else {
            // Settings: one row per setting, the choices as a segmented switch
            const int rh = qMax(bar * 9 / 10, 50);
            const int perPage = qMax(1, (area.height() + 8) / rh);
            const bool paged = m_settingRows.size() > perPage;
            const int pages = (m_settingRows.size() + perPage - 1) / perPage;
            m_settingsPage = qBound(0, m_settingsPage, qMax(0, pages - 1));
            const QRect list = paged ? pagerColumn(area, &m_setUp, &m_setDown) : area;
            f.setPixelSize(rh * 2 / 5);
            f.setBold(true);
            int keyW = 0;
            for (const SettingRow &sr : m_settingRows) keyW = qMax(keyW, QFontMetrics(f).width(sr.label));
            for (int n = 0; n < perPage; ++n) {
                const int i = m_settingsPage * perPage + n;
                if (i >= m_settingRows.size()) break;
                const SettingRow &sr = m_settingRows[i];
                const QRect r(list.left(), list.top() + n * rh, list.width(), rh - 8);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panel);
                p.drawRoundedRect(r, kCorner, kCorner);
                f.setBold(true);
                p.setFont(f);
                const int is = r.height() / 2;
                drawMdi(p, QRectF(r.left() + 14, r.center().y() - is / 2.0, is, is), sr.icon, c.accent);
                p.setPen(c.text);
                p.drawText(r.adjusted(28 + is, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, sr.label);
                // segmented switch, right aligned
                f.setBold(false);
                f.setPixelSize(rh * 7 / 20);
                p.setFont(f);
                int segW = rh * 5 / 4;
                for (const QString &o : sr.options) segW = qMax(segW, QFontMetrics(f).width(o) + 24);
                const int avail = r.width() - (28 + is + keyW + 24) - 8;
                segW = qMin(segW, avail / qMax(1, int(sr.options.size())));
                const QRect sw(r.right() - 6 - segW * int(sr.options.size()), r.top() + 5, segW * int(sr.options.size()), r.height() - 10);
                p.setPen(Qt::NoPen);
                p.setBrush(c.bg);
                p.drawRoundedRect(sw, sw.height() / 2.0, sw.height() / 2.0);
                for (int k = 0; k < sr.options.size(); ++k) {
                    const QRect sg(sw.left() + k * segW, sw.top(), segW, sw.height());
                    if (k == sr.current) {
                        p.setPen(Qt::NoPen);
                        p.setBrush(c.accent);
                        p.drawRoundedRect(sg.adjusted(2, 2, -2, -2), (sg.height() - 4) / 2.0, (sg.height() - 4) / 2.0);
                    }
                    p.setPen(k == sr.current ? onAccent() : c.text);
                    drawFit(p, sg.adjusted(6, 0, -6, 0), Qt::AlignCenter, sr.options[k]);
                    m_settingSegs.append({QRect(sg.left(), r.top(), sg.width(), r.height()), sr.key, sr.values.value(k)});
                }
                f.setPixelSize(rh * 2 / 5);
            }
            if (paged) {
                drawPager(p, m_setUp, true, m_settingsPage > 0);
                drawPager(p, m_setDown, false, m_settingsPage + 1 < pages);
            }
        }
        break;
    }
    case Home:
        break;
    }
}

bool CarScreen::initGpu()
{
    if (m_gpuFailed) return false;
    if (!m_glCtx) {
        m_glSurface = new QOffscreenSurface();
        m_glSurface->create();
        m_glCtx = new QOpenGLContext(this);
        // GLES 3 if there (mipmaps for any texture size: sharp far map); else the default
        QSurfaceFormat want = QSurfaceFormat::defaultFormat();
        if (QOpenGLContext::openGLModuleType() == QOpenGLContext::LibGLES) {
            want.setMajorVersion(3);
            want.setMinorVersion(0);
        }
        m_glCtx->setFormat(want);
        if (m_glSurface->isValid() && !m_glCtx->create()) {
            delete m_glCtx;
            m_glCtx = new QOpenGLContext(this); // GLES 2
        }
        if (!m_glSurface->isValid() || (!m_glCtx->isValid() && !m_glCtx->create()) || !m_glCtx->makeCurrent(m_glSurface)) {
            m_gpuFailed = true;
            emit gpuStatus(QStringLiteral("Grafik: kein OpenGL, zeichne mit der CPU"));
            return false;
        }
    }
    if (!m_glCtx->makeCurrent(m_glSurface)) return false;
    if (!m_fbo || m_fbo->size() != m_image.size()) {
        delete m_fbo;
        QOpenGLFramebufferObjectFormat fmt;
        fmt.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        // Multisampling = smooth edges; needs blitting to read back
        if (QOpenGLFramebufferObject::hasOpenGLFramebufferBlit()) fmt.setSamples(4);
        m_fbo = new QOpenGLFramebufferObject(m_image.size(), fmt);
        if (!m_fbo->isValid()) {
            delete m_fbo;
            m_fbo = nullptr;
            m_gpuFailed = true;
            emit gpuStatus(QStringLiteral("Grafik: OpenGL-Puffer geht nicht, zeichne mit der CPU"));
            return false;
        }
    }
    return true;
}

// Side bar hidden until a hand comes near the display (car's proximity
// sensor) or the screen is touched; it goes again 4 s after the hand left.
void CarScreen::updateRail()
{
    double target = 1.0;
    if (m_hideRail && m_handKnown && !callFullScreen()) {
        const bool recentTouch = m_lastPress.isValid() && m_lastPress.elapsed() < 6000;
        const bool justLeft = !m_handNear && m_handClock.isValid() && m_handClock.elapsed() < 4000;
        target = (m_handNear || recentTouch || justLeft) ? 1.0 : 0.0;
    }
    const double dt = m_railClock.isValid() ? qMin(0.2, m_railClock.restart() / 1000.0) : (m_railClock.start(), 0.0);
    if (target > m_railFrac) m_railFrac = qMin(target, m_railFrac + dt / 0.18); // in fast
    else if (target < m_railFrac) m_railFrac = qMax(target, m_railFrac - dt / 0.35); // out gently
    if (qAbs(m_railFrac - m_layoutFrac) > 0.001) {
        m_layoutFrac = m_railFrac;
        layout();
    }
}

const QImage &CarScreen::render()
{
    ++m_frame;
    updateRail();
    if (m_gpuWanted && initGpu()) {
        m_fbo->bind();
        {
            QOpenGLPaintDevice dev(m_image.size());
            QPainter p(&dev);
            paintFrame(p);
        }
        m_fbo->release();
        const QImage out = m_fbo->toImage().convertToFormat(QImage::Format_RGB32);
        // Self-check for the first frames: the safe area must show our
        // background; if not (driver trouble), back to the CPU for good.
        if (m_gpuChecks < 3 && m_page == Home) {
            ++m_gpuChecks;
            const Palette c = pal();
            const QColor got = out.pixelColor(m_area.left() + 2, m_area.bottom() - 2);
            const bool ok = !out.isNull() && qAbs(got.red() - c.bg.red()) < 24 && qAbs(got.green() - c.bg.green()) < 24
                            && qAbs(got.blue() - c.bg.blue()) < 24;
            if (!ok) {
                m_gpuFailed = true;
                m_gpuActive = false;
                emit gpuStatus(QStringLiteral("Grafik: GPU-Bild falsch, zeichne mit der CPU"));
            } else if (ok && !m_gpuActive) {
                m_gpuActive = true;
                emit gpuStatus(QStringLiteral("Grafik: zeichne mit der GPU (%1)")
                                   .arg(QString::fromLatin1(reinterpret_cast<const char *>(
                                       m_glCtx->functions()->glGetString(GL_RENDERER)))));
            }
        }
        if (!m_gpuFailed) {
            m_image = out;
            return m_image;
        }
    }
    m_gpuActive = false;
    m_image.fill(Qt::black);
    QPainter p(&m_image);
    paintFrame(p);
    return m_image;
}

void CarScreen::paintFrame(QPainter &p)
{
    const Palette c = pal();
    p.fillRect(QRect(QPoint(0, 0), m_image.size()), Qt::black);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    if (videoFullscreen()) { // no bar, no title: picture over the whole screen
        drawVideoPage(p, m_safe);
        drawBanner(p);
        drawCall(p);
        return;
    }
    p.fillRect(m_safe, c.bg);
    if (m_page == Home) drawHome(p);
    else drawPage(p);
    drawRail(p);

    drawLoading(p);
    drawVolume(p);
    drawBell(p);
    drawSummary(p);
    drawBanner(p);
    drawCall(p);
}
