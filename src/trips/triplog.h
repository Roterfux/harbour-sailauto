// Trip log ("Fahrtenbuch"): one trip per car connection (ignition on ->
// off). Distance from the car's wheel speed (also in tunnels), else from GPS.
// Kept only on the phone: trips.json in the app's data folder (newest first,
// at most 500; a reconnect within 5 min continues the trip). Start and end become street / town names afterwards
// (same geocoder as the destination search); coordinates never go to the log.
#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariantList>

class QNetworkAccessManager;

class TripLog : public QObject
{
    Q_OBJECT
public:
    explicit TripLog(QObject *parent = nullptr);

    void setEnabled(bool on) { m_enabled = on; }
    void begin();                              // car connected
    void position(double lat, double lon);     // real fixes only (car or phone GPS)
    void speed(double mps);                    // car wheel speed
    void destination(const QString &name) { if (m_active) m_dest = name; }
    // Car data (VW ExLAP), negative = unknown: kept per trip, and once a minute as history
    void carData(double consSinceStart, double tankPct, double odoKm, double tempC, double consLong, double kmh);
    QVariantList samples(int days) const;      // history for the statistics page (oldest first)
    // Driving style of this trip (car's acceleration signals)
    void driving(int hardBrakes, int hardAccels, int kickdowns, double maxLatG);
    const QJsonArray &rawTrips() const { return m_trips; }
    // Efficiency 0..100 (-1: not enough data): consumption against the own
    // average (50), smoothness (30), driving profile (20). *tip: biggest loss
    static int score(const QJsonObject &trip, double avgCons, QString *tip = nullptr, QVariantMap *parts = nullptr);
    double averageConsumption() const;
    // The usual destination from here at this time of day (commute): trips of
    // the last 60 days that started within 500 m, at a similar time (+-75 min)
    // and the same kind of day (weekday / weekend). Empty if no clear pattern
    // (at least 3 trips and half of them to the same place).
    QVariantMap usualTrip(double lat, double lon, const QDateTime &now) const;
    QJsonObject current() const; // the running trip so far (empty if none)
    void end();                                // car gone: saved if it moved

    QVariantList trips(int max = 100) const;   // newest first, for QML
    QString exportCsv(QString *error) const;   // path of the file
    void clear();

signals:
    void changed();
    void log(const QString &line);

private:
    void save();
    void lookupPlace(const QString &startIso, bool isStart, double lat, double lon);
    QString path() const;

    bool m_enabled = true, m_active = false;
    QDateTime m_start;
    double m_startLat = 999, m_startLon = 0, m_lastLat = 999, m_lastLon = 0;
    double m_gpsKm = 0, m_wheelKm = 0, m_maxKmh = 0;
    qint64 m_movingMs = 0;
    QElapsedTimer m_speedClock;
    bool m_haveWheel = false;
    QString m_dest;
    QJsonArray m_trips;
    QJsonArray m_samples;                      // car data history (samples.json)
    QElapsedTimer m_sampleClock;
    int m_brakes = -1, m_accels = 0, m_kicks = 0;
    double m_latG = 0;
    double m_cons = -1, m_tankFrom = -1, m_tankTo = -1, m_odoFrom = -1, m_odoTo = -1, m_temp = -999;
    void saveSamples();
    QString samplesPath() const;
    QNetworkAccessManager *m_net = nullptr;
};
