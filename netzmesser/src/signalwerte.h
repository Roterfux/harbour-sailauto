#pragma once

#include <QString>
#include <QVariantMap>

// What oFono reports about one radio cell, converted to dBm / dB, and what it means.
// Units: ofono include/cell-info.h and ofono-binder-plugin src/binder_netreg.c.
namespace Signal {

const int kNone = 1 << 30; // value not reported (no valid channel number either)

struct Cell {
    QString type;           // "gsm", "wcdma", "lte", "nr"
    bool registered = false;
    int dbm = kNone;        // RSRP (4G, 5G) or RSSI (2G, 3G)
    int rsrq = kNone;       // dB, 4G and 5G
    double snr = kNone;     // dB, 4G and 5G
    QString band;           // "B20 (800 MHz)", empty: unknown
    QString id;             // tells cells apart; never shown, stored or shared (gives the location away)
};

// Levels: 4 very good, 3 good, 2 medium, 1 weak, 0 very weak, -1 unknown
Cell fromOfono(const QString &type, bool registered, const QVariantMap &props);
int strengthLevel(const Cell &c);
int qualityLevel(const Cell &c); // the worse one of RSRQ and SNR
QString levelText(int level);
QString verdict(const Cell &c);  // one sentence: strength or interference?
QString techName(const QString &ofonoTech); // "lte" -> "4G"
QString lteBand(int earfcn);
QString nrBand(int nrarfcn);

} // namespace Signal
