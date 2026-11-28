// image://mdi/<name> for QML: the icon in white, HighlightImage colours it.
#pragma once

#include <QPainter>
#include <QQuickImageProvider>

#include "mdi.h"

class MdiImageProvider : public QQuickImageProvider
{
public:
    MdiImageProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &requested) override
    {
        const QSize s(requested.width() > 0 ? requested.width() : 64, requested.height() > 0 ? requested.height() : 64);
        QImage img(s, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        drawMdiIcon(p, QRectF(0, 0, s.width(), s.height()), id.section(QLatin1Char('?'), 0, 0), Qt::white);
        p.end();
        if (size) *size = s;
        return img;
    }
};
