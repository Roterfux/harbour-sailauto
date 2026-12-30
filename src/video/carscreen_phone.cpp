// CarScreen: calls, contacts, recent calls
#include "carscreen.h"
#include "carscreen_p.h"

#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QLatin1Char>
#include <QLatin1String>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPoint>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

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
        p.drawRoundedRect(r, kCorner, kCorner);
        QFont bf = f;
        bf.setBold(true);
        bf.setPixelSize(qMin(r.height() * 2 / 5, bar * 2 / 5));
        p.setFont(bf);
        const QColor fg = action.startsWith(QLatin1String("silence")) ? c.text : QColor(255, 255, 255);
        p.setPen(fg);
        const QString icon = action == QLatin1String("answer") ? QStringLiteral("phone")
                             : action.startsWith(QLatin1String("silence")) ? QStringLiteral("volume_off")
                                                                          : QStringLiteral("hangup");
        const int is = qMin(r.height() * 2 / 5, bar * 3 / 5);
        if (r.height() > bar * 3 / 2) { // tall: icon above the text
            drawMdi(p, QRectF(r.center().x() - is / 2.0, r.top() + r.height() / 8.0, is, is), icon, fg);
            p.drawText(r.adjusted(4, r.height() / 8 + is, -4, -4), Qt::AlignCenter, label);
        } else {
            const int tw = QFontMetrics(bf).width(label);
            const int x0 = r.center().x() - (is + 8 + tw) / 2;
            drawMdi(p, QRectF(x0, r.center().y() - is / 2.0, is, is), icon, fg);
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
            p.setPen(onAccent());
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
    p.drawRoundedRect(strip, kCorner, kCorner);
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
        drawEmpty(p, body,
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
            p.drawRoundedRect(r, kCorner, kCorner);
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
        p.drawRoundedRect(m_phoneTabs[i], kCorner, kCorner);
        f.setPixelSize(bar * 2 / 5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(i == m_phoneTab ? onAccent() : c.text);
        static const char *tabIcons[] = {"star", "account", "history"};
        const int is = tabH * 2 / 5;
        drawMdi(p, QRectF(m_phoneTabs[i].center().x() - is / 2.0, m_phoneTabs[i].top() + tabH / 8.0, is, is),
                QString::fromLatin1(tabIcons[i]), i == m_phoneTab ? onAccent() : c.accent);
        drawFit(p, QRect(m_phoneTabs[i].left() + 4, m_phoneTabs[i].top() + tabH / 8 + is, m_phoneTabs[i].width() - 8,
                         tabH - tabH / 8 - is - 4), Qt::AlignCenter, QString::fromUtf8(tabNames[i]));
    }
    m_phoneList = pagerColumn(body.adjusted(tabW + uiGap(), 0, 0, 0), &m_phoneUp, &m_phoneDown);

    if (m_phoneTab == 2) {
        // Recent calls: arrow (in/out, red = missed), name or number, time.
        const int rh = phoneRowHeight();
        const int maxScroll = qMax(0, m_recent.size() * rh - m_phoneList.height());
        m_phoneScroll = qBound(0, m_phoneScroll, maxScroll);
        if (m_recent.isEmpty()) {
            drawEmpty(p, m_phoneList, QStringLiteral("Keine Anrufe in der Liste."));
        }
        p.save();
        p.setClipRect(m_phoneList);
        const QDate today = QDate::currentDate();
        for (int k = m_phoneScroll / rh; k < m_recent.size(); ++k) {
            const QRect r(m_phoneList.left(), m_phoneList.top() + k * rh - m_phoneScroll, m_phoneList.width(), rh - 8);
            if (r.top() > m_phoneList.bottom()) break;
            const RecentCall &rc = m_recent[k];
            const int ci = contactForNumber(rc.number);
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(r, kCorner, kCorner);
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
            p.drawRoundedRect(r, kCorner, kCorner);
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
        drawEmpty(p, m_phoneList,
                  QStringLiteral("Keine Favoriten.\nIn „Personen“ am Telefon einen Kontakt als Favorit markieren."));
    }
    p.save();
    p.setClipRect(m_phoneList);
    const int first = m_phoneScroll / rh;
    for (int k = first; k < vis.size(); ++k) {
        const QRect r(m_phoneList.left(), m_phoneList.top() + k * rh - m_phoneScroll, m_phoneList.width(), rh - 8);
        if (r.top() > m_phoneList.bottom()) break;
        const PhoneContact &ct = m_contacts[vis[k]];
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
        const int as = r.height() - 12;
        avatar(QRect(r.left() + 8, r.top() + 6, as, as), ct);
        const QRect tr(r.left() + as + 24, r.top(), r.width() - as - 32, r.height());
        f.setPixelSize(qMin(bar * 2 / 5, r.height() * 2 / 5));
        f.setBold(true);
        p.setFont(f);
        p.setPen(c.text);
        drawFit(p, tr.adjusted(0, 4, 0, -r.height() * 9 / 20), Qt::AlignLeft | Qt::AlignVCenter,
                   ct.name);
        f.setBold(false);
        f.setPixelSize(qMin(bar * 3 / 10, r.height() * 3 / 10));
        p.setFont(f);
        p.setPen(c.dim);
        const QString sub = ct.labels.value(0) + QStringLiteral(" ") + ct.numbers.value(0)
                            + (ct.numbers.size() > 1 ? QStringLiteral("  (+%1)").arg(ct.numbers.size() - 1) : QString());
        drawFit(p, tr.adjusted(0, r.height() * 11 / 20, 0, -4), Qt::AlignLeft | Qt::AlignVCenter,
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
