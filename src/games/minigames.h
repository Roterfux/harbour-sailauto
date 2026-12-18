// Two small games for the car screen, only while parked:
//  - Kugel-Labyrinth: drag the finger to tilt the maze, roll the ball to the hole.
//  - Tresor: turn the dial (finger in a circle, or the car's rotary knob) and
//    find the three numbers; the lock "clicks" when the dial rests on one.
// Slow on purpose: the car shows every touch 100-200 ms late.
#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QObject>
#include <QPointF>
#include <QRect>
#include <QVector>

class QPainter;

class MiniGames : public QObject
{
    Q_OBJECT
public:
    struct Colors { QColor bg, panel, panelPressed, text, dim, accent; };
    explicit MiniGames(QObject *parent = nullptr);

    enum Game { Menu, Maze, Safe };
    Game game() const { return m_game; }
    QString title() const;
    void back();                         // game -> menu
    void paint(QPainter &p, const QRect &r, const Colors &c, int unit); // unit: bar height
    void touch(int action, const QPoint &pt); // 0 press, 1 release, 2 move
    void rotary(int delta);              // car knob: one step = one number on the dial
    void setPaused(bool paused);

signals:
    void beep(int count, double hz);
    void log(const QString &line);

private:
    // ---- menu
    QRect m_menuMaze, m_menuSafe;
    // ---- maze
    void newMaze();
    void stepMaze(double dt);
    void paintMaze(QPainter &p, const QRect &r, const Colors &c, int unit);
    int m_cols = 13, m_rows = 7;
    QVector<quint8> m_walls;             // per cell: 1 north, 2 east, 4 south, 8 west
    QRectF m_board;                      // drawn board (screen)
    QPointF m_ball, m_vel;               // in cells
    QPointF m_tilt;                      // -1..1
    bool m_dragging = false;
    QPoint m_dragStart;
    QPointF m_tiltStart;
    bool m_won = false;
    QElapsedTimer m_frame;
    int m_mazeBest = 0;
    qint64 m_mazeMs = 0;
    QRect m_againBtn;
    // ---- safe
    void newSafe();
    void paintSafe(QPainter &p, const QRect &r, const Colors &c, int unit);
    void turnDial(double numbers);
    void checkRest();
    double m_dial = 0;                   // 0..40 (number under the mark)
    int m_code[3] = {0, 0, 0};
    int m_step = 0;                      // numbers found
    bool m_open = false;
    QPointF m_dialCenter;
    double m_dialRadius = 1;
    double m_lastAngle = 0;
    bool m_turning = false;
    QElapsedTimer m_restClock, m_shake;
    int m_dir = 0;                       // last turning direction: +1 right, -1 left
    bool m_restChecked = true;
    int m_safeBest = 0;
    qint64 m_safeMs = 0;
    int m_turns = 0;
    double m_moved = 0;                  // dial movement since the last rest
    QRect m_safeAgain;

    Game m_game = Menu;
    bool m_paused = false;
};
