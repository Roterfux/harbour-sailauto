#include "minigames.h"

#include <QDateTime>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QtMath>

namespace {

const int kSafeNumbers = 40;

QString fmtTime(qint64 ms)
{
    const qint64 tenths = ms / 100;
    if (tenths < 600)
        return QStringLiteral("%1,%2 s").arg(tenths / 10).arg(tenths % 10);
    return QStringLiteral("%1:%2 min").arg(tenths / 600).arg((tenths / 10) % 60, 2, 10, QLatin1Char('0'));
}

void setPx(QPainter &p, int px, bool bold)
{
    QFont f = p.font();
    f.setPixelSize(qMax(8, px));
    f.setBold(bold);
    p.setFont(f);
}

// distance on the dial, 0..20
double dialDist(double a, double b)
{
    double d = std::fmod(std::fabs(a - b), double(kSafeNumbers));
    return qMin(d, kSafeNumbers - d);
}

int rnd(int n) { return n > 0 ? qrand() % n : 0; }

void drawButton(QPainter &p, const QRect &r, const QString &t, const QColor &bg, const QColor &fg)
{
    p.setPen(Qt::NoPen);
    p.setBrush(bg);
    p.drawRoundedRect(r, r.height() / 2.0, r.height() / 2.0);
    p.setPen(fg);
    p.drawText(r, Qt::AlignCenter, t);
}

} // namespace

MiniGames::MiniGames(QObject *parent) : QObject(parent)
{
    qsrand(uint(QDateTime::currentMSecsSinceEpoch() & 0xffffffff));
    QSettings st;
    m_mazeBest = st.value(QStringLiteral("games/mazeBest"), 0).toInt();
    m_safeBest = st.value(QStringLiteral("games/safeBest"), 0).toInt();
}

QString MiniGames::title() const
{
    switch (m_game) {
    case Maze: return QStringLiteral("Kugel-Labyrinth");
    case Safe: return QStringLiteral("Tresor knacken");
    default: return QStringLiteral("Spiele");
    }
}

void MiniGames::back()
{
    m_game = Menu;
    m_dragging = false;
    m_turning = false;
    m_tilt = QPointF();
}

void MiniGames::setPaused(bool paused)
{
    if (paused == m_paused) return;
    m_paused = paused;
    m_dragging = false;
    m_turning = false;
    m_tilt = QPointF();
    m_frame.invalidate();
}

// ---------------------------------------------------------------- input

void MiniGames::touch(int action, const QPoint &pt)
{
    if (m_paused) return;
    if (m_game == Menu) {
        if (action != 1) return;
        if (m_menuMaze.contains(pt)) {
            m_game = Maze;
            newMaze();
            emit log(QStringLiteral("Spiel: Kugel-Labyrinth"));
        } else if (m_menuSafe.contains(pt)) {
            m_game = Safe;
            newSafe();
            emit log(QStringLiteral("Spiel: Tresor knacken"));
        }
        return;
    }
    if (m_game == Maze) {
        if (m_won) {
            if (action == 1 && m_againBtn.contains(pt)) newMaze();
            return;
        }
        if (action == 0) {
            m_dragging = true;
            m_dragStart = pt;
            m_tilt = QPointF();
        } else if (action == 2 && m_dragging) {
            // the finger is a joystick: offset from where it went down = tilt
            const double range = qMax(30.0, m_board.height() / 5.0);
            QPointF t((pt.x() - m_dragStart.x()) / range, (pt.y() - m_dragStart.y()) / range);
            const double len = std::hypot(t.x(), t.y());
            if (len > 1) t /= len;
            m_tilt = t;
        } else if (action == 1) {
            m_dragging = false;
            m_tilt = QPointF();
        }
        return;
    }
    // Safe
    if (m_open) {
        if (action == 1 && m_safeAgain.contains(pt)) newSafe();
        return;
    }
    const QPointF v = QPointF(pt) - m_dialCenter;
    if (action == 0) {
        if (std::hypot(v.x(), v.y()) < m_dialRadius * 1.6) {
            m_turning = true;
            m_lastAngle = std::atan2(v.y(), v.x());
        }
    } else if (action == 2 && m_turning) {
        if (std::hypot(v.x(), v.y()) < m_dialRadius * 0.15) return; // too close to the middle: angle jumps
        const double a = std::atan2(v.y(), v.x());
        double d = a - m_lastAngle;
        if (d > M_PI) d -= 2 * M_PI;
        if (d < -M_PI) d += 2 * M_PI;
        m_lastAngle = a;
        turnDial(d / (2 * M_PI) * kSafeNumbers); // screen y is down: d > 0 = clockwise = right
    } else if (action == 1 && m_turning) {
        m_turning = false;
        m_dial = std::fmod(std::round(m_dial) + kSafeNumbers, double(kSafeNumbers)); // settle on a number
    }
}

void MiniGames::rotary(int delta)
{
    if (m_paused || m_game != Safe || m_open || delta == 0) return;
    turnDial(delta);
    m_dial = std::fmod(std::round(m_dial) + kSafeNumbers, double(kSafeNumbers));
}

// ---------------------------------------------------------------- paint

void MiniGames::paint(QPainter &p, const QRect &r, const Colors &c, int unit)
{
    // the controller draws only 5 times a second while the picture stands still:
    // clocks use the real time, the ball moves in short steps
    double raw = 0;
    if (m_frame.isValid()) raw = qMin(1.0, m_frame.restart() / 1000.0);
    else m_frame.start();
    if (m_paused) raw = 0;
    const double dt = qMin(0.06, raw);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    if (m_game == Menu) {
        const int pad = unit / 4;
        const int w = (r.width() - pad) / 2;
        const int h = qMin(r.height(), unit * 4);
        const int top = r.top() + (r.height() - h) / 2;
        m_menuMaze = QRect(r.left(), top, w, h);
        m_menuSafe = QRect(r.left() + w + pad, top, w, h);
        for (int k = 0; k < 2; ++k) {
            const QRect t = k ? m_menuSafe : m_menuMaze;
            p.setPen(Qt::NoPen);
            p.setBrush(c.panel);
            p.drawRoundedRect(t, unit / 4.0, unit / 4.0);
            const QRectF icon(t.center().x() - unit * 0.9, t.top() + unit * 0.35, unit * 1.8, unit * 1.8);
            if (k == 0) { // small maze with a ball
                p.setPen(QPen(c.text, qMax(2, unit / 14), Qt::SolidLine, Qt::RoundCap));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(icon, 4, 4);
                const double s = icon.width() / 4;
                p.drawLine(QPointF(icon.left() + s, icon.top()), QPointF(icon.left() + s, icon.top() + 3 * s));
                p.drawLine(QPointF(icon.left() + 2 * s, icon.bottom()), QPointF(icon.left() + 2 * s, icon.top() + s));
                p.drawLine(QPointF(icon.left() + 3 * s, icon.top()), QPointF(icon.left() + 3 * s, icon.top() + 3 * s));
                p.setPen(Qt::NoPen);
                p.setBrush(c.accent);
                p.drawEllipse(QPointF(icon.left() + s / 2, icon.top() + s / 2), s * 0.32, s * 0.32);
                p.setBrush(c.bg);
                p.drawEllipse(QPointF(icon.right() - s / 2, icon.bottom() - s / 2), s * 0.32, s * 0.32);
            } else { // dial
                p.setPen(QPen(c.text, qMax(2, unit / 14)));
                p.setBrush(c.bg);
                p.drawEllipse(icon);
                for (int i = 0; i < 12; ++i) {
                    const double a = i * M_PI / 6;
                    const QPointF m = icon.center();
                    const double r0 = icon.width() / 2 * 0.72, r1 = icon.width() / 2 * 0.9;
                    p.drawLine(m + QPointF(std::sin(a) * r0, -std::cos(a) * r0), m + QPointF(std::sin(a) * r1, -std::cos(a) * r1));
                }
                p.setPen(Qt::NoPen);
                p.setBrush(c.accent);
                p.drawEllipse(icon.center(), icon.width() * 0.16, icon.width() * 0.16);
            }
            p.setPen(c.text);
            setPx(p, unit * 9 / 20, true);
            const QRect tr(t.left(), int(icon.bottom()) + unit / 5, t.width(), unit * 3 / 5);
            p.drawText(tr, Qt::AlignCenter, k ? QStringLiteral("Tresor knacken") : QStringLiteral("Kugel-Labyrinth"));
            p.setPen(c.dim);
            setPx(p, unit * 7 / 20, false);
            const int best = k ? m_safeBest : m_mazeBest;
            p.drawText(QRect(t.left(), tr.bottom(), t.width(), unit / 2), Qt::AlignCenter,
                       best > 0 ? QStringLiteral("Bestzeit %1").arg(fmtTime(best))
                                : (k ? QStringLiteral("Zahlen am Klicken erkennen") : QStringLiteral("Kugel ins Loch rollen")));
        }
    } else if (m_game == Maze) {
        if (!m_won) m_mazeMs += qint64(raw * 1000);
        stepMaze(dt);
        paintMaze(p, r, c, unit);
    } else {
        if (!m_open && raw > 0) {
            m_safeMs += qint64(raw * 1000);
            checkRest();
        }
        paintSafe(p, r, c, unit);
    }

    if (m_paused) {
        p.setPen(Qt::NoPen);
        QColor dim = c.bg;
        dim.setAlpha(210);
        p.setBrush(dim);
        p.drawRect(r);
        p.setPen(c.text);
        setPx(p, unit / 2, true);
        p.drawText(r, Qt::AlignCenter, QStringLiteral("Spiele nur im Stand\n(Parkstellung oder Handbremse)"));
    }
    p.restore();
}

// ---------------------------------------------------------------- maze

void MiniGames::newMaze()
{
    m_walls = QVector<quint8>(m_cols * m_rows, 15);
    QVector<bool> seen(m_cols * m_rows, false);
    QVector<int> stack;
    stack << 0;
    seen[0] = true;
    static const int dx[4] = {0, 1, 0, -1}, dy[4] = {-1, 0, 1, 0};
    static const quint8 bit[4] = {1, 2, 4, 8}, opp[4] = {4, 8, 1, 2};
    while (!stack.isEmpty()) {
        const int cell = stack.last();
        const int x = cell % m_cols, y = cell / m_cols;
        int dirs[4], n = 0;
        for (int d = 0; d < 4; ++d) {
            const int nx = x + dx[d], ny = y + dy[d];
            if (nx >= 0 && ny >= 0 && nx < m_cols && ny < m_rows && !seen[ny * m_cols + nx]) dirs[n++] = d;
        }
        if (!n) {
            stack.removeLast();
            continue;
        }
        const int d = dirs[rnd(n)];
        const int next = (y + dy[d]) * m_cols + x + dx[d];
        m_walls[cell] &= ~bit[d];
        m_walls[next] &= ~opp[d];
        seen[next] = true;
        stack << next;
    }
    m_ball = QPointF(0.5, 0.5);
    m_vel = QPointF();
    m_tilt = QPointF();
    m_dragging = false;
    m_won = false;
    m_mazeMs = 0;
}

void MiniGames::stepMaze(double dt)
{
    if (m_won || dt <= 0 || m_walls.isEmpty()) return;
    const double rb = 0.27, accel = 4.5, maxV = 2.4;
    m_vel += m_tilt * accel * dt;
    m_vel *= qMax(0.0, 1 - 1.6 * dt); // rolling friction
    const double v = std::hypot(m_vel.x(), m_vel.y());
    if (v > maxV) m_vel *= maxV / v;
    const int steps = int(v * dt / 0.08) + 1;
    const double h = dt / steps;
    auto wallAt = [this](int x, int y, quint8 b) {
        if (x < 0 || y < 0 || x >= m_cols || y >= m_rows) return false;
        return (m_walls[y * m_cols + x] & b) != 0;
    };
    // a grid point with a wall touching it: the ball can hit its end
    auto post = [&](int gx, int gy) {
        return wallAt(gx - 1, gy - 1, 2) || wallAt(gx - 1, gy - 1, 4) || wallAt(gx, gy - 1, 8) || wallAt(gx, gy - 1, 4)
               || wallAt(gx - 1, gy, 2) || wallAt(gx - 1, gy, 1) || wallAt(gx, gy, 8) || wallAt(gx, gy, 1);
    };
    for (int s = 0; s < steps; ++s) {
        int cx = qBound(0, int(m_ball.x()), m_cols - 1), cy = qBound(0, int(m_ball.y()), m_rows - 1);
        double nx = m_ball.x() + m_vel.x() * h;
        if (m_vel.x() > 0 && nx + rb > cx + 1 && wallAt(cx, cy, 2)) { nx = cx + 1 - rb; m_vel.rx() *= -0.25; }
        if (m_vel.x() < 0 && nx - rb < cx && wallAt(cx, cy, 8)) { nx = cx + rb; m_vel.rx() *= -0.25; }
        m_ball.setX(nx);
        cx = qBound(0, int(m_ball.x()), m_cols - 1);
        double ny = m_ball.y() + m_vel.y() * h;
        if (m_vel.y() > 0 && ny + rb > cy + 1 && wallAt(cx, cy, 4)) { ny = cy + 1 - rb; m_vel.ry() *= -0.25; }
        if (m_vel.y() < 0 && ny - rb < cy && wallAt(cx, cy, 1)) { ny = cy + rb; m_vel.ry() *= -0.25; }
        m_ball.setY(ny);
        cy = qBound(0, int(m_ball.y()), m_rows - 1);
        for (int j = 0; j < 2; ++j)
            for (int i = 0; i < 2; ++i) {
                const int gx = cx + i, gy = cy + j;
                const QPointF d = m_ball - QPointF(gx, gy);
                const double dist = std::hypot(d.x(), d.y());
                if (dist >= rb || dist < 1e-6 || !post(gx, gy)) continue;
                const QPointF n = d / dist;
                m_ball = QPointF(gx, gy) + n * rb;
                const double into = m_vel.x() * n.x() + m_vel.y() * n.y();
                if (into < 0) m_vel -= n * into * 1.25;
            }
        m_ball.setX(qBound(rb, m_ball.x(), m_cols - rb));
        m_ball.setY(qBound(rb, m_ball.y(), m_rows - rb));
    }
    const QPointF goal(m_cols - 0.5, m_rows - 0.5);
    if (std::hypot(m_ball.x() - goal.x(), m_ball.y() - goal.y()) < 0.28) {
        m_won = true;
        m_ball = goal;
        m_vel = QPointF();
        m_shake.start(); // fall-in animation
        const bool best = m_mazeBest <= 0 || m_mazeMs < m_mazeBest;
        if (best) {
            m_mazeBest = int(m_mazeMs);
            QSettings().setValue(QStringLiteral("games/mazeBest"), m_mazeBest);
        }
        emit beep(best ? 3 : 2, 1200);
        emit log(QStringLiteral("Spiel: Labyrinth geschafft in %1%2").arg(fmtTime(m_mazeMs), best ? QStringLiteral(" (Bestzeit)") : QString()));
    }
}

void MiniGames::paintMaze(QPainter &p, const QRect &r, const Colors &c, int unit)
{
    const int info = unit * 3 / 5;
    const QRect area = r.adjusted(0, 0, 0, -info);
    const double cell = qMin(area.width() / double(m_cols), area.height() / double(m_rows));
    m_board = QRectF(area.left() + (area.width() - cell * m_cols) / 2, area.top() + (area.height() - cell * m_rows) / 2,
                     cell * m_cols, cell * m_rows);
    // board, slightly lit from the side it is tilted to
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(m_board.adjusted(-cell / 6, -cell / 6, cell / 6, cell / 6), cell / 4, cell / 4);
    if (!m_tilt.isNull()) {
        QLinearGradient g(m_board.center() - QPointF(m_tilt.x(), m_tilt.y()) * cell * 4,
                          m_board.center() + QPointF(m_tilt.x(), m_tilt.y()) * cell * 4);
        QColor a = c.accent;
        a.setAlpha(0);
        QColor b = c.accent;
        b.setAlpha(int(40 * std::hypot(m_tilt.x(), m_tilt.y())));
        g.setColorAt(0, a);
        g.setColorAt(1, b);
        p.setBrush(g);
        p.drawRect(m_board);
    }
    auto at = [&](double x, double y) { return QPointF(m_board.left() + x * cell, m_board.top() + y * cell); };
    // goal hole
    const QPointF goal = at(m_cols - 0.5, m_rows - 0.5);
    p.setBrush(c.bg);
    p.setPen(QPen(c.accent, qMax(2.0, cell / 14)));
    p.drawEllipse(goal, cell * 0.34, cell * 0.34);
    // walls
    p.setPen(QPen(c.text, qMax(2.0, cell / 9), Qt::SolidLine, Qt::RoundCap));
    for (int y = 0; y < m_rows; ++y)
        for (int x = 0; x < m_cols; ++x) {
            const quint8 w = m_walls.value(y * m_cols + x);
            if (w & 1) p.drawLine(at(x, y), at(x + 1, y));
            if (w & 8) p.drawLine(at(x, y), at(x, y + 1));
            if (y == m_rows - 1 && (w & 4)) p.drawLine(at(x, y + 1), at(x + 1, y + 1));
            if (x == m_cols - 1 && (w & 2)) p.drawLine(at(x + 1, y), at(x + 1, y + 1));
        }
    // ball (shrinks into the hole when won)
    double br = cell * 0.27;
    if (m_won && m_shake.isValid()) br *= qMax(0.0, 1 - m_shake.elapsed() / 600.0);
    if (br > 0.5) {
        const QPointF bc = at(m_ball.x(), m_ball.y());
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 70));
        p.drawEllipse(bc + QPointF(br / 4, br / 3), br, br);
        QRadialGradient g(bc - QPointF(br / 3, br / 3), br * 1.4);
        g.setColorAt(0, QColor(255, 255, 255));
        g.setColorAt(0.35, c.accent.lighter(130));
        g.setColorAt(1, c.accent.darker(160));
        p.setBrush(g);
        p.drawEllipse(bc, br, br);
    }
    // joystick under the finger
    if (m_dragging) {
        const double range = qMax(30.0, m_board.height() / 5.0);
        QColor ring = c.text;
        ring.setAlpha(90);
        p.setPen(QPen(ring, 2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(m_dragStart), range, range);
        p.setPen(Qt::NoPen);
        p.setBrush(ring);
        p.drawEllipse(QPointF(m_dragStart) + m_tilt * range, range / 4, range / 4);
    }
    // line below: time / hint / result
    const QRect line(r.left(), r.bottom() - info + 1, r.width(), info);
    setPx(p, unit * 2 / 5, true);
    m_againBtn = QRect();
    if (m_won) {
        const QString t = QStringLiteral("Geschafft: %1").arg(fmtTime(m_mazeMs))
                          + (m_mazeBest == m_mazeMs ? QStringLiteral(" – Bestzeit!") : QStringLiteral("   (Bestzeit %1)").arg(fmtTime(m_mazeBest)));
        m_againBtn = QRect(line.right() - unit * 3, line.top() + info / 10, unit * 3, info * 4 / 5);
        p.setPen(c.text);
        p.drawText(line.adjusted(0, 0, -unit * 3, 0), Qt::AlignLeft | Qt::AlignVCenter, t);
        drawButton(p, m_againBtn, QStringLiteral("Neues Labyrinth"), c.accent, c.bg);
    } else {
        p.setPen(c.text);
        p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter, fmtTime(m_mazeMs));
        p.setPen(c.dim);
        setPx(p, unit * 7 / 20, false);
        p.drawText(line, Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("Finger halten und ziehen = Brett kippen"));
    }
}

// ---------------------------------------------------------------- safe

void MiniGames::newSafe()
{
    int prev = 0;
    for (int i = 0; i < 3; ++i) {
        int n;
        do n = rnd(kSafeNumbers);
        while (dialDist(n, prev) < 6);
        m_code[i] = prev = n;
    }
    // fixed combination for tests: SAILAUTO_SAFECODE=12,30,5
    const QStringList fixed = QString::fromLocal8Bit(qgetenv("SAILAUTO_SAFECODE")).split(QLatin1Char(','));
    if (fixed.size() == 3)
        for (int i = 0; i < 3; ++i) m_code[i] = qBound(0, fixed[i].toInt(), kSafeNumbers - 1);
    m_dial = 0;
    m_step = 0;
    m_open = false;
    m_turning = false;
    m_dir = 0;
    m_moved = 0;
    m_restChecked = true;
    m_turns = 0;
    m_safeMs = 0;
    m_shake.invalidate();
}

void MiniGames::turnDial(double numbers)
{
    if (numbers == 0) return;
    m_dial = std::fmod(m_dial - numbers + kSafeNumbers * 100, double(kSafeNumbers)); // right turn: numbers go down
    m_dir = numbers > 0 ? 1 : -1;
    m_moved += std::fabs(numbers);
    m_restChecked = false;
    m_restClock.start();
}

void MiniGames::checkRest()
{
    if (m_restChecked || !m_restClock.isValid() || m_restClock.elapsed() < 550) return;
    m_restChecked = true;
    const int want = (m_step % 2 == 0) ? 1 : -1;
    if (m_dir == want && dialDist(m_dial, m_code[m_step]) <= 0.5) {
        ++m_step;
        m_shake.start();
        m_moved = 0;
        if (m_step == 3) {
            m_open = true;
            const bool best = m_safeBest <= 0 || m_safeMs < m_safeBest;
            if (best) {
                m_safeBest = int(m_safeMs);
                QSettings().setValue(QStringLiteral("games/safeBest"), m_safeBest);
            }
            emit beep(3, 1200);
            emit log(QStringLiteral("Spiel: Tresor offen in %1%2").arg(fmtTime(m_safeMs), best ? QStringLiteral(" (Bestzeit)") : QString()));
        } else {
            emit beep(1, 1500);
        }
    } else if (m_moved >= 2) {
        ++m_turns; // stopped on a wrong number
        m_moved = 0;
    }
}

void MiniGames::paintSafe(QPainter &p, const QRect &r, const Colors &c, int unit)
{
    const int side = unit * 7 / 2;
    const QRect dialArea(r.left(), r.top(), r.width() - side - unit / 4, r.height());
    const QRect panel(r.right() - side + 1, r.top(), side, r.height());
    m_dialRadius = qMin(dialArea.width(), dialArea.height()) / 2.0 - unit / 5.0;
    m_dialCenter = QPointF(dialArea.center()) + QPointF(0, unit / 10.0);
    QPointF ctr = m_dialCenter;
    // short shake after a click
    if (m_shake.isValid() && m_shake.elapsed() < 300 && !m_open)
        ctr += QPointF(std::sin(m_shake.elapsed() / 18.0) * unit / 14.0, 0);
    const double R = m_dialRadius;

    // safe door: open = dark hole with a glow
    if (m_open) {
        const double t = qMin(1.0, m_shake.isValid() ? m_shake.elapsed() / 700.0 : 1.0);
        p.setPen(Qt::NoPen);
        p.setBrush(c.bg.darker(150));
        p.drawEllipse(ctr, R, R);
        QRadialGradient g(ctr, R);
        QColor gold(255, 200, 60);
        g.setColorAt(0, gold);
        gold.setAlpha(0);
        g.setColorAt(1, gold);
        p.setOpacity(t);
        p.setBrush(g);
        p.drawEllipse(ctr, R * 0.8, R * 0.8);
        p.setOpacity(1);
        p.setPen(c.text);
        setPx(p, unit * 3 / 5, true);
        p.drawText(QRectF(ctr.x() - R, ctr.y() - R / 3, 2 * R, R * 2 / 3), Qt::AlignCenter, QStringLiteral("Offen!"));
    } else {
        // proximity light (the click from the car speaker comes late): only when turning the right way
        const int want = (m_step % 2 == 0) ? 1 : -1;
        const double d = dialDist(m_dial, m_code[m_step]);
        double glow = (m_dir == want && d < 3.5) ? 1 - d / 3.5 : 0;
        // rim
        p.setPen(QPen(c.dim, qMax(2, unit / 12)));
        p.setBrush(c.panel);
        p.drawEllipse(ctr, R, R);
        // rotating face
        p.save();
        p.translate(ctr);
        p.rotate(-m_dial * 360.0 / kSafeNumbers);
        setPx(p, int(R / 7), true);
        for (int i = 0; i < kSafeNumbers; ++i) {
            const bool big = i % 5 == 0;
            p.setPen(QPen(big ? c.text : c.dim, big ? qMax(2.0, R / 60) : qMax(1.0, R / 110)));
            p.drawLine(QPointF(0, -R * 0.93), QPointF(0, -R * (big ? 0.80 : 0.86)));
            if (big) {
                p.drawText(QRectF(-R / 5, -R * 0.80, 2 * R / 5, R / 5), Qt::AlignCenter, QString::number(i));
            }
            p.rotate(360.0 / kSafeNumbers);
        }
        p.restore();
        // knob in the middle with a grip line
        p.setPen(Qt::NoPen);
        QRadialGradient kg(ctr - QPointF(R / 8, R / 8), R * 0.45);
        kg.setColorAt(0, c.panelPressed.lighter(140));
        kg.setColorAt(1, c.panelPressed.darker(130));
        p.setBrush(kg);
        p.drawEllipse(ctr, R * 0.42, R * 0.42);
        // light in the knob
        QColor led = c.accent;
        led.setAlphaF(0.15 + 0.85 * glow);
        p.setBrush(led);
        p.drawEllipse(ctr, R * 0.12, R * 0.12);
        // mark at the top
        QPainterPath mark;
        mark.moveTo(ctr + QPointF(0, -R * 0.94));
        mark.lineTo(ctr + QPointF(-R / 14, -R * 1.06));
        mark.lineTo(ctr + QPointF(R / 14, -R * 1.06));
        mark.closeSubpath();
        p.setBrush(c.accent);
        p.drawPath(mark);
    }

    // side panel: numbers found, direction, time
    p.setPen(Qt::NoPen);
    p.setBrush(c.panel);
    p.drawRoundedRect(panel, unit / 4.0, unit / 4.0);
    const int pad = unit / 4;
    int y = panel.top() + pad;
    setPx(p, unit * 7 / 20, false);
    p.setPen(c.dim);
    p.drawText(QRect(panel.left() + pad, y, panel.width() - 2 * pad, unit / 2), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("Kombination"));
    y += unit / 2 + pad / 2;
    const int bw = (panel.width() - 2 * pad - 2 * pad / 2) / 3;
    setPx(p, unit / 2, true);
    for (int i = 0; i < 3; ++i) {
        const QRect b(panel.left() + pad + i * (bw + pad / 2), y, bw, unit * 4 / 5);
        p.setPen(Qt::NoPen);
        p.setBrush(i < m_step ? c.accent : c.bg);
        p.drawRoundedRect(b, unit / 8.0, unit / 8.0);
        p.setPen(i < m_step ? c.bg : c.dim);
        p.drawText(b, Qt::AlignCenter, i < m_step ? QString::number(m_code[i]) : QStringLiteral("?"));
    }
    y += unit * 4 / 5 + pad;
    const QRect txt(panel.left() + pad, y, panel.width() - 2 * pad, unit * 2);
    p.setPen(c.text);
    setPx(p, unit * 2 / 5, true);
    m_safeAgain = QRect();
    if (m_open) {
        p.drawText(txt, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                   QStringLiteral("Zeit %1\n%2").arg(fmtTime(m_safeMs),
                                                     m_safeBest == m_safeMs ? QStringLiteral("Bestzeit!") : QStringLiteral("Bestzeit %1").arg(fmtTime(m_safeBest))));
        m_safeAgain = QRect(panel.left() + pad, panel.bottom() - pad - unit * 4 / 5, panel.width() - 2 * pad, unit * 4 / 5);
        setPx(p, unit * 2 / 5, true);
        drawButton(p, m_safeAgain, QStringLiteral("Neuer Tresor"), c.accent, c.bg);
    } else {
        const bool right = m_step % 2 == 0;
        QRect used;
        p.drawText(txt, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                   right ? QStringLiteral("Nach rechts drehen ↻") : QStringLiteral("Nach links drehen ↺"), &used);
        p.setPen(c.dim);
        setPx(p, unit * 7 / 20, false);
        p.drawText(QRect(txt.left(), used.bottom() + unit / 6, txt.width(), unit * 2), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                   QStringLiteral("Bei der richtigen Zahl kurz stehen bleiben: es klickt, das Licht leuchtet."));
        setPx(p, unit * 2 / 5, true);
        p.setPen(c.text);
        p.drawText(QRect(txt.left(), panel.bottom() - pad - unit / 2, txt.width(), unit / 2), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("%1   Zahl %2").arg(fmtTime(m_safeMs)).arg(int(std::round(m_dial)) % kSafeNumbers));
    }
}
