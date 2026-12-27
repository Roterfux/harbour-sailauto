#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QString>
#include <QStringList>
#include <QVariantList>

class QNetworkAccessManager;
class QNetworkReply;
class QObject;

// Which outside servers SailAuto may talk to. Every service has a mode the
// user picks on the "Dienste" page; "Nur offline" turns all internet off.
#include <functional>
#include <QString>
class QObject;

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
// Overpass (speed cameras, rest areas, place signs): the servers to ask in this order. The main
// one is often overloaded (502/504), then the next takes over. An own address stands alone.
QStringList overpassServers(Kind k);
// How long to wait after a failure: 1, 2, 4, 8, 16 minutes (its operator asks for that)
int overpassPauseMs();
// Runs a query there; on a failure once on each further server. done() gets the elements,
// or an error text when no server had an answer.
void overpass(QNetworkAccessManager *net, Kind k, const QString &query, QObject *context,
              std::function<void(const QJsonArray &elements, const QString &error)> done);
// Error text for the log without the address (Qt puts the full URL with the
// query - search text, position, keys - into errorString() on HTTP errors)
QString errorText(QNetworkReply *r);

// A network manager that heals itself: after a time-out or a dropped
// connection, and whenever the phone changes network (WLAN at home -> mobile
// data in the car), its kept-open connections are thrown away. Without that,
// every request in the car hung on the dead WLAN connection until the time-out.
QNetworkAccessManager *newNet(QObject *parent);
// Requests since the last call and how many of them failed, per service (no addresses)
QString takeStats();
// Throw away the kept-open connections of all managers (network changed)
void networkChanged();
// After a time-out: what the network does right now (online state, name lookup, TCP connect to port 443
// of the host, in ms). The answer goes to the callback once; at most once per 4 minutes and host.
// Only public host names and times are reported, no names of networks.
void diagnose(const QString &host, QObject *context, std::function<void(const QString &)> report);

// Weak reception: one place for the rules. Every request goes through watch(); who can come back
// later asks mustWait() first.
enum Rank { Urgent, Normal, Picture }; // route, search | weather, cameras, limits | map tiles, covers
// The phone says so (2G), or a small answer lately took very long
bool weak();
void setSlowMobile(bool slow); // from the phone status
// Something more important is on its way (Picture on a weak network: also when others are)
bool mustWait(Rank rank);
// Gives up after ms without any progress (4 times that in total), keeps the ranks. On a weak
// network an urgent request stops the pictures being loaded; they carry "yielded" then.
QNetworkReply *watch(QNetworkReply *r, Rank rank, int ms);
bool yielded(const QNetworkReply *r);

// The pause after a failure
class Pause
{
public:
    void fail() { m_since.start(); }
    void ok() { m_since.invalidate(); }
    bool on(int ms) const { return m_since.isValid() && m_since.elapsed() < ms; }
private:
    QElapsedTimer m_since;
};

} // namespace Services
