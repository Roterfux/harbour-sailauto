// Contrast check of every look (WCAG): text on bg/panel >= 4.5, dim on panel >= 3, accent on panel >= 3.
// Build: g++ -std=c++11 -fPIC $(pkg-config --cflags --libs Qt5Gui) -Isrc/video tools/theme_contrast.cpp src/video/themes.cpp -o theme_contrast
#include "themes.h"
#include <cstdio>
int main()
{
    int bad = 0;
    const QColor amb[] = {QColor(), QColor("#e5b84d"), QColor("#202020"), QColor("#ffffff"), QColor("#0000ff")};
    for (int look = 0; look < Themes::LookCount; ++look)
        for (int dark = 0; dark < 2; ++dark)
            for (const QColor &a : amb) {
                const Palette p = Themes::palette(look, dark, a);
                struct { const char *n; double r, min; } t[] = {
                    {"text/bg", Themes::contrast(p.text, p.bg), 4.5}, {"text/panel", Themes::contrast(p.text, p.panel), 4.5},
                    {"text/pressed", Themes::contrast(p.text, p.panelPressed), 4.5}, {"dim/panel", Themes::contrast(p.dim, p.panel), 3.0},
                    {"accent/panel", Themes::contrast(p.accent, p.panel), 3.0}};
                for (auto &x : t)
                    if (x.r < x.min) { ++bad; std::printf("FAIL %s look %d dark %d amb %s: %.2f < %.1f\n", x.n, look, dark, qPrintable(a.name()), x.r, x.min); }
            }
    std::printf("%s (%d)\n", bad ? "FAILED" : "all looks readable", bad);
    return bad != 0;
}
