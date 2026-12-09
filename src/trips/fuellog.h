// Fuel log ("Tankbuch"): refuelling is found from the car's tank level
// (ExLAP): while standing, the level rises 8 % or more above the lowest
// level since the car last moved - also across a disconnect (the level is
// kept). Litres = rise x tank size. The price comes from the station where
// the car stands (fuel prices); else the last known price.
// Kept in the settings (fuellog/entries), never in the log file with places.
#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

class FuelLog : public QObject
{
    Q_OBJECT
public:
    explicit FuelLog(QObject *parent = nullptr);

    void attach();
    void detach();
    // tank level in %, odometer in km (-1 unknown), speed in km/h (-1 unknown)
    void carData(double pct, double odoKm, double kmh);
    // add a refuel (merged with the last one if that was minutes ago at the same place)
    void add(double litres, double odoKm, double pricePerL, const QString &station);

    QVariantList entries() const;  // newest first: date, litres, price, cost, station, cons
    QVariantMap summary() const;   // month: litres, cost; count
    bool remove(qint64 t);

signals:
    void refuelled(double litres, double odoKm);
    void log(const QString &line);

private:
    void saveBase();
    double m_base = -1;     // lowest level since the car last moved (%)
    double m_odo = -1;
    bool m_seen = false;    // first level of this connection seen
};
