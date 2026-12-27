#include "carscreen.h"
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
static void drawMdi(QPainter &p, const QRectF &r, const QString &name, const QColor &col);

// Text never gets cut with "…": shrink the font (down to ~55 %), and wrap
// onto a second line when the rect is tall enough.
static void drawFit(QPainter &p, const QRect &r, int flags, const QString &t)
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

Palette CarScreen::radioPal() const
{
    Palette c = pal();
    // a chosen look wins; only "Standard" takes the colour of the station logo
    if (m_look == Themes::Standard && m_radioAccent.isValid()) c.accent = Themes::readable(m_radioAccent, c.panel);
    return c;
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
        return m_navView == 1 ? QStringLiteral("Adresse") : m_navView == 2 ? QStringLiteral("Kontakte")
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

void CarScreen::openWeather(int tab)
{
    m_page = WeatherPage;
    m_wxWarnOpen = false;
    m_wxTab = qBound(0, tab, 3);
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
    if (onMap && m_miniPlayerShown) r.moveTop(m_area.bottom() - pad - m_safe.height() / 32 - mapCardHeight() - mapGap() - d);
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
            m_reading ? QStringLiteral("pause") : QStringLiteral("bell"), m_reading ? QColor(255, 255, 255) : c.accent);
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
    p.drawRoundedRect(m_bannerRect, 16, 16);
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

void CarScreen::drawNavPage(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    m_navStartButton = QRect();
    m_navButtons.clear();
    QFont f = p.font();
    if (m_map && !m_navChoosing) {
        drawNavOnMap(p, body);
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
        p.drawRoundedRect(stopR, 12, 12);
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
    p.drawRoundedRect(strip, 12, 12);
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

void CarScreen::setCall(const CallInfo &c, bool silenced)
{
    m_call = c;
    m_callSilenced = silenced;
    if (c.state == CallInfo::None) m_callButtons.clear();
}

void CarScreen::drawCall(QPainter &p)
{
    m_callButtons.clear();
    if (m_call.state == CallInfo::None) return;
    const Palette c = pal();
    const QColor green(40, 170, 80), red(210, 50, 50);
    const int bar = m_safe.height() / 8;
    const QString who = m_call.name.isEmpty() ? (m_call.number.isEmpty() ? QStringLiteral("Unbekannt") : m_call.number)
                                              : m_call.name;
    QFont f = p.font();
    auto button = [&](const QRect &r, const QString &action, const QString &label, const QColor &col) {
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawRoundedRect(r, 14, 14);
        QFont bf = f;
        bf.setBold(true);
        bf.setPixelSize(qMin(r.height() * 2 / 5, bar * 9 / 20));
        p.setFont(bf);
        p.setPen(Qt::white);
        const QString icon = action == QLatin1String("answer") ? QStringLiteral("phone")
                             : action.startsWith(QLatin1String("silence")) ? QStringLiteral("volume_off")
                                                                          : QStringLiteral("hangup");
        const int is = qMin(r.height() * 2 / 5, bar * 3 / 5);
        if (r.height() > bar * 3 / 2) { // tall: icon above the text
            drawMdi(p, QRectF(r.center().x() - is / 2.0, r.top() + r.height() / 6.0, is, is), icon, Qt::white);
            p.drawText(r.adjusted(4, r.height() / 6 + is, -4, 0), Qt::AlignCenter, label);
        } else {
            const int tw = QFontMetrics(bf).width(label);
            const int x0 = r.center().x() - (is + 8 + tw) / 2;
            drawMdi(p, QRectF(x0, r.center().y() - is / 2.0, is, is), icon, Qt::white);
            p.drawText(QRect(x0 + is + 8, r.top(), tw + 4, r.height()), Qt::AlignLeft | Qt::AlignVCenter, label);
        }
        m_callButtons.append({r, action, label, col});
    };

    if (callFullScreen()) {
        p.fillRect(m_safe, c.bg);
        const QRect area = m_safe.adjusted(m_safe.width() / 20, bar / 2, -m_safe.width() / 20, -bar / 3);
        const int ph = area.height() * 9 / 20;
        const QRect photoR(area.left(), area.top(), ph, ph);
        if (!m_call.photo.isNull()) {
            QPainterPath clip;
            clip.addEllipse(photoR);
            p.save();
            p.setClipPath(clip);
            p.drawImage(photoR, m_call.photo);
            p.restore();
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(c.accent);
            p.drawEllipse(photoR);
            f.setPixelSize(ph / 2);
            f.setBold(true);
            p.setFont(f);
            p.setPen(c.bg);
            const QString initials = m_call.name.isEmpty() ? QStringLiteral("?")
                : QString(m_call.name.split(QLatin1Char(' '), QString::SkipEmptyParts).value(0).left(1)
                          + m_call.name.split(QLatin1Char(' '), QString::SkipEmptyParts).value(1).left(1)).toUpper();
            p.drawText(photoR, Qt::AlignCenter, initials);
        }
        const QRect textR(photoR.right() + bar / 2, area.top(), area.right() - photoR.right() - bar / 2, ph);
        f.setPixelSize(bar * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.accent);
        p.drawText(QRect(textR.left(), textR.top(), textR.width(), ph / 4), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("Eingehender Anruf"));
        f.setPixelSize(bar * 4 / 5);
        p.setFont(f);
        p.setPen(c.text);
        drawFit(p, QRect(textR.left(), textR.top() + ph / 4, textR.width(), ph / 2), Qt::AlignLeft | Qt::AlignVCenter,
                   who);
        if (!m_call.name.isEmpty() && !m_call.number.isEmpty()) {
            f.setPixelSize(bar / 2);
            f.setBold(false);
            p.setFont(f);
            p.setPen(c.dim);
            p.drawText(QRect(textR.left(), textR.top() + ph * 3 / 4, textR.width(), ph / 4), Qt::AlignLeft | Qt::AlignVCenter,
                       m_call.number);
        }
        // Buttons: decline | silence | silence + music | answer
        const int gap = bar / 4;
        const int bh = qMin(area.bottom() - photoR.bottom() - bar / 2, bar * 2);
        const int bw = (area.width() - 3 * gap) / 4;
        const int by = area.bottom() - bh;
        button(QRect(area.left(), by, bw, bh), QStringLiteral("decline"), QStringLiteral("Ablehnen"), red);
        button(QRect(area.left() + (bw + gap), by, bw, bh), QStringLiteral("silence"), QStringLiteral("Stumm"), c.panelPressed);
        button(QRect(area.left() + 2 * (bw + gap), by, bw, bh), QStringLiteral("silence_music"),
               QStringLiteral("Stumm\n+ Musik"), c.panelPressed);
        button(QRect(area.left() + 3 * (bw + gap), by, bw, bh), QStringLiteral("answer"), QStringLiteral("Annehmen"), green);
        return;
    }

    // Strip at the bottom: silenced ringing, active, outgoing or held call.
    const int sh = bar + bar / 3;
    const QRect strip(m_body.left(), m_body.bottom() - sh, m_body.width(), sh);
    p.setPen(QPen(m_call.state == CallInfo::Incoming ? c.accent : green, 2));
    p.setBrush(c.panelPressed);
    p.drawRoundedRect(strip, 14, 14);
    QString status;
    switch (m_call.state) {
    case CallInfo::Incoming: status = QStringLiteral("Anruf (stumm)"); break;
    case CallInfo::Outgoing: status = QStringLiteral("Wählt"); break;
    case CallInfo::Held: status = QStringLiteral("Gehalten"); break;
    default: {
        const qint64 secs = m_call.startedAt.isValid() ? m_call.startedAt.secsTo(QDateTime::currentDateTime()) : 0;
        status = QStringLiteral("Gespräch %1:%2").arg(secs / 60).arg(secs % 60, 2, 10, QLatin1Char('0'));
    }
    }
    const int pad = bar / 4;
    const int bw = bar * 3;
    QRect buttons(strip.right() - pad - (m_call.state == CallInfo::Incoming ? 2 * bw + pad : bw), strip.top() + pad / 2,
                  0, strip.height() - pad);
    buttons.setRight(strip.right() - pad);
    if (m_call.state == CallInfo::Incoming) {
        button(QRect(buttons.left(), buttons.top(), bw, buttons.height()), QStringLiteral("decline"), QStringLiteral("Ablehnen"), red);
        button(QRect(buttons.left() + bw + pad, buttons.top(), bw, buttons.height()), QStringLiteral("answer"),
               QStringLiteral("Annehmen"), green);
    } else {
        button(buttons, QStringLiteral("hangup"), QStringLiteral("Auflegen"), red);
    }
    const QRect textR(strip.left() + pad, strip.top(), buttons.left() - strip.left() - 2 * pad, strip.height());
    f.setPixelSize(bar * 2 / 5);
    f.setBold(true);
    p.setFont(f);
    p.setPen(c.text);
    drawFit(p, textR, Qt::AlignLeft | Qt::AlignVCenter,
               status + QStringLiteral(": ") + who);
}

void CarScreen::setContacts(const QVector<PhoneContact> &contacts)
{
    m_contacts = contacts;
    m_phoneDetail = -1;
    m_phoneScroll = 0;
    // No favorites: start on the full list.
    bool fav = false;
    for (const PhoneContact &c : m_contacts) fav |= c.favorite;
    m_phoneTab = fav ? 0 : 1;
}

int CarScreen::contactForNumber(const QString &number) const
{
    auto key = [](const QString &n) {
        QString d;
        for (const QChar ch : n)
            if (ch.isDigit()) d += ch;
        return d.right(8);
    };
    const QString k = key(number);
    if (k.size() < 6) return -1;
    for (int i = 0; i < m_contacts.size(); ++i)
        for (const QString &n : m_contacts[i].numbers)
            if (key(n) == k) return i;
    return -1;
}

QVector<int> CarScreen::phoneVisible() const
{
    QVector<int> out;
    for (int i = 0; i < m_contacts.size(); ++i)
        if (!m_contacts[i].numbers.isEmpty() && (m_phoneTab == 1 || m_contacts[i].favorite)) out.append(i);
    return out;
}

void CarScreen::drawPhonePage(QPainter &p, const QRect &body)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    QFont f = p.font();
    m_phoneRows.clear();
    m_dialButtons.clear();
    auto avatar = [&](const QRect &r, const PhoneContact &k) {
        if (!k.photo.isNull()) {
            QPainterPath clip;
            clip.addEllipse(r);
            p.save();
            p.setClipPath(clip);
            p.drawImage(r, k.photo);
            p.restore();
            return;
        }
        p.setPen(Qt::NoPen);
        p.setBrush(c.panelPressed);
        p.drawEllipse(r);
        QFont af = f;
        af.setPixelSize(r.height() * 2 / 5);
        af.setBold(true);
        p.setFont(af);
        p.setPen(c.text);
        const QStringList parts = k.name.split(QLatin1Char(' '), QString::SkipEmptyParts);
        p.drawText(r, Qt::AlignCenter, (parts.value(0).left(1) + parts.value(1).left(1)).toUpper());
    };

    if (m_contacts.isEmpty()) {
        f.setPixelSize(bar / 2);
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        p.drawText(body, Qt::AlignCenter | Qt::TextWordWrap,
                   QStringLiteral("Kein Kontakt mit Telefonnummer.\n(Adressbuch leer oder nicht lesbar – siehe Protokoll)"));
        return;
    }

    if (m_phoneDetail >= 0 && m_phoneDetail < m_contacts.size()) {
        const PhoneContact &k = m_contacts[m_phoneDetail];
        const int ph = qMin(body.height() / 2, body.width() / 4);
        const QRect photoR(body.left(), body.top() + 10, ph, ph);
        avatar(photoR, k);
        f.setPixelSize(bar * 3 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        p.drawText(QRect(body.left(), photoR.bottom() + 10, ph + 40, bar * 2), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, k.name);
        // One big button per number.
        const QRect nums(photoR.right() + bar / 2, body.top() + 10, body.right() - photoR.right() - bar / 2, body.height() - 20);
        const int bh = qMin(bar * 3 / 2, (nums.height() - 10 * 3) / qMax(1, qMin(4, k.numbers.size())));
        for (int i = 0; i < k.numbers.size() && i < 4; ++i) {
            const QRect r(nums.left(), nums.top() + i * (bh + 10), nums.width(), bh);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(40, 170, 80));
            p.drawRoundedRect(r, 14, 14);
            f.setPixelSize(bar * 2 / 5);
            f.setBold(true);
            p.setFont(f);
            p.setPen(Qt::white);
            const QRect inner = r.adjusted(bar / 3, 0, -bar / 3, 0);
            p.drawText(inner, Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("Anrufen  ·  ") + k.labels.value(i));
            f.setBold(false);
            p.setFont(f);
            p.drawText(inner, Qt::AlignRight | Qt::AlignVCenter, k.numbers[i]);
            m_dialButtons.append({r, k.numbers[i]});
        }
        return;
    }

    // Tabs left, list middle, page buttons right.
    const int tabW = body.width() / 5;
    const int tabH = bar * 3 / 2;
    const char *tabNames[] = {"Favoriten", "Alle", "Zuletzt"};
    for (int i = 0; i < 3; ++i) {
        m_phoneTabs[i] = QRect(body.left(), body.top() + i * (tabH + 10), tabW, tabH);
        p.setPen(Qt::NoPen);
        p.setBrush(i == m_phoneTab ? c.accent : c.panel);
        p.drawRoundedRect(m_phoneTabs[i], 12, 12);
        f.setPixelSize(bar * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(i == m_phoneTab ? c.bg : c.text);
        static const char *tabIcons[] = {"star", "account", "history"};
        const int is = tabH * 2 / 5;
        drawMdi(p, QRectF(m_phoneTabs[i].center().x() - is / 2.0, m_phoneTabs[i].top() + tabH / 8.0, is, is),
                QString::fromLatin1(tabIcons[i]), i == m_phoneTab ? c.bg : c.accent);
        drawFit(p, QRect(m_phoneTabs[i].left() + 4, m_phoneTabs[i].top() + tabH / 8 + is, m_phoneTabs[i].width() - 8,
                         tabH - tabH / 8 - is - 4), Qt::AlignCenter, QString::fromUtf8(tabNames[i]));
    }
    const int btnW = bar + 10;
    // Driver sits left: scroll buttons next to the tabs, list on the right
    m_phoneUp = QRect(body.left() + tabW + 12, body.top(), btnW, body.height() / 2 - 5);
    m_phoneDown = QRect(body.left() + tabW + 12, body.center().y() + 5, btnW, body.height() / 2 - 5);
    m_phoneList = QRect(m_phoneUp.right() + 12, body.top(), body.right() - m_phoneUp.right() - 12, body.height());

    if (m_phoneTab == 2) {
        // Recent calls: arrow (in/out, red = missed), name or number, time.
        const int rh = phoneRowHeight();
        const int maxScroll = qMax(0, m_recent.size() * rh - m_phoneList.height());
        m_phoneScroll = qBound(0, m_phoneScroll, maxScroll);
        if (m_recent.isEmpty()) {
            f.setPixelSize(bar * 2 / 5);
            f.setBold(false);
            p.setFont(f);
            p.setPen(c.dim);
            p.drawText(m_phoneList, Qt::AlignCenter | Qt::TextWordWrap, QStringLiteral("Keine Anrufe in der Liste."));
        }
        p.save();
        p.setClipRect(m_phoneList);
        const QDate today = QDate::currentDate();
        for (int k = m_phoneScroll / rh; k < m_recent.size(); ++k) {
            const QRect r(m_phoneList.left(), m_phoneList.top() + k * rh - m_phoneScroll, m_phoneList.width(), rh - 6);
            if (r.top() > m_phoneList.bottom()) break;
            const RecentCall &rc = m_recent[k];
            const int ci = contactForNumber(rc.number);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, 12, 12);
            // direction arrow
            const QColor col = rc.missed ? QColor(230, 70, 60) : rc.outgoing ? c.accent : QColor(60, 190, 100);
            const int as = r.height() / 2;
            const QRect ar(r.left() + 14, r.center().y() - as / 2, as, as);
            p.setPen(QPen(col, qMax(3, as / 8), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPoint a = rc.outgoing ? ar.bottomLeft() : ar.topRight();
            const QPoint b = rc.outgoing ? ar.topRight() : ar.bottomLeft();
            p.drawLine(a, b);
            p.drawLine(b, b + (rc.outgoing ? QPoint(-as / 2, 0) : QPoint(as / 2, 0)));
            p.drawLine(b, b + (rc.outgoing ? QPoint(0, as / 2) : QPoint(0, -as / 2)));
            const QRect tr(ar.right() + 18, r.top(), r.width() - as - 40, r.height());
            const QDateTime t = QDateTime::fromMSecsSinceEpoch(rc.time * 1000).toLocalTime();
            const QString when = t.date() == today ? t.toString(QStringLiteral("HH:mm"))
                                 : t.date() == today.addDays(-1) ? QStringLiteral("gestern ") + t.toString(QStringLiteral("HH:mm"))
                                                                 : t.toString(QStringLiteral("dd.MM. HH:mm"));
            f.setPixelSize(qMin(bar * 2 / 5, r.height() * 2 / 5));
            f.setBold(true);
            p.setFont(f);
            p.setPen(rc.missed ? QColor(240, 110, 100) : c.text);
            const QString who = ci >= 0 ? m_contacts[ci].name : rc.number;
            const int whenW = QFontMetrics(f).width(when) + 20;
            drawFit(p, tr.adjusted(0, 0, -whenW, 0), Qt::AlignLeft | Qt::AlignVCenter,
                       who);
            f.setBold(false);
            p.setFont(f);
            p.setPen(c.dim);
            p.drawText(tr, Qt::AlignRight | Qt::AlignVCenter, when);
            m_phoneRows.append({r.intersected(m_phoneList), -(k + 1)}); // negative = recent call
        }
        p.restore();
        for (const QRect &ar : {m_phoneUp, m_phoneDown}) {
            const bool up = ar == m_phoneUp;
            const bool enabled = up ? m_phoneScroll > 0 : m_phoneScroll < maxScroll;
            drawPager(p, ar, up, enabled);
        }
        return;
    }
    const QVector<int> vis = phoneVisible();
    if (m_phoneTab == 0 && !vis.isEmpty()) {
        // Favorites: big tiles (3 x 2), one tap = call (one number) or numbers.
        const int perPage = 6;
        const int pages = (vis.size() + perPage - 1) / perPage;
        m_favPage = qBound(0, m_favPage, pages - 1);
        const int gap = 10;
        const int tw = (m_phoneList.width() - 2 * gap) / 3;
        const int th = (m_phoneList.height() - gap) / 2;
        for (int k = 0; k < perPage && m_favPage * perPage + k < vis.size(); ++k) {
            const int ci = vis[m_favPage * perPage + k];
            const PhoneContact &ct = m_contacts[ci];
            const QRect r(m_phoneList.left() + (k % 3) * (tw + gap), m_phoneList.top() + (k / 3) * (th + gap), tw, th);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, 14, 14);
            const int as = qMin(tw - 20, th * 13 / 20);
            avatar(QRect(r.center().x() - as / 2, r.top() + 8, as, as), ct);
            f.setPixelSize(qMin(bar * 2 / 5, th / 6));
            f.setBold(true);
            p.setFont(f);
            p.setPen(c.text);
            const QRect nr(r.left() + 6, r.top() + 8 + as, r.width() - 12, r.bottom() - (r.top() + 8 + as));
            // Whole name, never cut: two lines, smaller font if needed.
            int px = qMin(bar * 2 / 5, th / 6);
            QRect need;
            for (; px > 10; --px) {
                f.setPixelSize(px);
                need = QFontMetrics(f).boundingRect(nr, Qt::AlignCenter | Qt::TextWordWrap, ct.name);
                if (need.width() <= nr.width() && need.height() <= nr.height()) break;
            }
            p.setFont(f);
            p.drawText(nr, Qt::AlignCenter | Qt::TextWordWrap, ct.name);
            m_phoneRows.append({r, ci});
        }
        for (const QRect &ar : {m_phoneUp, m_phoneDown}) {
            const bool up = ar == m_phoneUp;
            const bool enabled = up ? m_favPage > 0 : m_favPage + 1 < pages;
            drawPager(p, ar, up, enabled);
        }
        return;
    }
    const int rh = phoneRowHeight();
    const int maxScroll = qMax(0, vis.size() * rh - m_phoneList.height());
    m_phoneScroll = qBound(0, m_phoneScroll, maxScroll);
    if (vis.isEmpty()) {
        f.setPixelSize(bar * 2 / 5);
        f.setBold(false);
        p.setFont(f);
        p.setPen(c.dim);
        p.drawText(m_phoneList, Qt::AlignCenter | Qt::TextWordWrap,
                   QStringLiteral("Keine Favoriten.\nIn „Personen“ am Telefon einen Kontakt als Favorit markieren."));
    }
    p.save();
    p.setClipRect(m_phoneList);
    const int first = m_phoneScroll / rh;
    for (int k = first; k < vis.size(); ++k) {
        const QRect r(m_phoneList.left(), m_phoneList.top() + k * rh - m_phoneScroll, m_phoneList.width(), rh - 6);
        if (r.top() > m_phoneList.bottom()) break;
        const PhoneContact &ct = m_contacts[vis[k]];
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, 12, 12);
        const int as = r.height() - 12;
        avatar(QRect(r.left() + 8, r.top() + 6, as, as), ct);
        const QRect tr(r.left() + as + 24, r.top(), r.width() - as - 32, r.height());
        f.setPixelSize(qMin(bar * 2 / 5, r.height() * 2 / 5));
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        drawFit(p, tr.adjusted(0, 0, 0, -r.height() / 3), Qt::AlignLeft | Qt::AlignBottom,
                   ct.name);
        f.setBold(false);
        f.setPixelSize(qMin(bar * 3 / 10, r.height() * 3 / 10));
        p.setFont(f);
        p.setPen(c.dim);
        const QString sub = ct.labels.value(0) + QStringLiteral(" ") + ct.numbers.value(0)
                            + (ct.numbers.size() > 1 ? QStringLiteral("  (+%1)").arg(ct.numbers.size() - 1) : QString());
        drawFit(p, tr.adjusted(0, r.height() * 2 / 3 - 4, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                   sub);
        m_phoneRows.append({r.intersected(m_phoneList), vis[k]});
    }
    p.restore();
    // Page buttons
    for (const QRect &ar : {m_phoneUp, m_phoneDown}) {
        const bool up = ar == m_phoneUp;
        const bool enabled = up ? m_phoneScroll > 0 : m_phoneScroll < maxScroll;
        drawPager(p, ar, up, enabled);
    }
}

void CarScreen::phoneTap(const QPoint &pt)
{
    if (m_phoneDetail >= 0) {
        for (const DialButton &b : m_dialButtons)
            if (b.rect.contains(pt)) {
                emit dial(b.number, m_contacts.value(m_phoneDetail).name, m_contacts.value(m_phoneDetail).photo);
                return;
            }
        return;
    }
    for (int i = 0; i < 3; ++i)
        if (m_phoneTabs[i].contains(pt)) {
            m_phoneTab = i;
            m_phoneScroll = 0;
            m_favPage = 0;
            return;
        }
    const bool favGrid = m_phoneTab == 0;
    const int page = m_phoneList.height() - phoneRowHeight();
    if (m_phoneUp.contains(pt)) { if (favGrid) --m_favPage; else m_phoneScroll -= page; return; }
    if (m_phoneDown.contains(pt)) { if (favGrid) ++m_favPage; else m_phoneScroll += page; return; }
    for (const Row &r : m_phoneRows)
        if (r.rect.contains(pt) && r.contact < 0) {
            const RecentCall &rc = m_recent.value(-r.contact - 1);
            const int ci = contactForNumber(rc.number);
            emit dial(rc.number, ci >= 0 ? m_contacts[ci].name : QString(), ci >= 0 ? m_contacts[ci].photo : QImage());
            return;
        }
    for (const Row &r : m_phoneRows)
        if (r.rect.contains(pt)) {
            if (r.contact < 0 || r.contact >= m_contacts.size()) return; // contacts reloaded since the last frame
            const PhoneContact &ct = m_contacts[r.contact];
            if (favGrid && ct.numbers.size() == 1)
                emit dial(ct.numbers.first(), ct.name, ct.photo); // favorite with one number: call right away
            else
                m_phoneDetail = r.contact;
            return;
        }
}

// Everything lying on the map looks the same: one see-through ground, one corner
// radius, no frames. Two heights: cards (turn, arrival, player, speed) and rows
// (lanes, warning, buttons, 1/8 of the screen).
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
    p.drawRoundedRect(r, 14, 14);
}

void CarScreen::styleMap()
{
    const Palette c = pal();
    m_map->setCardStyle(mapGlass(), c.text, c.dim, padding(), mapCardHeight(), m_safe.height() / 32);
}

void CarScreen::drawNavOnMap(QPainter &p, const QRect &)
{
    const Palette c = pal();
    const int bar = m_safe.height() / 8;
    // Map uses the whole area right of the strip.
    const QRect area = m_area;
    const int pad = padding();
    // Song + buttons bottom right (the speed box is bottom left, the credits below)
    const int gap = mapGap(), big = mapCardHeight();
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
               QStringLiteral("Ziel"), c.accent, c.bg);
        p.restore();
    } else {
        m_navButtons.append({QRect(area.left() + pad, area.top() + pad, bar * 3, bar), QStringLiteral("choose"), QString()});
    }
    if (m_nav.app && m_nav.hasRoute)
        button(QRect(area.left() + pad * 2 + bar * 3, area.top() + pad, bar * 6, bar), QStringLiteral("start"),
               QStringLiteral("Navigation starten"), QColor(40, 170, 80), Qt::white);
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
        drawMdi(p, QRectF(nx).adjusted(m, m, -m, -m), QStringLiteral("next"), on ? c.bg : c.dim);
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
    drawMdi(p, QRectF(play).adjusted(m, m, -m, -m), m_mediaPlaying ? QStringLiteral("pause") : QStringLiteral("play"), c.bg);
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
    p.drawRoundedRect(r, 14, 14);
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
        p.drawRoundedRect(r, 12, 12);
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
        p.drawRoundedRect(field, 10, 10);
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
               c.accent, c.bg, qMin(px, rowH / 2));
        return;
    }

    if (m_navView == 3) {
        // Search results, 4 per page
        if (m_searching || m_results.isEmpty()) {
            f.setPixelSize(bar / 2);
            f.setBold(true);
            p.setFont(f);
            p.setPen(m_searching ? c.text : c.dim);
            p.drawText(body, Qt::AlignCenter | Qt::TextWordWrap,
                       m_searching ? QStringLiteral("Suche läuft") : m_resultNote);
            return;
        }
        const int per = 4;
        const int pages = (m_results.size() + per - 1) / per;
        m_resultPage = qBound(0, m_resultPage, pages - 1);
        const int btnW = bar + 10;
        const QRect list(body.left(), body.top(), body.width() - btnW - 10, body.height());
        const int rh = (list.height() - 3 * 8) / per;
        for (int k = 0; k < per && m_resultPage * per + k < m_results.size(); ++k) {
            const int idx = m_resultPage * per + k;
            const GeoResult &g = m_results[idx];
            const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, 12, 12);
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
                    p.drawRoundedRect(b, 10, 10);
                    QFont bf = f;
                    bf.setPixelSize(qMin(px, bh * 2 / 5));
                    bf.setBold(true);
                    p.setFont(bf);
                    p.setPen(fg);
                    p.drawText(b, Qt::AlignCenter, label);
                    m_navButtons.append({b, kind, QString::number(idx)});
                };
                small(zr, QStringLiteral("pick"), QStringLiteral("Ziel"), c.accent, c.bg);
                if (via) small(sr, QStringLiteral("via"), QStringLiteral("+ Stopp"), c.panelPressed, c.text);
                textRight = -(16 + bw + 8 + (via ? bw + 8 : 0));
            }
            drawMdi(p, QRectF(r.left() + 12, r.center().y() - mi / 2.0, mi, mi),
                    m_fuelList ? QStringLiteral("fuel") : QStringLiteral("marker"), c.accent);
            line(r.adjusted(24 + mi, 4, textRight, -rh / 2), g.title, c.text, qMin(px, rh / 3), true);
            line(r.adjusted(24 + mi, rh / 2, textRight, -4), g.region, c.dim, qMin(px * 4 / 5, rh / 3), false);
            m_navButtons.append({r, QStringLiteral("pick"), QString::number(idx)});
        }
        {
            const QRect upR(list.right() + 10, body.top(), btnW, body.height() / 2 - 5);
            const QRect downR(list.right() + 10, body.center().y() + 5, btnW, body.height() / 2 - 5);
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
        const int btnW = bar + 10;
        const QRect list(body.left(), body.top(), body.width() - btnW - 10, body.height());
        const int rh = (list.height() - 3 * 8) / per;
        for (int k = 0; k < per && m_navContactPage * per + k < items.size(); ++k) {
            const auto &it = items[m_navContactPage * per + k];
            const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, 12, 12);
            line(r.adjusted(16, 4, -16, -rh / 2), it.first, c.text, qMin(px, rh / 3), true);
            line(r.adjusted(16, rh / 2, -16, -4), it.second, c.dim, qMin(px * 4 / 5, rh / 3), false);
            m_navButtons.append({r, QStringLiteral("dest"), it.second});
        }
        {
            const QRect upR(list.right() + 10, body.top(), btnW, body.height() / 2 - 5);
            const QRect downR(list.right() + 10, body.center().y() + 5, btnW, body.height() / 2 - 5);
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
        f.setPixelSize(px * 9 / 10);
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
        p.setBrush(c.panelPressed);
        p.drawRoundedRect(r, 12, 12);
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
        p.drawRoundedRect(r, 10, 10);
        drawMdi(p, QRectF(r.left() + 12, r.center().y() - rh * 0.3, rh * 0.6, rh * 0.6), QStringLiteral("star"), c.accent);
        const QRect tr = r.adjusted(16 + int(rh * 0.6) + 8, 0, -16, 0);
        f.setPixelSize(px * 9 / 10);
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
        y += rh + 6;
    }
    for (const QString &d : m_recentDest) {
        bool isFav = false;
        for (const auto &fv : m_favorites) if (fv.second == d || fv.first == d) isFav = true;
        if (isFav) continue;
        if (y + rh > body.bottom()) break;
        const QRect r(body.left(), y, body.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, 10, 10);
        drawMdi(p, QRectF(r.left() + 12, r.center().y() - rh * 0.3, rh * 0.6, rh * 0.6), QStringLiteral("history"), c.dim);
        line(r.adjusted(16 + int(rh * 0.6) + 8, 0, -16, 0), d, c.text, px * 9 / 10, false);
        m_navButtons.append({r, QStringLiteral("dest"), d});
        y += rh + 6;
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
    if (b.kind == QLatin1String("choose")) {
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
    const int btnW = bar + 10;
    // Driver sits left: page buttons on the left, list on the right
    const QRect list(body.left() + btnW + 10, body.top(), body.width() - btnW - 10, body.height());
    const int rh = (list.height() - (per - 1) * 6) / per;
    QFont f = p.font();
    int slot = 0, startRow = 0, count = first;
    if (m_musicListPage == 0 && stripRows) {
        const int sh = stripRows * rh + 6;
        const int gap = 10;
        const int n = tiles.size();
        const int tw = qMin(sh, (list.width() - (n - 1) * gap) / qMax(1, n));
        for (int k = 0; k < n; ++k) {
            const ListItem &it = m_musicList[tiles[k]];
            const QRect r(list.left() + k * (tw + gap), list.top(), tw, sh);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, 12, 12);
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
        const QRect r(list.left(), list.top() + slot * (rh + 6), list.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, 10, 10);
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
        const QRect tr = r.adjusted(textLeft, 0, -14, it.sub.isEmpty() ? 0 : -rh / 3);
        drawFit(p, tr, Qt::AlignLeft | Qt::AlignVCenter, title);
        if (!it.sub.isEmpty()) {
            f.setBold(false);
            f.setPixelSize(qMin(bar * 3 / 10, rh * 3 / 10));
            p.setFont(f);
            p.setPen(c.dim);
            const QRect sr = r.adjusted(textLeft, rh * 2 / 3 - 4, -14, 0);
            drawFit(p, sr, Qt::AlignLeft | Qt::AlignTop, it.sub);
        }
        m_musicRows.append(qMakePair(r, idx));
    }
    m_mlUp = QRect(body.left(), body.top(), btnW, body.height() / 2 - 5);
    m_mlDown = QRect(body.left(), body.center().y() + 5, btnW, body.height() / 2 - 5);
    for (const QRect &ar : {m_mlUp, m_mlDown}) {
        const bool up = ar == m_mlUp;
        const bool enabled = up ? m_musicListPage > 0 : m_musicListPage + 1 < pages;
        drawPager(p, ar, up, enabled);
    }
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

// Weather app: tabs "Jetzt", "Stunden", "7 Tage", "Route"
static QColor warnColor(int level)
{
    return level >= 3 ? QColor(190, 40, 40) : level == 2 ? QColor(215, 110, 20) : QColor(205, 165, 0);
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
        p.drawRoundedRect(r, 10, 10);
    };
    m_wxWarnRect = QRect();
    // Tabs
    const int th = bar * 4 / 5;
    const QRect tabs(body.left(), body.top(), qMin(body.width() * 3 / 5, bar * 10), th);
    card(tabs, c.panel);
    static const char *tabText[] = {"Jetzt", "Stunden", "7 Tage", "Route"};
    font(th * 2 / 5, true);
    for (int k = 0; k < 4; ++k) {
        m_wxTabs[k] = QRect(tabs.left() + k * tabs.width() / 4, tabs.top(), tabs.width() / 4, th);
        if (k == m_wxTab) {
            p.setBrush(c.accent);
            p.drawRoundedRect(m_wxTabs[k].adjusted(3, 3, -3, -3), (th - 6) / 2.0, (th - 6) / 2.0);
        }
        p.setPen(k == m_wxTab ? QColor(255, 255, 255) : (k == 3 && !m_routeWx.valid ? c.dim : c.text));
        drawFit(p, m_wxTabs[k].adjusted(4, 0, -4, 0), Qt::AlignCenter, QString::fromUtf8(tabText[k]));
    }
    // Right of the tabs: where / what
    font(th * 7 / 20, false);
    p.setPen(c.dim);
    QString info;
    if (m_wxTab == 3 && m_routeWx.valid && !m_routeWx.points.isEmpty())
        info = QStringLiteral("Ankunft %1").arg(m_routeWx.points.last().eta.toString(QStringLiteral("HH:mm")));
    else if (m_wxTab == 1)
        info = QStringLiteral("━ Temperatur  ┅ gefühlt  ▮ Regenchance");
    else if (m_wxTab == 2 && !m_weather.models.isEmpty())
        info = QStringLiteral("Vergleich: ") + m_weather.models.join(QStringLiteral(" · "));
    else if (m_weather.valid)
        info = (m_weather.place.isEmpty() ? QString() : m_weather.place + QStringLiteral(" · "))
               + QStringLiteral("Stand ") + m_weather.fetched.toString(QStringLiteral("HH:mm"));
    drawFit(p, QRect(tabs.right() + pad, tabs.top(), body.right() - tabs.right() - pad, th), Qt::AlignRight | Qt::AlignVCenter, info);
    QRect area(body.left(), tabs.bottom() + pad * 3 / 4, body.width(), body.bottom() - tabs.bottom() - pad * 3 / 4);

    if (!m_weather.valid && m_wxTab != 3) {
        font(bar / 2, true);
        p.setPen(c.dim);
        p.drawText(area, Qt::AlignCenter | Qt::TextWordWrap, QStringLiteral("Noch kein Wetter.\nBraucht die Position des Autos und Internet."));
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
    p.drawRoundedRect(box, 14, 14);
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
    const int bar = m_safe.height() / 8;
    const QRect body = m_body;
    const int perPage = 8;
    const int pages = qMax(1, (m_apps.size() + perPage - 1) / perPage);
    m_appPage = qBound(0, m_appPage, pages - 1);
    // Paging arrows on the right if needed.
    const int arrowW = pages > 1 ? bar + 10 : 0;
    const QRect grid = body.adjusted(arrowW, 0, 0, 0); // arrows on the driver's side
    const int gap = padding();
    const int cw = (grid.width() - 3 * gap) / 4;
    const int ch = (grid.height() - gap) / 2;
    m_appRects.clear();
    const int first = m_appPage * perPage;
    for (int i = first; i < qMin(m_apps.size(), first + perPage); ++i) {
        const int k = i - first;
        m_appRects.append(QRect(grid.left() + (k % 4) * (cw + gap), grid.top() + (k / 4) * (ch + gap), cw, ch));
    }
    if (pages > 1) {
        m_appPrev = QRect(body.left(), body.top(), bar, body.height() / 2 - 6);
        m_appNext = QRect(body.left(), body.center().y() + 6, bar, body.height() / 2 - 6);
    } else {
        m_appPrev = m_appNext = QRect();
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
            if (m_page == Navigation && m_navView != 0) {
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
    p.drawRoundedRect(m_ctxRect, 12, 12);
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

static void drawMdi(QPainter &p, const QRectF &r, const QString &name, const QColor &col)
{
    drawMdiIcon(p, r, name, col);
}

static void drawTileIcon(QPainter &p, const QRectF &r, int page, const QColor &col)
{
    drawMdi(p, r, page == 1 ? QStringLiteral("navigation") : page == 2 ? QStringLiteral("music")
                  : page == 4 ? QStringLiteral("phone") : QStringLiteral("info"), col);
}

// Page up / down button: panel with a chevron
void CarScreen::drawPager(QPainter &p, const QRect &r, bool up, bool enabled)
{
    const Palette c = pal();
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(r, 12, 12);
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
        p.drawRoundedRect(t.rect, 18, 18);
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
        p.drawRoundedRect(r, 16, 16);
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
            drawMdi(p, QRectF(midR).adjusted(bs / 4.0, bs / 4.0, -bs / 4.0, -bs / 4.0), QStringLiteral("radio"), c.bg);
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
                    m_mediaPlaying ? QStringLiteral("pause") : QStringLiteral("play"), c.bg);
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
        bf.setPixelSize(bar * 2 / 5);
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
    case Music: {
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
            break;
        }
        if (m_musicListOn) {
            drawMusicList(p, body);
            break;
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
                p.drawRoundedRect(card, 14, 14);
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
            p.drawRoundedRect(m_listButton, 12, 12);
            g.setPixelSize(bar * 2 / 5);
            g.setBold(true);
            p.setFont(g);
            p.setPen(c.bg);
            p.drawText(m_listButton, Qt::AlignCenter, QStringLiteral("Radio & Musik"));
            g.setBold(false);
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
                    p.drawRoundedRect(r, 14, 14);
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
            break;
        }
        // Cover left, text right, progress, buttons.
        const int artSize = qMin(body.height() - m_playButton.height() - 30, body.width() / 3);
        const QRect artRect(body.left(), body.top() + 5, artSize, artSize);
        if (!m_art.isNull()) {
            p.drawImage(artRect, m_art);
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(artRect, 12, 12);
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
        drawIconIn(m_playButton, m_mediaPlaying ? QStringLiteral("pause") : QStringLiteral("play"), c.bg);
        // "Liste": playlists / track list of the player (if it offers them)
        // Driver sits left: "Liste" left of the previous button
        m_listButton = QRect(body.left(), m_prevButton.top() + m_prevButton.height() / 6, bar * 5 / 2, m_prevButton.height() * 2 / 3);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(m_listButton, 12, 12);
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
        break;
    }
    case Apps: {
        if (m_apps.isEmpty()) {
            p.setPen(c.text);
            p.drawText(body, Qt::AlignCenter | Qt::TextWordWrap,
                       QStringLiteral("Keine Apps gewählt.\nAm Telefon: SailAuto → Apps fürs Auto"));
            break;
        }
        QFont nf = p.font();
        nf.setPixelSize(bar * 2 / 5);
        nf.setBold(true);
        const QFontMetrics nfm(nf);
        for (int i = 0; i < m_appRects.size(); ++i) {
            const QRect r = m_appRects[i];
            const CarApp &a = m_apps[m_appPage * 8 + i];
            p.setPen(Qt::NoPen);
            p.setBrush(i == m_pressedApp ? c.panelPressed : c.panel);
            p.drawRoundedRect(r, 14, 14);
            const int is = qMin(r.width(), r.height()) * 11 / 20;
            const QRect ir(r.center().x() - is / 2, r.top() + r.height() / 10, is, is);
            if (!a.icon.isNull()) {
                p.drawImage(ir, a.icon);
            } else {
                p.setBrush(c.accent);
                p.drawEllipse(ir);
                p.setPen(c.bg);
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
        f.setPixelSize(th * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        for (int k = 0; k < 3; ++k) {
            m_infoTabs[k] = QRect(tabs.left() + k * tabs.width() / 3, tabs.top(), tabs.width() / 3, th);
            if (k == m_infoTab) {
                p.setPen(Qt::NoPen);
                p.setBrush(c.accent);
                p.drawRoundedRect(m_infoTabs[k].adjusted(3, 3, -3, -3), (th - 6) / 2.0, (th - 6) / 2.0);
            }
            p.setPen(k == m_infoTab ? QColor(255, 255, 255) : c.text);
            p.drawText(m_infoTabs[k], Qt::AlignCenter, QString::fromUtf8(tabText[k]));
        }
        const QRect area = body.adjusted(0, th + 10, 0, 0);
        m_settingSegs.clear();
        m_setUp = m_setDown = QRect();
        if (m_infoTab == 0) {
            QStringList keys, vals;
            infoLines(&keys, &vals);
            static const char *infoIcons[] = {"info", "car", "monitor", "night", "link", "fuel"};
            const int rh = qMin(bar, (area.height() + 6) / keys.size());
            f.setPixelSize(rh * 2 / 5);
            f.setBold(true);
            int keyW = 0;
            for (const QString &k : keys) keyW = qMax(keyW, QFontMetrics(f).width(k));
            for (int i = 0; i < keys.size(); ++i) {
                const QRect r(area.left(), area.top() + i * rh, area.width(), rh - 6);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panel);
                p.drawRoundedRect(r, 12, 12);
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
                p.drawText(area, Qt::AlignCenter | Qt::TextWordWrap,
                           QStringLiteral("Noch keine Fahrten mit Verbrauch.\nDer Verbrauch kommt vom Auto (VW, ExLAP)."));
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
            const int perPage = qMax(1, (area.height() + 6) / rh);
            const bool paged = m_settingRows.size() > perPage;
            const int pages = (m_settingRows.size() + perPage - 1) / perPage;
            m_settingsPage = qBound(0, m_settingsPage, qMax(0, pages - 1));
            const QRect list = paged ? area.adjusted(0, 0, -(bar * 6 / 5 + 10), 0) : area;
            f.setPixelSize(rh * 2 / 5);
            f.setBold(true);
            int keyW = 0;
            for (const SettingRow &sr : m_settingRows) keyW = qMax(keyW, QFontMetrics(f).width(sr.label));
            for (int n = 0; n < perPage; ++n) {
                const int i = m_settingsPage * perPage + n;
                if (i >= m_settingRows.size()) break;
                const SettingRow &sr = m_settingRows[i];
                const QRect r(list.left(), list.top() + n * rh, list.width(), rh - 6);
                p.setPen(Qt::NoPen);
                p.setBrush(c.panel);
                p.drawRoundedRect(r, 12, 12);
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
                p.setBrush(c.bg);
                p.drawRoundedRect(sw, sw.height() / 2.0, sw.height() / 2.0);
                for (int k = 0; k < sr.options.size(); ++k) {
                    const QRect sg(sw.left() + k * segW, sw.top(), segW, sw.height());
                    if (k == sr.current) {
                        p.setPen(Qt::NoPen);
                        p.setBrush(c.accent);
                        p.drawRoundedRect(sg.adjusted(2, 2, -2, -2), (sg.height() - 4) / 2.0, (sg.height() - 4) / 2.0);
                    }
                    p.setPen(k == sr.current ? QColor(255, 255, 255) : c.text);
                    drawFit(p, sg.adjusted(6, 0, -6, 0), Qt::AlignCenter, sr.options[k]);
                    m_settingSegs.append({QRect(sg.left(), r.top(), sg.width(), r.height()), sr.key, sr.values.value(k)});
                }
                f.setPixelSize(rh * 2 / 5);
            }
            if (paged) {
                const int pw = bar * 6 / 5;
                const int ph = (area.height() - 10) / 2;
                m_setUp = QRect(area.right() - pw, area.top(), pw, ph);
                m_setDown = QRect(area.right() - pw, area.top() + ph + 10, pw, ph);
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

// ---- Notification history ("Nachrichten") ----

void CarScreen::setNotes(const QVector<Note> &notes, bool canSpeak)
{
    m_notes = notes;
    m_notesSpeak = canSpeak;
    if (m_noteOpen >= 0 && !openNote()) { // deleted meanwhile
        m_noteOpen = -1;
        m_noteReplying = false;
    }
}

void CarScreen::openNotes(int id)
{
    m_page = NotesPage;
    m_noteReplying = false;
    m_noteOpen = -1;
    m_notePage = 0;
    if (id >= 0)
        for (const Note &n : m_notes)
            if (n.id == id) {
                m_noteOpen = id;
                emit noteOpened(id);
            }
}

const CarScreen::Note *CarScreen::openNote() const
{
    for (const Note &n : m_notes)
        if (n.id == m_noteOpen) return &n;
    return nullptr;
}

void CarScreen::noteAction(const QString &a)
{
    const QString kind = a.section(QLatin1Char(':'), 0, 0), arg = a.section(QLatin1Char(':'), 1);
    if (kind == QLatin1String("open")) {
        m_noteOpen = arg.toInt();
        m_noteReplying = false;
        emit noteOpened(m_noteOpen);
    } else if (kind == QLatin1String("page")) {
        m_notePage += arg.toInt();
    } else if (kind == QLatin1String("clear")) {
        emit notesCleared();
    } else if (kind == QLatin1String("speak")) {
        emit noteSpeak(m_noteOpen);
    } else if (kind == QLatin1String("reply")) {
        m_noteReplying = true;
    } else if (kind == QLatin1String("call")) {
        emit noteCall(m_noteOpen);
    } else if (kind == QLatin1String("send")) {
        const int i = arg.toInt();
        if (i >= 0 && i < m_quickReplies.size()) emit noteReply(m_noteOpen, m_quickReplies[i]);
        m_noteReplying = false;
    }
}

void CarScreen::drawNotesPage(QPainter &p, const QRect &body)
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
    auto button = [&](const QRect &r, const QString &action, const QString &icon, const QString &label, bool accent) {
        p.setPen(Qt::NoPen);
        p.setBrush(accent ? c.accent : c.panel);
        p.drawRoundedRect(r, 12, 12);
        const QColor fg = accent ? QColor(255, 255, 255) : c.text;
        font(qMin(bar * 2 / 5, r.height() * 2 / 5), true);
        const int is = icon.isEmpty() ? 0 : qMin(r.height() / 2, bar / 2);
        const int tw = QFontMetrics(f).width(label);
        const int x0 = r.center().x() - (is + (is ? 10 : 0) + tw) / 2;
        if (is) drawMdi(p, QRectF(qMax(r.left() + 6, x0), r.center().y() - is / 2.0, is, is), icon, fg);
        p.setPen(fg);
        drawFit(p, QRect(qMax(r.left() + 6, x0) + is + (is ? 10 : 0), r.top(), r.right() - 6 - (qMax(r.left() + 6, x0) + is + (is ? 10 : 0)), r.height()),
                Qt::AlignLeft | Qt::AlignVCenter, label);
        m_noteBtns.append(qMakePair(r, action));
    };
    m_noteBtns.clear();

    const Note *n = openNote();
    if (n && m_noteReplying) {
        // Quick replies: big buttons, two columns
        const int cnt = qMin(6, m_quickReplies.size());
        if (!cnt) {
            font(bar / 2, true);
            p.setPen(c.dim);
            p.drawText(body, Qt::AlignCenter | Qt::TextWordWrap, QStringLiteral("Keine Schnellantworten.\nIn der App unter Dienste eintragen."));
            return;
        }
        font(bar * 3 / 10, false);
        p.setPen(c.dim);
        const int lh = QFontMetrics(f).height();
        p.drawText(QRect(body.left(), body.top(), body.width(), lh), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("SMS an %1 – antippen sendet sofort").arg(n->title));
        const QRect area = body.adjusted(0, lh + pad / 2, 0, 0);
        const int rows = (cnt + 1) / 2;
        const int bw = (area.width() - pad / 2) / 2, bh = qMin(bar * 3 / 2, (area.height() - (rows - 1) * pad / 2) / qMax(1, rows));
        for (int i = 0; i < cnt; ++i) {
            const QRect r(area.left() + (i % 2) * (bw + pad / 2), area.top() + (i / 2) * (bh + pad / 2), bw, bh);
            p.setPen(Qt::NoPen);
            p.setBrush(i == 0 ? c.panelPressed : c.panel);
            p.drawRoundedRect(r, 12, 12);
            font(qMin(bar * 7 / 20, bh / 3), true);
            p.setPen(c.text);
            p.drawText(r.adjusted(pad, 4, -pad, -4), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, m_quickReplies[i]);
            m_noteBtns.append(qMakePair(r, QStringLiteral("send:%1").arg(i)));
        }
        return;
    }

    if (n) {
        // One note: who, when, text, actions
        const int btnH = bar;
        const QRect box(body.left(), body.top(), body.width(), body.height() - btnH - pad / 2);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(box, 12, 12);
        const QRect in = box.adjusted(pad, pad / 2, -pad, -pad / 2);
        font(bar * 9 / 20, true);
        p.setPen(c.text);
        const int th = QFontMetrics(f).height();
        drawFit(p, QRect(in.left(), in.top(), in.width() - bar * 2, th), Qt::AlignLeft | Qt::AlignVCenter,
                n->title.isEmpty() ? n->app : n->title);
        font(bar * 3 / 10, false);
        p.setPen(c.dim);
        p.drawText(QRect(in.right() - bar * 2, in.top(), bar * 2, th), Qt::AlignRight | Qt::AlignVCenter, n->time.toString(QStringLiteral("HH:mm")));
        const int sh = QFontMetrics(f).height();
        p.drawText(QRect(in.left(), in.top() + th, in.width(), sh), Qt::AlignLeft | Qt::AlignVCenter, n->app);
        int textBottom = in.bottom();
        if (!n->status.isEmpty()) {
            font(bar * 3 / 10, true);
            p.setPen(n->status.startsWith(QStringLiteral("Nicht")) ? QColor(230, 110, 60) : c.accent);
            drawFit(p, QRect(in.left(), in.bottom() - sh, in.width(), sh), Qt::AlignLeft | Qt::AlignVCenter, n->status);
            textBottom -= sh + 4;
        }
        font(bar * 2 / 5, false);
        p.setPen(c.text);
        p.drawText(QRect(in.left(), in.top() + th + sh + pad / 2, in.width(), textBottom - (in.top() + th + sh + pad / 2)),
                   Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, n->body.isEmpty() ? QStringLiteral("(kein Text)") : n->body);
        // Actions
        QVector<QPair<QString, QPair<QString, QString>>> acts; // action, icon, label
        if (!n->number.isEmpty()) acts.append(qMakePair(QStringLiteral("reply"), qMakePair(QStringLiteral("text"), QStringLiteral("Antworten"))));
        if (m_notesSpeak) acts.append(qMakePair(QStringLiteral("speak"), qMakePair(QStringLiteral("volume"), QStringLiteral("Vorlesen"))));
        if (!n->number.isEmpty()) acts.append(qMakePair(QStringLiteral("call"), qMakePair(QStringLiteral("phone"), QStringLiteral("Anrufen"))));
        if (acts.isEmpty()) {
            font(bar * 3 / 10, false);
            p.setPen(c.dim);
            p.drawText(QRect(body.left(), box.bottom() + pad / 2, body.width(), btnH), Qt::AlignCenter,
                       QStringLiteral("Antworten geht nur bei SMS mit bekannter Nummer"));
            return;
        }
        const int bw = (body.width() - (acts.size() - 1) * pad / 2) / acts.size();
        for (int i = 0; i < acts.size(); ++i)
            button(QRect(body.left() + i * (bw + pad / 2), box.bottom() + pad / 2, bw, btnH), acts[i].first,
                   acts[i].second.first, acts[i].second.second, i == 0);
        return;
    }

    // List, newest first, 4 per page
    if (m_notes.isEmpty()) {
        font(bar / 2, true);
        p.setPen(c.dim);
        p.drawText(body, Qt::AlignCenter | Qt::TextWordWrap,
                   QStringLiteral("Keine Benachrichtigungen.\nNeue erscheinen hier, solange SailAuto läuft."));
        return;
    }
    const int headH = bar * 3 / 5;
    font(bar * 3 / 10, false);
    p.setPen(c.dim);
    int unread = 0;
    for (const Note &x : m_notes)
        if (!x.read) ++unread;
    p.drawText(QRect(body.left(), body.top(), body.width() / 2, headH), Qt::AlignLeft | Qt::AlignVCenter,
               unread ? QStringLiteral("%1 neu · %2 insgesamt").arg(unread).arg(m_notes.size()) : QStringLiteral("%1 insgesamt").arg(m_notes.size()));
    button(QRect(body.right() - bar * 3, body.top(), bar * 3, headH), QStringLiteral("clear"), QStringLiteral("close"),
           QStringLiteral("Alle löschen"), false);
    const int per = 4;
    const int pages = (m_notes.size() + per - 1) / per;
    m_notePage = qBound(0, m_notePage, pages - 1);
    const int btnW = bar + 10;
    const QRect list(body.left(), body.top() + headH + pad / 2, body.width() - btnW - 10, body.height() - headH - pad / 2);
    const int rh = (list.height() - 3 * 8) / per;
    for (int k = 0; k < per && m_notePage * per + k < m_notes.size(); ++k) {
        const Note &x = m_notes[m_notePage * per + k];
        const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, 12, 12);
        const int mi = rh / 2;
        drawMdi(p, QRectF(r.left() + 12, r.center().y() - mi / 2.0, mi, mi),
                x.number.isEmpty() ? QStringLiteral("bell") : QStringLiteral("text"), x.read ? c.dim : c.accent);
        if (!x.read) {
            p.setPen(Qt::NoPen);
            p.setBrush(c.accent);
            p.drawEllipse(QPointF(r.left() + 12 + mi, r.top() + rh / 4.0), rh / 12.0, rh / 12.0);
        }
        const QRect tr = r.adjusted(24 + mi, 4, -14, -4);
        font(qMin(bar * 2 / 5, rh / 3), !x.read);
        p.setPen(c.text);
        const QString when = x.time.date() == QDate::currentDate() ? x.time.toString(QStringLiteral("HH:mm"))
                                                                    : x.time.toString(QStringLiteral("dd.MM. HH:mm"));
        const int ww = QFontMetrics(f).width(when) + 8;
        drawFit(p, QRect(tr.left(), tr.top(), tr.width() - ww, tr.height() / 2), Qt::AlignLeft | Qt::AlignVCenter,
                x.title.isEmpty() ? x.app : x.title);
        p.setPen(c.dim);
        p.drawText(QRect(tr.right() - ww, tr.top(), ww, tr.height() / 2), Qt::AlignRight | Qt::AlignVCenter, when);
        font(qMin(bar * 3 / 10, rh / 4), false);
        const QString preview = x.app + QStringLiteral(" · ") + x.body.simplified();
        p.drawText(QRect(tr.left(), tr.top() + tr.height() / 2, tr.width(), tr.height() / 2), Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetrics(f).elidedText(preview, Qt::ElideRight, tr.width()));
        m_noteBtns.append(qMakePair(r, QStringLiteral("open:%1").arg(x.id)));
    }
    const QRect upR(list.right() + 10, list.top(), btnW, list.height() / 2 - 5);
    const QRect downR(list.right() + 10, list.center().y() + 5, btnW, list.height() / 2 - 5);
    drawPager(p, upR, true, m_notePage > 0);
    drawPager(p, downR, false, m_notePage + 1 < pages);
    m_noteBtns.append(qMakePair(upR, QStringLiteral("page:-1")));
    m_noteBtns.append(qMakePair(downR, QStringLiteral("page:1")));
}

// ---- Video test app (Piped / YouTube) ----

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

static QString fmtDuration(qint64 secs)
{
    if (secs < 0) secs = 0;
    return secs >= 3600 ? QStringLiteral("%1:%2:%3").arg(secs / 3600).arg((secs / 60) % 60, 2, 10, QLatin1Char('0')).arg(secs % 60, 2, 10, QLatin1Char('0'))
                        : QStringLiteral("%1:%2").arg(secs / 60).arg(secs % 60, 2, 10, QLatin1Char('0'));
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
        const QColor fg = accent ? QColor(255, 255, 255) : c.text;
        font(r.height() * 2 / 5, true);
        const int is = icon.isEmpty() ? 0 : r.height() * 3 / 5;
        const int tw = label.isEmpty() ? 0 : qMin(QFontMetrics(f).width(label), r.width() - is - 24);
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
                p.drawRoundedRect(QRect(r.center().x() - bar * 5 / 2, r.center().y() - bar * 5 / 4, bar * 5, bar * 5 / 2), 16, 16);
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
            p.drawRoundedRect(panel, 16, 16);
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
                p.drawRoundedRect(r, 10, 10);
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
        p.drawRoundedRect(r, 10, 10);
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
    const int btnW = bar + 10;
    const QRect list(area.left(), area.top(), area.width() - btnW - 10, area.height());
    const int rh = (list.height() - (per - 1) * 8) / per;
    for (int k = 0; k < per && m_videoListPage * per + k < m_videoItems.size(); ++k) {
        const VideoItem &v = m_videoItems[m_videoListPage * per + k];
        const bool isList = !v.kind.isEmpty();
        const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, 12, 12);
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
    const QRect upR(list.right() + 10, list.top(), btnW, list.height() / 2 - 5);
    const QRect downR(list.right() + 10, list.center().y() + 5, btnW, list.height() / 2 - 5);
    drawPager(p, upR, true, m_videoListPage > 0);
    drawPager(p, downR, false, m_videoListPage + 1 < pages);
    m_videoBtns.append(qMakePair(upR, QStringLiteral("page:-1")));
    m_videoBtns.append(qMakePair(downR, QStringLiteral("page:1")));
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
    p.drawRoundedRect(art, 14, 14);
    if (!m_radioArt.isNull()) {
        const bool logo = m_radioArtKind == QLatin1String("logo");
        const QRect in = logo ? art.adjusted(side / 8, side / 8, -side / 8, -side / 8) : art;
        const QSize sz = m_radioArt.size().scaled(in.size(), Qt::KeepAspectRatio);
        const QRect r(in.center().x() - sz.width() / 2, in.center().y() - sz.height() / 2, sz.width(), sz.height());
        p.save();
        QPainterPath clip;
        clip.addRoundedRect(art, 14, 14);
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
        const QRect pill(col.right() - pw + 1, y - bar / 8, pw, bar * 5 / 8);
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
        p.drawRoundedRect(r.adjusted(1, 1, -1, -1), rowH / 4.0, rowH / 4.0);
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
        p.drawRoundedRect(r.adjusted(1, 1, -1, -1), rowH / 4.0, rowH / 4.0);
        g.setPixelSize(bar * 7 / 20);
        g.setBold(true);
        p.setFont(g);
        p.setPen(c.accent);
        p.drawText(r, Qt::AlignCenter, QStringLiteral("Seite %1/%2 ›").arg(m_radioListPage + 1).arg(pages));
        m_radioBtns.append(qMakePair(r, QStringLiteral("listpage")));
    }
}
