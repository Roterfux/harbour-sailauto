#pragma once

#include <QString>
#include <QVariantList>

class QNetworkReply;

// Which outside servers SailAuto may talk to. Every service has a mode the
// user picks on the "Dienste" page; "Nur offline" turns all internet off.
namespace Services {

enum Kind { Routing, Search, Places, Map, Labels, Weather, Radio, Traffic, Fuel, Terrain, Warnings, Video, SpeedCams, RestAreas, Covers, RadioNow, Count };
enum Mode { Auto = 0, Offline = 1, Online = 2, Custom = 3, Off = 4 };

QString key(Kind k);            // settings key part, e.g. "routing"
QString title(Kind k);          // German name for the page
bool hasOffline(Kind k);        // OSM Scout Server can do it
QString defaultOnline(Kind k);  // built-in internet server
QString defaultOffline(Kind k); // OSM Scout Server address (empty: none)

Mode mode(Kind k);              // as set, "Nur offline" applied
bool offlineOnly();
bool allowOffline(Kind k);      // ask OSM Scout Server
bool allowOnline(Kind k);       // ask the internet (or the own address)
bool enabled(Kind k);           // not switched off
// Internet address: own address in Custom mode, else env override, else built in.
QString onlineUrl(Kind k, const char *envVar = nullptr);
QString offlineUrl(Kind k, const char *envVar = nullptr);

// For the page: one map per service (key, title, mode, url, hasOffline, defaultOnline)
QVariantList describe();
// Probe address for "Testen"
QString probeUrl(Kind k);
// Error text for the log without the address (Qt puts the full URL with the
// query - search text, position, keys - into errorString() on HTTP errors)
QString errorText(QNetworkReply *r);

} // namespace Services
