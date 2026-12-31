#include "vehicles.h"

#include <QColor>
#include <QPainter>
#include <QPolygonF>
#include <QVector>
#include <QtMath>
#include <algorithm>

// Model space: x right, y backwards (the front is at -y), z up; a car is about
// 46 long and 23 wide. A model is a list of solids. Drawn from the back to the
// front inside a layer; layer 1 stands on top of layer 0 (cabin on the body).
namespace {

struct V3 { double x, y, z; };
struct Face { QVector<V3> p; QColor c; };
struct Solid {
    QVector<Face> faces;
    V3 mid{0, 0, 0};
    int layer = 0;
    bool flat = false; // a sheet: visible from both sides
    bool glow = false; // a light: no shading, no edges, shines on the road
    bool beam = false; // a headlight: throws a cone ahead
    bool steer = false; // a front wheel
    bool spark = false; // a small light: no pool on the road
};

class Model
{
public:
    QVector<Solid> solids;
    double lift = 0;              // height above the road (hovering)
    bool hops = false;            // jumps, does not hover
    double thrust = 1;            // length of the flames
    V3 rear{8.8, 23.4, 4.6};      // brake lamps and indicators, right side
    V3 front{9.6, -22.8, 4.2};
    int lampLayer = 0;
    double shadowW = 13, shadowL = 24; // half width / length of the shadow

    // Eight corners: 0-3 below, 4-7 above, both front left, front right, rear right, rear left
    Solid &hull(const V3 (&v)[8], const QColor &c, int layer = 0, const QColor &top = QColor())
    {
        static const int side[6][4] = {{0, 1, 2, 3}, {0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}, {4, 5, 6, 7}};
        Solid s;
        s.layer = layer;
        for (int k = 0; k < 6; ++k) {
            Face f;
            f.c = k == 5 && top.isValid() ? top : c;
            for (int i : side[k]) f.p << v[i];
            s.faces << f;
        }
        return add(s);
    }
    // Box, the upper side may be smaller: half width w0/w1, from y f0..r0 below to f1..r1 above
    Solid &loft(double x, double w0, double f0, double r0, double z0, double w1, double f1, double r1, double z1,
                const QColor &c, int layer = 0, const QColor &top = QColor())
    {
        const V3 v[8] = {{x - w0, f0, z0}, {x + w0, f0, z0}, {x + w0, r0, z0}, {x - w0, r0, z0},
                         {x - w1, f1, z1}, {x + w1, f1, z1}, {x + w1, r1, z1}, {x - w1, r1, z1}};
        return hull(v, c, layer, top);
    }
    Solid &box(double x, double w, double y0, double y1, double z0, double z1, const QColor &c, int layer = 0)
    { return loft(x, w, y0, y1, z0, w, y0, y1, z1, c, layer); }
    Solid &light(double x, double w, double y0, double y1, double z0, double z1, const QColor &c, int layer = 0)
    { Solid &s = box(x, w, y0, y1, z0, z1, c, layer); s.glow = true; return s; }
    Solid &sheet(const QVector<V3> &pts, const QColor &c, int layer = 0)
    {
        Solid s;
        s.layer = layer;
        s.flat = true;
        s.faces << Face{pts, c};
        return add(s);
    }
    // Round, standing on the ground plane (saucer, dome): radius r0 below, r1 above
    Solid &disc(double x, double y, double r0, double r1, double z0, double z1, const QColor &c, int layer = 0, const QColor &top = QColor())
    {
        QVector<V3> a, b;
        const int n = 20;
        for (int i = 0; i < n; ++i) {
            const double w = 2 * M_PI * i / n;
            a << V3{x + r0 * std::cos(w), y + r0 * std::sin(w), z0};
            b << V3{x + r1 * std::cos(w), y + r1 * std::sin(w), z1};
        }
        return ring(a, b, c, layer, top);
    }
    // Round, lying along the driving direction (engine, body): radius r0 in front, r1 behind
    Solid &tube(double x, double z, double y0, double y1, double r0, double r1, const QColor &c, int layer = 0, const QColor &end = QColor())
    {
        QVector<V3> a, b;
        const int n = 10;
        for (int i = 0; i < n; ++i) {
            const double w = 2 * M_PI * i / n;
            a << V3{x + r0 * std::cos(w), y0, z + r0 * std::sin(w)};
            b << V3{x + r1 * std::cos(w), y1, z + r1 * std::sin(w)};
        }
        return ring(a, b, c, layer, end);
    }
    void wheels(double x, double front, double rear, double r = 3.2, double w = 1.6)
    {
        for (double y : {front, rear})
            for (double sx : {-1.0, 1.0}) box(sx * x, w, y - r, y + r, 0, r * 1.7, QColor(26, 27, 30)).steer = y == front;
    }
    void rearLights(double x, double y, double z, double w = 2.6)
    {
        for (double sx : {-1.0, 1.0}) light(sx * x, w, y, y + 0.4, z, z + 2.8, QColor(240, 45, 40));
    }
    void headLights(double x, double y, double z, double w = 2.2)
    {
        for (double sx : {-1.0, 1.0}) light(sx * x, w, y - 0.4, y, z, z + 2.2, QColor(255, 245, 205)).beam = true;
    }

private:
    Solid &ring(const QVector<V3> &a, const QVector<V3> &b, const QColor &c, int layer, const QColor &end)
    {
        Solid s;
        s.layer = layer;
        const int n = a.size();
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            s.faces << Face{{a[i], a[j], b[j], b[i]}, c};
        }
        s.faces << Face{a, c} << Face{b, end.isValid() ? end : c};
        return add(s);
    }
    Solid &add(Solid &s)
    {
        int n = 0;
        for (const Face &f : s.faces)
            for (const V3 &v : f.p) { s.mid.x += v.x; s.mid.y += v.y; s.mid.z += v.z; ++n; }
        s.mid.x /= n; s.mid.y /= n; s.mid.z /= n;
        solids << s;
        return solids.last();
    }
};

const QColor kGlass(42, 62, 88);

QColor alpha(QColor c, int a) { c.setAlpha(a); return c; }

// Brake lamps, indicators, turned front wheels, and the body leaning: cars dive
// when braking and lean out of the curve, whatever hovers banks into it.
void move(Model &m, const Vehicles::Motion &mo)
{
    for (double sx : {-1.0, 1.0}) {
        if (mo.brake) m.light(sx * m.rear.x, 3.4, m.rear.y, m.rear.y + 0.6, m.rear.z - 0.4, m.rear.z + 3.2, QColor(255, 36, 30), m.lampLayer);
        if (mo.blink != int(sx) || std::fmod(mo.blinkT, 0.75) >= 0.42) continue;
        for (const V3 &l : {m.rear, m.front})
            m.light(sx * (l.x + 2.6), 2.2, l.y - 0.5, l.y + 0.7, l.z, l.z + 3, QColor(255, 160, 20), m.lampLayer + 1);
    }
    const bool hovers = m.lift > 0 && !m.hops;
    const double side = mo.speed * qDegreesToRadians(mo.turn); // m/s2, to the right
    const double pitch = qBound(-0.13, -mo.accel * 0.035, 0.13);
    const double roll = hovers ? qBound(-0.3, -side * 0.09, 0.3) : qBound(-0.09, side * 0.025, 0.09);
    const double steer = mo.speed > 1 ? qBound(-28.0, mo.turn / mo.speed * 7, 28.0) : 0; // more than real, else nobody sees it
    const double cs = std::cos(qDegreesToRadians(steer)), sn = std::sin(qDegreesToRadians(steer));
    auto lean = [&](V3 &v) { v.z += (v.y * pitch + v.x * roll) * (hovers ? 1 : qBound(0.0, v.z / 6, 1.0)); }; // tyres stay on the road
    for (Solid &s : m.solids) {
        for (Face &f : s.faces)
            for (V3 &v : f.p) {
                if (s.steer) {
                    const double x = v.x - s.mid.x, y = v.y - s.mid.y;
                    v.x = s.mid.x + x * cs - y * sn;
                    v.y = s.mid.y + x * sn + y * cs;
                } else {
                    lean(v);
                }
            }
        if (!s.steer) lean(s.mid);
    }
}

void ownCar(Model &m)
{
    const QColor body(0, 140, 225);
    m.wheels(10.8, -14, 14);
    m.loft(0, 11.5, -23, 23, 1.5, 11, -22, 23, 8.5, body);
    m.loft(0, 9.4, -9, 17.5, 8.5, 7.8, -3.5, 13, 16.5, kGlass, 1, body.lighter(115));
    m.rearLights(8.6, 23, 4.6);
    m.headLights(8.4, -22.6, 4.2);
}

void timeMachine(Model &m, double t) // wedge of bare metal, vents behind, a trace of fire
{
    const QColor steel(186, 192, 200), dark(60, 64, 72), blue(70, 205, 255);
    const double f = (0.75 + 0.25 * std::sin(t * 23)) * m.thrust;
    for (double x : {-9.0, 9.0}) {
        Solid &s = m.sheet({{x - 1.8, 21, 0.2}, {x + 1.8, 21, 0.2}, {x + 1.2, 21 + 17 * f, 0.2}, {x - 1.2, 21 + 17 * f, 0.2}}, QColor(255, 120, 20, 210), -1);
        s.glow = true;
        Solid &s2 = m.sheet({{x - 0.9, 21, 0.3}, {x + 0.9, 21, 0.3}, {x, 21 + 11 * f, 0.3}}, QColor(255, 225, 90), -1);
        s2.glow = true;
    }
    m.wheels(10.8, -14, 14);
    m.hull({{-11.5, -23, 1.5}, {11.5, -23, 1.5}, {11.5, 23, 1.5}, {-11.5, 23, 1.5},
            {-10.5, -22, 4.2}, {10.5, -22, 4.2}, {11, 22, 9.5}, {-11, 22, 9.5}}, steel);
    for (double sx : {-1.0, 1.0}) m.light(sx * 11.7, 0.3, -17, 17, 3.6, 4.8, blue);
    m.loft(0, 9.6, -9, 13, 7, 6.8, 0, 9, 14, kGlass, 1, steel.lighter(108));
    for (double x : {-5.6, 5.6}) {
        m.loft(x, 3.4, 13, 22, 9, 2.8, 14, 23, 15, dark, 1);
        m.light(x, 2.2, 23, 23.5, 10.5, 13.5, blue, 1);
    }
    m.light(0, 10, 22.6, 23.2, 4.4, 6.2, QColor(240, 60, 45));
    m.headLights(7.4, -22.6, 2, 2.6);
}

void nightRacer(Model &m, double t) // black, long bonnet, two fins, a jet at the back
{
    const QColor black(38, 40, 48), edge(70, 74, 88);
    const double f = (0.8 + 0.2 * std::sin(t * 27)) * m.thrust;
    m.wheels(11, -15, 13, 3.8, 2);
    m.hull({{-8, -27, 2}, {8, -27, 2}, {11.5, 21, 2}, {-11.5, 21, 2},
            {-6, -26, 5.5}, {6, -26, 5.5}, {10.5, 20, 9.5}, {-10.5, 20, 9.5}}, black);
    m.loft(0, 6.6, -5, 12, 8, 4.4, 0, 8, 14, QColor(64, 78, 104), 1, black);
    for (double sx : {-1.0, 1.0}) // the fins, cut like a wing
        m.sheet({{sx * 9.6, 3, 8.5}, {sx * 11.6, 25, 18.5}, {sx * 10.8, 20.5, 13.5}, {sx * 11.2, 24, 11}, {sx * 10, 20, 8}}, edge, 1);
    m.tube(0, 6, 20, 24, 4.6, 4, QColor(92, 96, 108), 0, QColor(255, 170, 60));
    m.tube(0, 6, 24, 24 + 13 * f, 3.4, 0.4, QColor(255, 130, 30, 220)).glow = true;
    m.tube(0, 6, 24, 24 + 8 * f, 2, 0.3, QColor(255, 235, 130)).glow = true;
    m.light(0, 5, -27.3, -26.9, 3.2, 4.6, QColor(255, 226, 120)).beam = true;
    m.rearLights(8.8, 21, 5, 1.4);
    m.rear = {8.8, 21.4, 5};
    m.front = {7.2, -26.6, 3.4};
}

void talkingCar(Model &m, double t) // black coupé with a red light running to and fro
{
    const QColor black(30, 31, 36);
    m.wheels(10.8, -14, 14);
    m.hull({{-11, -24, 1.5}, {11, -24, 1.5}, {11.5, 23, 1.5}, {-11.5, 23, 1.5},
            {-10, -23, 5.6}, {10, -23, 5.6}, {11, 22, 9}, {-11, 22, 9}}, black);
    m.loft(0, 9.4, -5, 18, 7.8, 7, 2, 11, 14.5, QColor(58, 74, 100), 1, black.lighter(150));
    m.box(0, 10.4, 20.5, 23, 9, 10.6, black, 1);
    const double x = 5.6 * std::sin(t * 3.2);
    m.light(0, 8, -24.4, -23.9, 3, 4.8, QColor(70, 8, 10));
    m.light(x, 2.4, -24.9, -24.4, 3, 4.8, QColor(255, 50, 40));
    m.light(0, 10, 23, 23.4, 5, 7.6, QColor(150, 16, 18));
    m.light(-x, 2.4, 23.4, 23.8, 5, 7.6, QColor(255, 60, 48));
}

void ghostWagon(Model &m, double t) // long white estate, red fins, everything on the roof
{
    const QColor white(238, 238, 232), red(205, 35, 40);
    m.wheels(10.6, -17, 16);
    m.loft(0, 11.5, -28, 27, 1.5, 11, -27, 26, 9, white);
    for (double sx : {-1.0, 1.0}) {
        m.light(sx * 11.7, 0.25, -24, 24, 5.4, 6.8, red);
        m.sheet({{sx * 10.6, 9, 9}, {sx * 11.2, 27.5, 14.5}, {sx * 10.6, 26, 9}}, red, 1);
    }
    m.loft(0, 9.6, -12, 25, 9, 8.4, -6.5, 23, 16.5, kGlass, 1, white);
    m.box(0, 6.6, -2, 20, 16.5, 17.6, QColor(120, 124, 130), 2);
    m.tube(-3.6, 19.6, 0, 16, 2, 2, QColor(238, 196, 40), 3);
    m.box(3.2, 2.6, 5, 17, 17.6, 21.4, QColor(92, 98, 106), 3);
    const bool on = std::fmod(t, 0.7) < 0.35;
    m.disc(-5, -4, 1.7, 1.3, 16.5, 19.6, on ? QColor(80, 170, 255) : QColor(26, 74, 170), 3).glow = true;
    m.disc(5, -4, 1.7, 1.3, 16.5, 19.6, on ? QColor(26, 74, 170) : QColor(80, 170, 255), 3).glow = true;
    m.rearLights(9.2, 27, 4.8, 1.8);
    m.headLights(8.4, -27.6, 4.6);
    m.shadowL = 29;
    m.rear = {9.2, 27.4, 4.8};
    m.front = {9.8, -27.8, 4.6};
}

void kart(Model &m) // little racer: big wheels, driver with a red cap
{
    const QColor red(224, 40, 42), blue(40, 84, 200), skin(250, 200, 160);
    m.wheels(12, -13, 13, 4.6, 2.8);
    m.loft(0, 7, -20, 17, 2, 6, -18, 16, 6, red);
    m.loft(0, 9.6, -23, -18, 1.6, 8.4, -22, -18.5, 6, QColor(245, 245, 240));
    m.box(0, 5.6, 12, 16, 6, 14, QColor(60, 62, 70), 1);
    m.loft(0, 4.8, 3, 11, 6, 3.8, 4, 10.5, 13.5, blue, 1);
    m.box(0, 5.4, -4, -2.6, 9, 10.6, QColor(40, 42, 48), 1);
    m.disc(0, 7, 3.6, 4.2, 13.5, 16.4, skin, 2);
    m.disc(0, 7, 4.2, 3.6, 16.4, 18.6, skin, 2);
    m.disc(0, 7, 4.5, 3, 18.6, 21.6, red, 3);
    m.box(0, 3.2, 1, 4, 18.4, 19.3, red.darker(115), 3);
    for (double x : {-4.4, 4.4}) m.tube(x, 5, 16, 21, 1.4, 1.8, QColor(170, 174, 182), 0, QColor(50, 50, 55));
    m.headLights(5.6, -23, 3, 1.4);
    m.rearLights(4.6, 17, 3, 1.4);
    m.shadowL = 22;
    m.rear = {8.4, 17.4, 4};
    m.front = {8, -23, 3};
}

void freighter(Model &m, double t) // round freighter, two prongs, the cockpit on the side
{
    const QColor hull(196, 198, 200), dark(118, 122, 130);
    m.disc(0, 3, 15, 19, 0, 3.4, dark);
    for (double sx : {-1.0, 1.0}) m.loft(sx * 6, 4, -24, -8, 1.8, 3.4, -23, -8, 5, hull);
    m.disc(0, 3, 19, 12, 3.4, 7.4, hull, 1);
    m.disc(0, 3, 5.4, 4, 7.4, 9.4, dark, 2);
    m.box(0, 1.6, -13, -6, 5, 7.4, dark, 1);
    m.disc(-8, -5, 3.8, 3.4, 8, 9.4, QColor(226, 228, 230), 2);
    m.tube(19, 4.4, -13, 3, 1.6, 2.8, hull, 1, dark);
    m.tube(19, 4.4, -16, -13, 0.9, 1.6, kGlass, 1);
    const double f = 0.85 + 0.15 * std::sin(t * 9);
    m.hull({{-13, 16.4, 2.2}, {13, 16.4, 2.2}, {9, 22.4, 2.2}, {-9, 22.4, 2.2},
            {-13, 16.4, 5}, {13, 16.4, 5}, {9, 22.4, 5}, {-9, 22.4, 5}}, QColor::fromHsvF(0.55, 0.45 * f, 1), 1).glow = true;
    if (m.thrust > 1.05)
        m.sheet({{-9, 22.4, 3.6}, {9, 22.4, 3.6}, {6, 22.4 + 16 * (m.thrust - 1), 3.6}, {-6, 22.4 + 16 * (m.thrust - 1), 3.6}}, QColor(140, 215, 255, 190), 1).glow = true;
    for (int i = 0; i < 5; ++i) {
        const double a = 0.5 + i * 1.25;
        m.box(12.5 * std::cos(a), 1.4, 3 + 12.5 * std::sin(a) - 1.4, 3 + 12.5 * std::sin(a) + 1.4, 5.6, 7.2, i == 2 ? QColor(190, 70, 50) : dark, 2);
    }
    m.lift = 7;
    m.shadowW = 18;
    m.shadowL = 22;
    m.rear = {14.5, 17, 3};
    m.front = {8, -24, 2.4};
    m.lampLayer = 2;
}

void starFighter(Model &m, double t) // four wings in the shape of an X
{
    const QColor grey(214, 214, 208), red(200, 50, 45);
    m.hull({{-1.4, -31, 5}, {1.4, -31, 5}, {4.2, 15, 3.6}, {-4.2, 15, 3.6},
            {-1, -31, 7}, {1, -31, 7}, {3.6, 15, 10.4}, {-3.6, 15, 10.4}}, grey, 1);
    m.loft(0, 2.6, -7, 4, 8.6, 1.6, -4, 3, 12, kGlass, 2);
    m.disc(0, 7, 1.7, 1.2, 10, 12.4, QColor(60, 110, 210), 2);
    const double f = (0.75 + 0.25 * std::sin(t * 25)) * m.thrust;
    for (double sx : {-1.0, 1.0})
        for (double up : {-1.0, 1.0}) {
            const int layer = up > 0 ? 2 : 0;
            const double z = 7 + up, tip = 7 + up * 7;
            m.sheet({{sx * 3.4, 2, z}, {sx * 21, 6, tip}, {sx * 21, 13, tip}, {sx * 3.4, 15, z}}, grey.darker(up > 0 ? 100 : 125), layer);
            m.sheet({{sx * 13, 4.5, z + up * 3.6}, {sx * 16, 5.2, z + up * 4.6}, {sx * 16, 13.6, z + up * 4.6}, {sx * 13, 14, z + up * 3.6}}, red, layer);
            m.tube(sx * 21, tip, -12, 13, 0.6, 1, grey.darker(140), layer);
            m.tube(sx * 6, 7 + up * 2.6, 3, 17, 2.4, 2, grey.darker(118), layer, QColor(255, 130, 150));
            m.tube(sx * 6, 7 + up * 2.6, 17, 17 + 6 * f, 1.7, 0.3, QColor(255, 120, 160, 210), layer).glow = true;
        }
    m.lift = 9;
    m.shadowW = 17;
    m.shadowL = 26;
    m.rear = {21, 13.4, 13};
    m.front = {21, -11, 13};
    m.lampLayer = 3;
}

void explorer(Model &m, double t) // saucer in front, body below, two long engines
{
    const QColor hull(222, 226, 232), dark(150, 156, 168), red(245, 80, 55), blue(110, 190, 255);
    m.tube(0, 5, -6, 22, 3.6, 2, hull, 0, blue);
    m.disc(0, 5, 1, 1, 5, 6, hull); // joint below the neck
    m.tube(0, 5, -7.6, -6, 2.2, 3, QColor(230, 150, 70));
    m.hull({{-1.2, -8, 7}, {1.2, -8, 7}, {1.2, 3, 7}, {-1.2, 3, 7}, {-1.2, -14, 13}, {1.2, -14, 13}, {1.2, -4, 13}, {-1.2, -4, 13}}, dark, 1);
    for (double sx : {-1.0, 1.0}) {
        m.sheet({{sx * 1.6, 9, 7}, {sx * 9.6, 11, 15}, {sx * 9.6, 15.5, 15}, {sx * 1.6, 14.5, 7}}, dark, 1);
        m.tube(sx * 10, 16, 3, 28, 2.2, 1.7, hull, 2, blue);
        m.tube(sx * 10, 16, 1, 3, 1.4, 2.2, red.lighter(100 + int(12 * std::sin(t * 6))), 2).glow = true;
        m.light(sx * 7.9, 0.2, 6, 23, 15.4, 16.6, blue, 2);
        if (m.thrust > 1.05) m.tube(sx * 10, 16, 28, 28 + 14 * (m.thrust - 1), 1.5, 0.3, QColor(130, 205, 255, 200), 2).glow = true;
    }
    m.disc(0, -15, 10, 15, 12.4, 14, dark, 2);
    m.disc(0, -15, 15, 8, 14, 16, hull, 3);
    m.disc(0, -15, 4, 2.6, 16, 18.4, hull.lighter(106), 4);
    m.light(0, 0.8, -15.8, -14.2, 18.4, 18.9, blue, 5);
    m.lift = 6;
    m.shadowW = 14;
    m.shadowL = 27;
    m.rear = {10, 28.4, 14.6};
    m.front = {13.6, -15, 14};
    m.lampLayer = 4;
}

void saucer(Model &m, double t) // flying saucer with lamps going round and a beam
{
    const QColor metal(172, 184, 194);
    m.disc(0, 0, 11, 4.5, -13, 0, QColor(130, 255, 150, 90), -1).glow = true;
    m.disc(0, 0, 8, 19, 0, 4, metal.darker(130));
    m.disc(0, 0, 19, 9, 4, 8.4, metal, 1);
    const int run = int(t * 8);
    for (int i = 0; i < 10; ++i) {
        const double a = 2 * M_PI * i / 10;
        m.disc(16.4 * std::cos(a), 16.4 * std::sin(a), 1.7, 1.5, 4.8, 6.4, (i + run) % 3 ? QColor(255, 176, 50) : QColor(120, 255, 130), 2).glow = true;
    }
    m.disc(0, 0, 8.4, 6.8, 8.4, 12.4, QColor(140, 225, 235), 3);
    m.disc(0, 0, 6.8, 2.6, 12.4, 15.6, QColor(175, 240, 245), 4);
    m.lift = 13;
    m.shadowW = 17;
    m.shadowL = 17;
    m.rear = {13, 14, 3};
    m.front = {13, -14, 5.4};
    m.lampLayer = 2;
}

void desertGlider(Model &m, double t) // open glider over the sand, three engines
{
    const QColor body(206, 140, 92), dark(120, 78, 56);
    m.loft(0, 9, -22, 15, 1, 8, -20, 14, 5, body);
    m.loft(0, 10.4, -6, 15, 2, 9.4, -5, 14, 7, body.lighter(106));
    m.box(0, 7, -3, 8, 7, 7.6, dark, 1);
    m.loft(0, 7.4, -5, -4, 7, 6, -2.4, -1.6, 11.4, QColor(150, 205, 225, 170), 2);
    for (double x : {-3.4, 3.4}) m.loft(x, 2.4, 4, 8, 7.6, 2, 5.6, 8, 12, QColor(90, 62, 48), 2);
    const double f = (0.8 + 0.2 * std::sin(t * 21)) * m.thrust;
    auto engine = [&](double x, double z, int layer) {
        m.tube(x, z, 6, 22, 3, 2.4, body.darker(112), layer, QColor(255, 180, 90));
        m.tube(x, z, 4.6, 6, 2, 3, dark, layer);
        m.tube(x, z, 22, 22 + 5 * f, 1.8, 0.4, QColor(255, 170, 80, 190), layer).glow = true;
    };
    engine(-12.4, 6, 1);
    engine(12.4, 6, 1);
    engine(0, 12.4, 3);
    m.lift = 4;
    m.shadowL = 22;
    m.rear = {8.4, 15.4, 3};
    m.front = {8, -21.6, 2.4};
    m.lampLayer = 1;
}

void arrow(Model &m)
{
    const QColor c(0, 150, 230);
    // two wedges: the notch at the back makes it a pointer
    for (double sx : {-1.0, 1.0})
        m.hull({{0, -24, 0}, {0, -24, 0}, {sx * 16, 18, 0}, {0, 9, 0}, {0, -24, 5}, {0, -24, 5}, {sx * 16, 18, 5}, {0, 9, 5}}, c, 0, c.lighter(sx > 0 ? 112 : 126));
    m.shadowW = 14;
    m.shadowL = 20;
}

double part(double x) { return x - std::floor(x); }

// Sparks, stars or paper flying off behind: n pieces, each living life seconds
void trail(Model &m, double t, int n, double life, V3 from, V3 to, double spread, const QVector<QColor> &colors, bool glow, double size)
{
    for (int i = 0; i < n; ++i) {
        const double f = part(t / life + i * 0.618034 + 0.2), a = part(i * 0.414214) * 2 - 1, b = part(i * 0.732051) * 2 - 1;
        const double r = size * (glow ? 1 - 0.7 * f : 1), w = spread * (0.15 + f);
        const V3 at{from.x + (to.x - from.x) * f + a * w, from.y + (to.y - from.y) * f + b * w * 0.4, qMax(0.5, from.z + (to.z - from.z) * f + b * w * 0.5)};
        QColor c = colors[i % colors.size()];
        c.setAlpha(int(255 * (1 - f * f)));
        const double turn = glow ? 0 : t * 3 + i, dx = r * std::cos(turn), dy = r * std::sin(turn);
        Solid &s = m.sheet({{at.x - dx, at.y - dy, at.z - r * 0.6}, {at.x + dx, at.y + dy, at.z - r * 0.6}, {at.x + dx, at.y + dy, at.z + r * 0.6}, {at.x - dx, at.y - dy, at.z + r * 0.6}}, c, glow ? 0 : 4);
        s.glow = glow;
        s.spark = !glow || i % 6; // a few of them light the road
    }
}

void sleigh(Model &m, double t) // reindeer in front, the old man with his sack behind
{
    const QColor fur(150, 100, 62), dark(104, 68, 42), red(206, 32, 40), gold(255, 200, 70), white(246, 246, 250);
    auto deer = [&](double x, double y, double phase, bool first) {
        m.box(x, 1.9, y - 4, y + 4, 4.6, 8.4, fur, 1);
        m.box(x, 1.2, y - 6.4, y - 3.6, 7.6, 12, fur, 1);
        m.box(x, 1.4, y - 8.8, y - 5, 10.6, 13, fur.lighter(108), 1);
        m.light(x, first ? 1 : 0.5, y - 9.8, y - 8.8, 11, first ? 13 : 12, first ? QColor(255, 60, 50) : QColor(60, 40, 30), 1).spark = !first;
        m.box(x, 0.8, y + 4, y + 5, 7.4, 9.4, white, 1);
        for (double sx : {-1.0, 1.0}) {
            m.sheet({{x + sx * 0.6, y - 5.6, 13}, {x + sx * 3.8, y - 4.6, 18.4}, {x + sx * 2.2, y - 5, 15.6}, {x + sx * 3.6, y - 6.6, 16.4}, {x + sx * 1.4, y - 5.8, 13}}, QColor(214, 184, 140), 2);
            for (double fy : {-3.0, 3.0}) {
                const double swing = 2.4 * std::sin(t * 9 + phase + (fy > 0 ? 2.2 : 0) + sx * 0.5);
                m.hull({{x + sx * 1.4 - 0.5, y + fy + swing - 0.5, 0}, {x + sx * 1.4 + 0.5, y + fy + swing - 0.5, 0}, {x + sx * 1.4 + 0.5, y + fy + swing + 0.5, 0}, {x + sx * 1.4 - 0.5, y + fy + swing + 0.5, 0},
                        {x + sx * 1.4 - 0.6, y + fy - 0.6, 5}, {x + sx * 1.4 + 0.6, y + fy - 0.6, 5}, {x + sx * 1.4 + 0.6, y + fy + 0.6, 5}, {x + sx * 1.4 - 0.6, y + fy + 0.6, 5}}, dark);
            }
        }
    };
    deer(0, -29, 0.7, true);
    for (double x : {-4.6, 4.6}) deer(x, -13, x, false);
    for (double x : {-2.4, 2.4}) m.sheet({{x, -26, 8.6}, {x + 0.5, -26, 8.6}, {x + 0.5, 4, 9.4}, {x, 4, 9.4}}, gold.darker(130), 1);
    for (double sx : {-1.0, 1.0}) m.box(sx * 6, 0.6, 0, 25, 0, 1.1, gold); // runners
    m.hull({{-6, 3, 2.4}, {6, 3, 2.4}, {6.4, 23, 2.4}, {-6.4, 23, 2.4}, {-7, 1, 8}, {7, 1, 8}, {7.6, 24, 11}, {-7.6, 24, 11}}, red, 1);
    for (double sx : {-1.0, 1.0}) m.light(sx * 7.6, 0.3, 2, 23, 8, 9, gold, 1);
    m.disc(0, 9, 4.2, 3.2, 8, 14.6, red.lighter(112), 2);
    m.disc(0, 9, 4.4, 4.4, 8.6, 9.8, white, 2);
    m.disc(0, 8.4, 2.6, 2.6, 14.6, 18, QColor(250, 205, 170), 3);
    m.disc(0, 7.4, 2.8, 1.6, 13, 16.2, white, 3); // the beard
    m.disc(0, 8.8, 3, 3, 17.6, 18.8, white, 4);
    m.disc(0, 9.2, 2.6, 0.5, 18.8, 23, red, 5);
    m.disc(0, 9.6, 1, 0.8, 22.6, 24.2, white, 6);
    m.disc(0, 18, 5.6, 2.6, 9, 17.4, QColor(140, 96, 56), 2);
    m.box(-3.2, 1.7, 14.6, 17.8, 14, 18.4, QColor(50, 150, 80), 3);
    m.box(3, 1.6, 16, 19, 14.4, 18, QColor(60, 110, 220), 3);
    trail(m, t, 12, 1.4, {0, 24, 3}, {0, 40, -3}, 8, {gold, white}, true, 1.1);
    m.lift = 6;
    m.shadowW = 10;
    m.shadowL = 26;
    m.rear = {5.6, 24.6, 5};
    m.front = {7, 1, 6};
    m.lampLayer = 3;
}

void christkind(Model &m, double t) // golden curls, white gown, beating wings, a halo
{
    const QColor gown(252, 248, 236), gold(255, 208, 90), skin(252, 214, 182);
    // flying forward: the gown trails behind, the head is in front
    m.hull({{-3.4, -6, 5}, {3.4, -6, 5}, {8.4, 22, 2}, {-8.4, 22, 2}, {-2.8, -6, 11}, {2.8, -6, 11}, {6.4, 21, 7}, {-6.4, 21, 7}}, gown, 1);
    m.light(0, 7.4, 20.4, 22, 3, 5.6, gold, 1);
    m.box(0, 3.4, 1, 2.4, 10, 11.4, gold, 2);
    for (double sx : {-1.0, 1.0}) {
        m.hull({{sx * 2.6, -5, 7}, {sx * 3.8, -5, 7}, {sx * 3.8, -3, 7}, {sx * 2.6, -3, 7}, {sx * 4.4, -15, 10}, {sx * 5.6, -15, 10}, {sx * 5.6, -13, 10}, {sx * 4.4, -13, 10}}, gown.darker(106), 1);
        m.disc(sx * 5, -15.4, 1.2, 1, 9.4, 11.4, skin, 1);
        const double up = 13 + 6 * std::sin(t * 5);
        m.sheet({{sx * 1.6, -3, 11}, {sx * 11, -8, 11 + up * 0.8}, {sx * 21, -1, 9 + up}, {sx * 17, 7, 9 + up * 0.7}, {sx * 10, 9, 11 + up * 0.35}, {sx * 1.6, 6, 11}}, QColor(255, 255, 255, 235), 3);
        m.sheet({{sx * 1.8, -1, 11.4}, {sx * 10, -4, 11.4 + up * 0.75}, {sx * 15, 1, 9.6 + up * 0.8}, {sx * 9, 5, 11.4 + up * 0.35}}, QColor(255, 238, 190, 220), 3);
    }
    m.disc(0, -10, 3.6, 4, 9, 13, skin, 4);
    m.disc(0, -9.2, 4.8, 3.2, 12, 17, gold, 5);
    for (double sx : {-1.0, 1.0}) m.disc(sx * 3.8, -7.6, 1.9, 1.6, 9, 13.6, gold.darker(108), 5);
    for (int i = 0; i < 12; ++i) { // the halo
        const double a = i * M_PI / 6;
        Solid &s = m.disc(4.6 * std::cos(a), -9.4 + 4.6 * std::sin(a), 0.9, 0.9, 19.6, 20.6, QColor(255, 232, 120), 6);
        s.glow = true;
        s.spark = i % 4 != 0;
    }
    trail(m, t, 16, 1.6, {0, 22, 5}, {0, 42, 2}, 9, {gold, QColor(255, 255, 230)}, true, 1.2);
    m.lift = 9;
    m.shadowW = 11;
    m.shadowL = 18;
    m.rear = {5.8, 22.4, 3};
    m.front = {7.6, -14, 9};
    m.lampLayer = 6;
}

void rocket(Model &m, double t) // New Year's rocket on its stick, spraying sparks
{
    const QColor red(224, 40, 60), white(248, 248, 250), blue(40, 80, 200), gold(255, 205, 80);
    m.box(0, 0.7, -10, 34, 3.6, 5, QColor(196, 156, 104));
    for (int i = 0; i < 5; ++i) m.tube(0, 9, -16 + i * 6, -10 + i * 6, 5.4, 5.4, i % 2 ? white : red, 1, i == 4 ? QColor(80, 70, 70) : QColor());
    m.tube(0, 9, -29, -16, 0.4, 6.4, blue, 1, blue.darker(130));
    m.light(0, 1.2, -17, -16, 15, 16.4, gold, 2);
    for (double sx : {-1.0, 1.0}) m.sheet({{sx * 5, 4, 9}, {sx * 11, 14, 8}, {sx * 11, 18, 8}, {sx * 5, 14, 9}}, blue, 1);
    const double f = (0.8 + 0.2 * std::sin(t * 31)) * m.thrust;
    m.tube(0, 9, 14, 14 + 13 * f, 3.6, 0.4, QColor(255, 150, 40, 225), 1).glow = true;
    m.tube(0, 9, 14, 14 + 8 * f, 2.2, 0.3, QColor(255, 244, 170), 1).glow = true;
    trail(m, t, 54, 0.8, {0, 18, 9}, {0, 24 + 24 * m.thrust, 0}, 15, {gold, QColor(255, 150, 50), white, QColor(255, 90, 110), QColor(120, 200, 255)}, true, 1.3);
    m.lift = 8;
    m.shadowW = 8;
    m.shadowL = 24;
    m.rear = {8, 18.4, 7};
    m.front = {4.8, -18, 7};
    m.lampLayer = 3;
}

void bunny(Model &m, double t) // hops along with a basket of coloured eggs
{
    const QColor fur(196, 152, 108), light(236, 206, 170), white(250, 248, 244), rose(246, 170, 170);
    const double hop = std::fabs(std::sin(t * 5)), stretch = 5 * hop; // legs reach out in the air
    for (double sx : {-1.0, 1.0}) {
        m.box(sx * 5.4, 2.2, 5 + stretch, 15 + stretch, 0, 2.6, light); // hind feet
        m.box(sx * 3.2, 1.6, -13 - stretch, -7 - stretch, 0, 3, light);
        m.disc(sx * 5.6, 7, 3.6, 2.6, 1.6, 9, fur.darker(108));
    }
    m.tube(0, 7.4, -9, 4, 4.4, 7, fur);
    m.tube(0, 7.4, 4, 13, 7, 4.4, fur, 0, fur);
    m.disc(0, 14.4, 3, 2.4, 6, 10.4, white, 1);
    m.disc(0, -13, 4.6, 5.2, 9.4, 13.4, fur.lighter(104), 1);
    m.disc(0, -13, 5.2, 3, 13.4, 17.4, fur.lighter(104), 1);
    m.disc(0, -18, 1, 0.8, 12, 13.4, rose, 1);
    for (double sx : {-1.0, 1.0}) {
        const double back = 3 + 6 * hop;
        m.sheet({{sx * 1, -13, 16.4}, {sx * 4, -13, 16.4}, {sx * 5.6, -11 + back, 26}, {sx * 4, -10 + back, 30}, {sx * 1.8, -11 + back, 26}}, fur.lighter(112), 2);
        m.sheet({{sx * 1.8, -12.6, 17}, {sx * 3.4, -12.6, 17}, {sx * 4.6, -10.6 + back, 25.6}, {sx * 3.9, -9.6 + back, 28}, {sx * 2.6, -10.6 + back, 25.6}}, rose, 2);
    }
    m.disc(0, 4, 5.4, 6.8, 13.4, 18, QColor(170, 116, 62), 2); // the basket
    const QColor eggs[] = {QColor(255, 90, 120), QColor(80, 170, 255), QColor(255, 210, 70), QColor(110, 215, 120), QColor(190, 120, 250)};
    for (int i = 0; i < 5; ++i) {
        const double a = i * 2 * M_PI / 5 + 0.3;
        m.disc(3.4 * std::cos(a), 4 + 3.4 * std::sin(a), 2, 1, 17.6, 21.6, eggs[i], 3).glow = true;
    }
    m.lift = 9 * hop;
    for (int i = 0; i < 3; ++i) { // eggs left behind on the road
        const double f = part(t / 2.4 + i / 3.0 + 0.1);
        QColor c = eggs[(i * 2) % 5];
        c.setAlpha(int(255 * (1 - f * f * f)));
        m.disc((i - 1) * 7, 18 + 26 * f, 2, 1.2, -m.lift, 3.4 - m.lift, c, -1).glow = true;
    }
    m.hops = true;
    m.shadowW = 9;
    m.shadowL = 17;
    m.rear = {7.4, 14, 4};
    m.front = {6.6, -12, 5};
    m.lampLayer = 1;
}

void carnival(Model &m, double t) // a colourful float throwing confetti
{
    const QColor violet(140, 70, 205), gold(255, 205, 60), green(60, 190, 100), red(235, 60, 80), blue(60, 150, 245), pink(255, 120, 190);
    const QVector<QColor> all{red, gold, green, blue, pink, violet};
    m.wheels(10.8, -14, 14);
    m.loft(0, 11.5, -23, 23, 1.5, 11, -22, 23, 9, violet);
    for (double sx : {-1.0, 1.0})
        for (int i = 0; i < 6; ++i) {
            const double y = -18 + i * 7.2;
            m.sheet({{sx * 11.6, y, 9}, {sx * 11.6, y + 6.4, 9}, {sx * 11.7, y + 3.2, 3.6}}, all[i], 1); // bunting
        }
    m.loft(0, 9.4, -9, 17.5, 9, 7.8, -3.5, 13, 16, QColor(66, 84, 120), 1, gold);
    for (int i = 0; i < 4; ++i) m.disc(0, 4.5, 6.4 - i * 1.5, 4.9 - i * 1.5, 16 + i * 4, 20 + i * 4, all[i], 2 + i); // the hat
    m.disc(0, 4.5, 1.6, 1.2, 31.6, 34.6, pink, 6);
    const int run = int(t * 5);
    for (int i = 0; i < 6; ++i)
        for (double sx : {-1.0, 1.0}) {
            Solid &s = m.disc(sx * 9.8, -18 + i * 7.6, 1.2, 1, 9.2, 11, (i + run) % 2 ? all[(i + 1) % 6] : gold, 1);
            s.glow = true;
            s.spark = i % 2 == 0;
        }
    trail(m, t, 36, 2.0, {0, 8, 24}, {0, 44, 2}, 20, all, false, 1.5);
    m.rearLights(8.6, 23, 4.6);
    m.headLights(8.4, -22.6, 4.2);
}

const struct { int kind; const char *name; } kMenu[] = { // kind is what the settings keep: never renumber
    {0, "Mein Auto"}, {2, "Zeitmaschine"}, {3, "Nachtflitzer"}, {4, "Sprechendes Auto"}, {5, "Geisterkombi"}, {6, "Go-Kart"},
    {7, "Raumfrachter"}, {8, "Sternenjäger"}, {9, "Forschungsschiff"}, {10, "Untertasse"}, {11, "Wüstengleiter"},
    {12, "Rentierschlitten"}, {13, "Christkind"}, {14, "Silvesterrakete"}, {15, "Osterhase"}, {16, "Faschingswagen"}, {1, "Pfeil"}};
const int kCount = int(sizeof(kMenu) / sizeof(kMenu[0]));

} // namespace

int Vehicles::count() { return kCount; }

int Vehicles::atPlace(int i) { return kMenu[qBound(0, i, kCount - 1)].kind; }

QString Vehicles::name(int kind)
{
    for (const auto &e : kMenu)
        if (e.kind == kind) return QString::fromUtf8(e.name);
    return name(0);
}

void Vehicles::draw(QPainter &p, int kind, const QTransform &ground, double scale, double heading, double t, bool night, const Motion &motion)
{
    Model m;
    m.thrust = qBound(0.5, 1 + motion.accel * 0.35, 1.9);
    switch (kind) {
    case 1: arrow(m); break;
    case 2: timeMachine(m, t); break;
    case 3: nightRacer(m, t); break;
    case 4: talkingCar(m, t); break;
    case 5: ghostWagon(m, t); break;
    case 6: kart(m); break;
    case 7: freighter(m, t); break;
    case 8: starFighter(m, t); break;
    case 9: explorer(m, t); break;
    case 10: saucer(m, t); break;
    case 11: desertGlider(m, t); break;
    case 12: sleigh(m, t); break;
    case 13: christkind(m, t); break;
    case 14: rocket(m, t); break;
    case 15: bunny(m, t); break;
    case 16: carnival(m, t); break;
    default: ownCar(m); break;
    }
    if (kind != 1) move(m, motion);
    if (m.lift > 0 && !m.hops) m.lift += 0.9 * std::sin(t * 2.1); // it hovers

    // The footprint goes through the perspective of the road, heights rise
    // straight up on the screen, scaled like the ground at that spot.
    const QPointF o = ground.map(QPointF(0, 0));
    const double k = QLineF(o, ground.map(QPointF(1, 0))).length();
    const double flat = k > 0 ? QLineF(o, ground.map(QPointF(0, 1))).length() / k : 1; // how flat we look at the road
    const double ch = std::cos(qDegreesToRadians(heading)), sh = std::sin(qDegreesToRadians(heading));
    auto turned = [&](const V3 &v) { return V3{v.x * ch - v.y * sh, v.x * sh + v.y * ch, v.z}; };
    auto P = [&](const V3 &v) { // v already turned
        const QPointF q = ground.map(QPointF(v.x * scale, v.y * scale));
        return QPointF(q.x(), q.y() - v.z * scale * k);
    };
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, m.lift > 0 ? (night ? 90 : 55) : (night ? 130 : 80)));
    QPolygonF shadow;
    for (int i = 0; i < 24; ++i) { // rounded rectangle
        const double a = 2 * M_PI * i / 24, c = std::cos(a), s = std::sin(a);
        shadow << P(turned(V3{m.shadowW * (c < 0 ? -1 : 1) * std::pow(qAbs(c), 0.45), m.shadowL * (s < 0 ? -1 : 1) * std::pow(qAbs(s), 0.45), 0}));
    }
    p.drawPolygon(shadow);

    // Lights shimmer on the road: a soft pool under each of them, a cone in
    // front of the headlights. By day only a hint.
    auto pool = [&](const QPointF &at, double r, QColor c, int strength) { // r in model units, flat on the road
        QRadialGradient g(QPointF(0, 0), 1);
        g.setColorAt(0, alpha(c, strength));
        g.setColorAt(0.45, alpha(c, strength * 2 / 5));
        g.setColorAt(1, alpha(c, 0));
        p.save();
        p.translate(at);
        p.scale(r * scale * k, r * scale * k * flat);
        p.setBrush(g);
        p.drawEllipse(QPointF(0, 0), 1, 1);
        p.restore();
    };
    p.setPen(Qt::NoPen);
    for (const Solid &s : m.solids) {
        if (!s.glow || s.spark || s.faces.first().c.value() < 140) continue; // a lamp that is off
        const QColor c = s.faces.first().c;
        double wide = 0; // a wide lamp lights more road
        for (const Face &f : s.faces)
            for (const V3 &x : f.p) wide = qMax(wide, qMax(qAbs(x.x - s.mid.x), qAbs(x.y - s.mid.y)));
        pool(P(turned(V3{s.mid.x * 1.15, s.mid.y * 1.15, 0})), 14 + wide * 0.6, c, night ? 100 : 60);
        if (!s.beam) continue;
        const QPointF from = P(turned(V3{s.mid.x, s.mid.y, 0})), to = P(turned(V3{s.mid.x, s.mid.y - 44, 0}));
        QLinearGradient g(from, to);
        g.setColorAt(0, alpha(c, night ? 95 : 70));
        g.setColorAt(1, alpha(c, 0));
        p.setBrush(g);
        p.drawPolygon(QPolygonF(QVector<QPointF>{P(turned(V3{s.mid.x - 2.5, s.mid.y, 0})), P(turned(V3{s.mid.x - 10, s.mid.y - 44, 0})),
                                                 P(turned(V3{s.mid.x + 10, s.mid.y - 44, 0})), P(turned(V3{s.mid.x + 2.5, s.mid.y, 0}))}));
    }

    QVector<QPair<double, const Solid *>> order;
    for (const Solid &s : m.solids) {
        const V3 c = turned(s.mid);
        order.append(qMakePair(s.layer * 1000.0 + c.y + c.z * flat, &s));
    }
    std::stable_sort(order.begin(), order.end(), [](const QPair<double, const Solid *> &a, const QPair<double, const Solid *> &b) { return a.first < b.first; });
    for (const auto &e : order) {
        const Solid &s = *e.second;
        const V3 mid = turned(s.mid);
        if (s.glow && s.faces.first().c.value() >= 140) { // halo; whatever stands in front covers it
            p.setPen(Qt::NoPen);
            QPointF at = P(V3{mid.x, mid.y, mid.z + m.lift});
            const double r = (s.spark ? 2.6 : 6) * scale * k;
            QRadialGradient g(at, r);
            g.setColorAt(0, alpha(s.faces.first().c, night ? 120 : 70));
            g.setColorAt(1, alpha(s.faces.first().c, 0));
            p.setBrush(g);
            p.drawEllipse(at, r, r);
        }
        for (const Face &f : s.faces) {
            QVector<V3> v;
            V3 fm{0, 0, 0};
            for (const V3 &x : f.p) {
                v << turned(x);
                fm.x += v.last().x / f.p.size(); fm.y += v.last().y / f.p.size(); fm.z += v.last().z / f.p.size();
            }
            // normal by Newell: works with corners that fall together (arrow tip)
            V3 n{0, 0, 0};
            for (int i = 0; i < v.size(); ++i) {
                const V3 &a = v[i], &b = v[(i + 1) % v.size()];
                n.x += (a.y - b.y) * (a.z + b.z);
                n.y += (a.z - b.z) * (a.x + b.x);
                n.z += (a.x - b.x) * (a.y + b.y);
            }
            const double len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (len < 1e-6) continue;
            n.x /= len; n.y /= len; n.z /= len;
            const double toEye = n.y + n.z * flat;
            const double out = s.flat ? toEye : n.x * (fm.x - mid.x) + n.y * (fm.y - mid.y) + n.z * (fm.z - mid.z);
            const double sign = out < 0 ? -1 : 1;
            if (!s.flat && sign * toEye <= 0) continue; // looks away from us
            QPolygonF poly;
            for (V3 q : v) { q.z += m.lift; poly << P(q); }
            QColor c = f.c;
            if (!s.glow) {
                const double lit = 0.58 + 0.5 * qMax(0.0, sign * (-0.35 * n.x + 0.3 * n.y + 0.88 * n.z));
                c = QColor(qMin(255, int(c.red() * lit)), qMin(255, int(c.green() * lit)), qMin(255, int(c.blue() * lit)), c.alpha());
                p.setPen(QPen(c.lightness() < 70 ? (night ? QColor(120, 130, 156, 220) : QColor(84, 88, 100, 200)) : alpha(c.lighter(128), 200), 0.8));
            } else {
                p.setPen(Qt::NoPen);
            }
            p.setBrush(c);
            p.drawPolygon(poly);
        }
    }
    p.restore();
}
