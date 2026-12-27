// Weather for the car screen from Open-Meteo (free, no key). Position: the
// car's GPS (or the parked position), rounded to 0.1° (~10 km) before it
// leaves the phone. Refreshed every 15 min or after ~8 km.
//
// Extras for the weather app: rain in 15-minute steps, 24 hours, 7 days with
// three weather models compared, air quality, official warnings (GeoSphere
// Austria) and the weather along the running route at the time you get there.
#pragma once

#include <QDate>
#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTime>
#include <QTimer>
#include <QVector>
#include <functional>

class QNetworkAccessManager;

// "heute 14:00", "morgen 06:00", "Mi 18:00" (German, whatever the phone's language)
QString weatherWhen(const QDateTime &t);

struct WeatherWarning {
    int id = 0;
    int type = 0;      // 1 Sturm, 2 Regen, 3 Schnee, 4 Glatteis, 5 Gewitter, 6 Hitze, 7 Kälte
    int level = 0;     // 1 gelb, 2 orange, 3 rot
    QDateTime start, end;
    QString text, impacts, advice;
    QString title() const;      // "Glatteis, orange"
    bool activeAt(const QDateTime &t) const { return t >= start && t < end; }
};

struct WeatherData {
    bool valid = false;
    double temp = 0;
    int code = 0;      // WMO weather code
    bool day = true;
    // Now
    double feels = -999, humidity = -1, dew = -999, wind = -1, gusts = -1, windDir = -1;
    double pressure = -1, pressureTrend = 0; // hPa, change over the last 3 hours
    double visibility = -1;                  // metres
    double uv = -1, aqi = -1;                // UV index, European AQI
    QTime sunrise, sunset;
    QString road, roadNote;                  // own estimate: "Trocken" / "Nass" / "Glätte möglich"
    // Rain in the next 2 hours (mm per 15 min, 8 values) and the time of the first
    QVector<double> rain15;
    QTime rain15Start;
    struct Hour { int hour; double temp; int code; double feels = 0; int prob = 0; double rain = 0; bool day = true; };
    QVector<Hour> hours;    // next 6 hours (home cards, small views)
    QVector<Hour> hours24;  // next 24 hours (weather app)
    struct Day { QDate date; int code; double max, min; int prob = 0; int agree = -1; }; // agree: 0 gut, 1 mittel, 2 uneinig
    QVector<Day> days;    // today + 6
    QStringList models;   // models compared for "agree"
    QVector<WeatherWarning> warnings; // active or coming, most severe first
    bool warningsKnown = false;       // the warning service answered for this place
    QString place;        // name of the place (reverse geocoding)
    QDateTime fetched;
    QString rainSentence() const;     // "Regen ab ca. 14:50" / "Kein Regen in den nächsten 2 Stunden"
};

// Weather along the route at the time you will be there
struct RouteWeather {
    bool valid = false;
    struct Point {
        double lat = 0, lon = 0, km = 0;
        QDateTime eta;
        double temp = 0, rain = 0, wind = 0;
        int code = 0;
        bool day = true;
        QString place;
        WeatherWarning warning; // level 0: none
    };
    QVector<Point> points;  // first: now, last: destination
    QString hint;           // the one thing worth knowing
    int hintLevel = 0;      // 0 fine, 1 note, 2 warning
};

class WeatherClient : public QObject
{
    Q_OBJECT
public:
    explicit WeatherClient(QObject *parent = nullptr);
    void setPosition(double lat, double lon);
    const WeatherData &data() const { return m_data; }
    const RouteWeather &route() const { return m_route; }
    static QString describe(int code);   // German text for a WMO code

    // Route points: (lat, lon, km ahead, seconds ahead)
    struct RouteSample { double lat, lon, km, secs; };
    void setRoute(const QVector<RouteSample> &pts, const QString &destTitle);
    void clearRoute();

signals:
    void changed();
    void routeChanged();
    void newWarning(const WeatherWarning &w); // not seen before (for a banner)
    void log(const QString &line);

private:
    void fetch();
    bool parse(const QByteArray &json, const QDateTime &when);
    void saveLast(const QByteArray &json, double lat, double lon);
    void loadLast();
    bool m_lastRead = false;
    void fetchModels(double lat, double lon);
    void fetchAir(double lat, double lon);
    void fetchWarnings();
    void fetchRoute();
    void reverseName(double lat, double lon, std::function<void(const QString &)> done);
    void warningsFor(double lat, double lon, std::function<void(bool known, const QVector<WeatherWarning> &, bool unreachable)> done);
    void finishRoute();
    void deriveRoad();
    QNetworkAccessManager *m_net;
    double m_lat = 0, m_lon = 0;
    bool m_havePos = false;
    double m_fetchedLat = 1000, m_fetchedLon = 1000;
    QElapsedTimer m_lastFetch;
    bool m_busy = false;
    QTimer m_retry;                // after an error: fetch again in 1 min; or others go first (one timer, no chains)
    bool m_logged = false, m_warnLogged = false, m_routeLogged = false;
    WeatherData m_data;
    QSet<int> m_seenWarnings;
    // Route
    QVector<RouteSample> m_routeIn;
    QString m_routeDest;
    RouteWeather m_route;
    int m_routePending = 0;
    int m_routeGen = 0;
    QElapsedTimer m_routeClock;
};
