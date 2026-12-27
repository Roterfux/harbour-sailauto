// Shared by the parts of CarScreen (carscreen*.cpp), not for other classes.
#pragma once

#include <QColor>
#include <QPainter>
#include <QRect>
#include <QString>

// One look for all pages: corner radius of cards, rows and buttons (tabs and "Zurück" are pills)
static const int kCorner = 14;

// Text never gets cut with "…": shrink the font (down to ~55 %), and wrap
// onto a second line when the rect is tall enough.
void drawFit(QPainter &p, const QRect &r, int flags, const QString &t);
// Material icon by name
void drawMdi(QPainter &p, const QRectF &r, const QString &name, const QColor &col);
