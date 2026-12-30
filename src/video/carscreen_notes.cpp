// CarScreen: notification history ("Nachrichten")
#include "carscreen.h"
#include "carscreen_p.h"

#include <QColor>
#include <QDate>
#include <QFont>
#include <QFontMetrics>
#include <QLatin1Char>
#include <QLatin1String>
#include <QPainter>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QVector>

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
        const bool pill = r.height() < bar;
        p.drawRoundedRect(r, pill ? r.height() / 2.0 : kCorner, pill ? r.height() / 2.0 : kCorner);
        const QColor fg = accent ? onAccent() : c.text;
        font(pill ? bar * 7 / 20 : bar * 2 / 5, true);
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
            drawEmpty(p, body, QStringLiteral("Keine Schnellantworten.\nIn der App unter Dienste eintragen."));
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
            p.drawRoundedRect(r, kCorner, kCorner);
            font(qMin(bar * 2 / 5, bh / 3), true);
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
        p.drawRoundedRect(box, kCorner, kCorner);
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
        drawEmpty(p, body, QStringLiteral("Keine Benachrichtigungen.\nNeue erscheinen hier, solange SailAuto läuft."));
        return;
    }
    const int headH = bar * 4 / 5;
    font(bar * 3 / 10, false);
    p.setPen(c.dim);
    int unread = 0;
    for (const Note &x : m_notes)
        if (!x.read) ++unread;
    p.drawText(QRect(body.left(), body.top(), body.width() / 2, headH), Qt::AlignLeft | Qt::AlignVCenter,
               unread ? QStringLiteral("%1 neu · %2 insgesamt").arg(unread).arg(m_notes.size()) : QStringLiteral("%1 insgesamt").arg(m_notes.size()));
    button(QRect(body.right() + 1 - bar * 7 / 2, body.top(), bar * 7 / 2, headH), QStringLiteral("clear"), QStringLiteral("close"),
           QStringLiteral("Alle löschen"), false);
    const int per = 4;
    const int pages = (m_notes.size() + per - 1) / per;
    m_notePage = qBound(0, m_notePage, pages - 1);
    QRect upR, downR;
    const QRect list = pagerColumn(body.adjusted(0, headH + uiGap(), 0, 0), &upR, &downR);
    const int rh = (list.height() - 3 * 8) / per;
    for (int k = 0; k < per && m_notePage * per + k < m_notes.size(); ++k) {
        const Note &x = m_notes[m_notePage * per + k];
        const QRect r(list.left(), list.top() + k * (rh + 8), list.width(), rh);
        p.setPen(Qt::NoPen);
        p.setBrush(c.panel);
        p.drawRoundedRect(r, kCorner, kCorner);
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
        font(bar * 3 / 10, false);
        const QString preview = x.app + QStringLiteral(" · ") + x.body.simplified();
        p.drawText(QRect(tr.left(), tr.top() + tr.height() / 2, tr.width(), tr.height() / 2), Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetrics(f).elidedText(preview, Qt::ElideRight, tr.width()));
        m_noteBtns.append(qMakePair(r, QStringLiteral("open:%1").arg(x.id)));
    }
    drawPager(p, upR, true, m_notePage > 0);
    drawPager(p, downR, false, m_notePage + 1 < pages);
    m_noteBtns.append(qMakePair(upR, QStringLiteral("page:-1")));
    m_noteBtns.append(qMakePair(downR, QStringLiteral("page:1")));
}
