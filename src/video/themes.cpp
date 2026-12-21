#include "themes.h"

#include <QtMath>

namespace Themes {

QString name(int look)
{
    switch (look) {
    case VwBlue: return QStringLiteral("VW Blau");
    case Sailfish: return QStringLiteral("Sailfish");
    case Retro: return QStringLiteral("Retro");
    default: return QStringLiteral("Standard");
    }
}

static double lin(double v) { return v <= 0.03928 ? v / 12.92 : qPow((v + 0.055) / 1.055, 2.4); }
static double luminance(const QColor &c) { return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF()); }

double contrast(const QColor &a, const QColor &b)
{
    const double la = luminance(a), lb = luminance(b);
    return (qMax(la, lb) + 0.05) / (qMin(la, lb) + 0.05);
}

QColor readable(const QColor &c, const QColor &on, double minRatio)
{
    if (!c.isValid()) return c;
    if (contrast(c, on) >= minRatio) return c;
    const bool lighten = luminance(on) < 0.4; // dark ground: lighter accent
    qreal h, s, l, a;
    c.getHslF(&h, &s, &l, &a);
    QColor out = c;
    for (int i = 0; i < 40 && contrast(out, on) < minRatio; ++i) {
        l = lighten ? qMin<qreal>(1.0, l + 0.03) : qMax<qreal>(0.0, l - 0.03);
        out = QColor::fromHslF(h < 0 ? 0 : h, s, l, a);
    }
    return out;
}

static QColor mix(const QColor &a, const QColor &b, double t)
{
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
                            a.blueF() + (b.blueF() - a.blueF()) * t);
}

Palette palette(int look, bool dark, const QColor &ambience)
{
    Palette p;
    switch (look) {
    case VwBlue:
        if (dark) p = {QColor(0, 0, 0), QColor(18, 24, 34), QColor(36, 52, 74), QColor(225, 232, 242), QColor(120, 134, 154), QColor(140, 200, 240)};
        else p = {QColor(232, 236, 241), QColor(255, 255, 255), QColor(200, 218, 236), QColor(20, 28, 40), QColor(96, 108, 124), QColor(0, 110, 200)};
        break;
    case Retro:
        if (dark) p = {QColor(24, 16, 10), QColor(44, 32, 22), QColor(74, 54, 36), QColor(240, 224, 196), QColor(160, 136, 104), QColor(255, 176, 40)};
        else p = {QColor(240, 228, 204), QColor(252, 244, 226), QColor(230, 208, 168), QColor(58, 40, 24), QColor(130, 108, 84), QColor(190, 90, 10)};
        break;
    default: // Standard and Sailfish: the old colours; Sailfish tints the ground with the ambience
        if (dark) p = {QColor(8, 10, 16), QColor(28, 32, 44), QColor(52, 60, 84), QColor(220, 224, 235), QColor(120, 128, 150), QColor(0, 170, 200)};
        else p = {QColor(236, 239, 244), QColor(255, 255, 255), QColor(204, 222, 236), QColor(24, 28, 38), QColor(100, 108, 126), QColor(0, 140, 185)};
        if (look == Sailfish && ambience.isValid()) {
            // tint only with the ambience's hue, never its brightness: a white ambience must not wash out the dark ground
            QColor t = ambience;
            qreal h, sa, l, al;
            t.getHslF(&h, &sa, &l, &al);
            const QColor tint = QColor::fromHslF(h < 0 ? 0 : h, sa, dark ? 0.35 : 0.65, 1.0);
            p.bg = mix(p.bg, tint, dark ? 0.10 : 0.08);
            p.panel = mix(p.panel, tint, dark ? 0.12 : 0.04);
            p.panelPressed = mix(p.panelPressed, tint, dark ? 0.22 : 0.25);
        }
        break;
    }
    if (ambience.isValid() && (look == Standard || look == Sailfish)) p.accent = ambience;
    p.accent = readable(p.accent, p.panel);
    return p;
}

QColor logoColor(const QImage &img)
{
    if (img.isNull()) return QColor();
    const QImage s = img.scaled(32, 32, Qt::KeepAspectRatio, Qt::FastTransformation).convertToFormat(QImage::Format_ARGB32);
    double r = 0, g = 0, b = 0, w = 0;
    for (int y = 0; y < s.height(); ++y)
        for (int x = 0; x < s.width(); ++x) {
            const QColor c = QColor::fromRgba(s.pixel(x, y));
            if (c.alpha() < 128) continue;
            const double sat = c.hsvSaturationF(), v = c.valueF();
            const double wt = sat * sat * v; // vivid pixels count, grey and white/black do not
            if (wt < 0.05) continue;
            r += c.redF() * wt; g += c.greenF() * wt; b += c.blueF() * wt; w += wt;
        }
    if (w < 1.0) return QColor(); // nearly grey logo
    return QColor::fromRgbF(r / w, g / w, b / w);
}

} // namespace Themes
