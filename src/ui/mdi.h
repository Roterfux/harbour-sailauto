// Icons for the car screen and the phone app: Material Design Icons paths
// (24x24), drawn with QSvgRenderer in any size and colour.
#pragma once

#include <QByteArray>
#include <QColor>
#include <QRectF>
#include <QString>

class QPainter;

QByteArray mdiPath(const QString &name); // empty if unknown
void drawMdiIcon(QPainter &p, const QRectF &r, const QString &name, const QColor &col);
