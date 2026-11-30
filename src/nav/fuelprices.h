// Fuel prices near a position: E-Control "Spritpreisrechner" (Austria, free,
// no key). Answer: the stations around the point with today's prices.
#pragma once

#include <QObject>
#include <QString>
#include <QVector>

class QNetworkAccessManager;

struct FuelStation {
    QString name, address, city;
    double lat = 0, lon = 0;
    double price = 0;      // EUR per litre, 0 = no price given
    double distanceKm = -1;
    bool open = true;
};

class FuelPrices : public QObject
{
    Q_OBJECT
public:
    explicit FuelPrices(QObject *parent = nullptr);
    // fuelType: "DIE" Diesel, "SUP" Super 95, "GAS" CNG
    void search(double lat, double lon, const QString &fuelType);
    static QString fuelName(const QString &type);

signals:
    // sorted: open stations with a price first, cheapest first
    void found(const QVector<FuelStation> &stations, const QString &error);

private:
    QNetworkAccessManager *m_net;
};
