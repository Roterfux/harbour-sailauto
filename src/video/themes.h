#pragma once
#include <QColor>
#include <QImage>
#include <QString>

// Looks for the car display. Each look has a day (light) and a night (dark) variant;
// when the display switches between them is decided elsewhere (ui/theme).
struct Palette { QColor bg, panel, panelPressed, text, dim, accent; };

namespace Themes {
enum Look { Standard = 0, VwBlue = 1, Sailfish = 2, Retro = 3, LookCount };
QString name(int look);
// ambience: the phone's highlight colour (invalid when unknown); Standard and Sailfish take it as accent
Palette palette(int look, bool dark, const QColor &ambience);
// The accent made readable on the panel (contrast 3:1): lightness is moved, hue stays
QColor readable(const QColor &c, const QColor &on, double minRatio = 3.0);
double contrast(const QColor &a, const QColor &b); // WCAG ratio 1..21
// Main colour of a station logo (saturated pixels), invalid when it has none
QColor logoColor(const QImage &img);
}
