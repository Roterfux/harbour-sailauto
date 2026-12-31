// The own vehicle on the map and in the menu "Fahrzeug wählen": small 3D models
// drawn by the program itself, cars first, then spaceships.
#pragma once

#include <QString>
#include <QTransform>

class QPainter;

namespace Vehicles {
// What the real car does right now; the model answers to it
struct Motion {
    double accel = 0;  // m/s2, below 0 = slowing down
    double turn = 0;   // degrees/s, clockwise
    double speed = 0;  // m/s
    bool brake = false;
    int blink = 0;     // -1 left, 1 right
    double blinkT = 0; // seconds, for the rhythm
};
int count();
QString name(int kind);  // kind = value of the setting "map/marker"
int atPlace(int i);      // order in the menu, i = 0 .. count() - 1
// ground: plane of the road (x right, y towards the viewer) -> screen; the
// vehicle stands at (0, 0), scale 1 = 46 long, heading in degrees clockwise,
// t = seconds for lights and hovering (0 = still)
void draw(QPainter &p, int kind, const QTransform &ground, double scale, double heading, double t, bool night,
          const Motion &motion = Motion());
}
