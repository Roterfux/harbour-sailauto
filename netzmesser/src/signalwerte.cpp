#include "signalwerte.h"

#include <climits>
#include <cstdlib>

namespace Signal {
namespace {

int intOf(const QVariantMap &p, const char *key)
{
    const QVariant v = p.value(QLatin1String(key));
    bool ok = false;
    const int i = v.toInt(&ok);
    return ok && i != INT_MAX ? i : kNone;
}

// RSRP and RSRQ come multiplied by -1; some modems send them with the sign already right
int negative(int v, int lowest)
{
    if (v == kNone) return kNone;
    const int n = -std::abs(v);
    return n >= lowest && n != 0 ? n : kNone;
}

int level(double v, double veryGood, double good, double medium, double weak)
{
    if (v == kNone) return -1;
    return v >= veryGood ? 4 : v >= good ? 3 : v >= medium ? 2 : v >= weak ? 1 : 0;
}

} // namespace

QString lteBand(int n)
{
    // 3GPP TS 36.101 table 5.7.3-1, downlink EARFCN: the bands used in Europe and a few more
    static const struct { int from, to; const char *name; } kBands[] = {
        {0, 599, "B1 (2100 MHz)"},        {600, 1199, "B2 (1900 MHz)"},     {1200, 1949, "B3 (1800 MHz)"},
        {1950, 2399, "B4 (1700 MHz)"},    {2400, 2649, "B5 (850 MHz)"},     {2750, 3449, "B7 (2600 MHz)"},
        {3450, 3799, "B8 (900 MHz)"},     {6150, 6449, "B20 (800 MHz)"},    {9210, 9659, "B28 (700 MHz)"},
        {9920, 10359, "B32 (1500 MHz)"},  {37750, 38249, "B38 (2600 MHz)"}, {38250, 38649, "B39 (1900 MHz)"},
        {38650, 39649, "B40 (2300 MHz)"}, {39650, 41589, "B41 (2500 MHz)"}};
    for (const auto &b : kBands)
        if (n >= b.from && n <= b.to) return QString::fromLatin1(b.name);
    return QString();
}

QString nrBand(int n)
{
    if (n <= 0 || n == kNone || n > 3279165) return QString();
    // 3GPP TS 38.104 table 5.4.2.1-1: ARFCN -> frequency. Bands overlap, so only the usual one is named.
    const double mhz = n < 600000 ? n * 0.005 : n < 2016667 ? 3000 + (n - 600000) * 0.015 : 24250.08 + (n - 2016667) * 0.06;
    static const struct { double from, to; const char *name; } kBands[] = {
        {758, 803, "n28 (700 MHz)"},    {925, 960, "n8 (900 MHz)"},     {1805, 1880, "n3 (1800 MHz)"},
        {2110, 2170, "n1 (2100 MHz)"},  {2620, 2690, "n7 (2600 MHz)"},  {3300, 3800, "n78 (3500 MHz)"},
        {3800, 4200, "n77 (3900 MHz)"}};
    for (const auto &b : kBands)
        if (mhz >= b.from && mhz <= b.to) return QString::fromLatin1(b.name);
    return QString::number(qRound(mhz)) + QStringLiteral(" MHz");
}

Cell fromOfono(const QString &type, bool registered, const QVariantMap &p)
{
    Cell c;
    c.type = type;
    c.registered = registered;
    QStringList id{type};
    if (type == QLatin1String("lte")) {
        c.dbm = negative(intOf(p, "rsrp"), -140);
        c.rsrq = negative(intOf(p, "rsrq"), -34);
        const int snr = intOf(p, "rssnr"); // 0.1 dB
        if (snr >= -200 && snr <= 300) c.snr = snr / 10.0;
        const int earfcn = intOf(p, "earfcn");
        c.band = lteBand(earfcn);
        id << QString::number(earfcn) << QString::number(intOf(p, "pci")) << p.value(QStringLiteral("ci")).toString();
    } else if (type == QLatin1String("nr")) {
        c.dbm = negative(intOf(p, "ssRsrp"), -140);
        c.rsrq = negative(intOf(p, "ssRsrq"), -43);
        const int snr = intOf(p, "ssSinr"); // dB
        if (snr >= -23 && snr <= 40) c.snr = snr;
        const int arfcn = intOf(p, "nrarfcn");
        c.band = nrBand(arfcn);
        id << QString::number(arfcn) << QString::number(intOf(p, "pci")) << p.value(QStringLiteral("nci")).toString();
    } else {
        const int asu = intOf(p, "signalStrength"); // TS 27.007: 0..31, 99 unknown
        if (asu >= 0 && asu <= 31) c.dbm = -113 + 2 * asu;
        id << QString::number(intOf(p, "arfcn")) << QString::number(intOf(p, "uarfcn"))
           << QString::number(intOf(p, "bsic")) << QString::number(intOf(p, "psc")) << QString::number(intOf(p, "cid"));
    }
    c.id = id.join(QLatin1Char('/'));
    return c;
}

int strengthLevel(const Cell &c)
{
    // 4G as in Sailfish's own scale (binder_rsrp_map): -85 dBm is 100 %, -115 dBm is 1 %
    if (c.type == QLatin1String("lte")) return level(c.dbm, -85, -95, -105, -115);
    if (c.type == QLatin1String("nr")) return level(c.dbm, -85, -100, -110, -120);
    return level(c.dbm, -70, -85, -95, -105);
}

int qualityLevel(const Cell &c)
{
    const bool nr = c.type == QLatin1String("nr");
    const int q = nr ? level(c.rsrq, -10, -13, -17, -20) : level(c.rsrq, -12, -14, -17, -19);
    const int s = nr ? level(c.snr, 20, 10, 3, -3) : level(c.snr, 13, 5, 1, -3);
    return q < 0 ? s : s < 0 ? q : qMin(q, s);
}

QString levelText(int l)
{
    switch (l) {
    case 4: return QStringLiteral("sehr gut");
    case 3: return QStringLiteral("gut");
    case 2: return QStringLiteral("mittel");
    case 1: return QStringLiteral("schwach");
    case 0: return QStringLiteral("sehr schwach");
    default: return QStringLiteral("unbekannt");
    }
}

QString verdict(const Cell &c)
{
    const int s = strengthLevel(c), q = qualityLevel(c);
    if (s < 0) return QStringLiteral("Das Modem meldet gerade keine Signalstärke.");
    if (s <= 1 && (q < 0 || q >= 2)) return QStringLiteral("Schwaches Signal, aber sauber. Näher ans Fenster oder nach draußen hilft.");
    if (s <= 1) return QStringLiteral("Schwaches und gestörtes Signal.");
    if (q >= 0 && q <= 1) return QStringLiteral("Das Signal ist stark genug, aber gestört, oder die Zelle ist stark ausgelastet. "
                                               "Sailfish zeigt dann trotzdem wenig Balken.");
    return QStringLiteral("Der Empfang ist in Ordnung.");
}

QString techName(const QString &t)
{
    if (t == QLatin1String("nr")) return QStringLiteral("5G");
    if (t == QLatin1String("lte")) return QStringLiteral("4G");
    if (t == QLatin1String("umts") || t == QLatin1String("hspa") || t == QLatin1String("wcdma")) return QStringLiteral("3G");
    if (t == QLatin1String("gsm") || t == QLatin1String("edge") || t == QLatin1String("gprs")) return QStringLiteral("2G");
    return t.toUpper();
}

} // namespace Signal
