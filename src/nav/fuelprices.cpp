#include "fuelprices.h"

#include "../net/services.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>

FuelPrices::FuelPrices(QObject *parent) : QObject(parent), m_net(new QNetworkAccessManager(this)) {}

QString FuelPrices::fuelName(const QString &type)
{
    if (type == QLatin1String("SUP")) return QStringLiteral("Super");
    if (type == QLatin1String("GAS")) return QStringLiteral("Erdgas");
    return QStringLiteral("Diesel");
}

void FuelPrices::search(double lat, double lon, const QString &fuelType)
{
    if (!Services::allowOnline(Services::Fuel)) {
        emit found({}, QStringLiteral("Spritpreise sind aus (Seite Dienste)"));
        return;
    }
    QUrl url(Services::onlineUrl(Services::Fuel, "SAILAUTO_FUEL_URL") + QStringLiteral("/search/gas-stations/by-address"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("latitude"), QString::number(lat, 'f', 4));
    q.addQueryItem(QStringLiteral("longitude"), QString::number(lon, 'f', 4));
    q.addQueryItem(QStringLiteral("fuelType"), fuelType);
    q.addQueryItem(QStringLiteral("includeClosed"), QStringLiteral("false"));
    url.setQuery(q);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    req.setRawHeader("Accept", "application/json");
    QNetworkReply *r = m_net->get(req);
    QTimer::singleShot(15000, r, [r]() { if (r->isRunning()) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r, lat, lon, fuelType]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) {
            emit found({}, Services::errorText(r));
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(r->readAll());
        if (!doc.isArray()) {
            emit found({}, QStringLiteral("unerwartete Antwort"));
            return;
        }
        QVector<FuelStation> out;
        for (const QJsonValue &v : doc.array()) {
            const QJsonObject o = v.toObject();
            const QJsonObject loc = o.value(QStringLiteral("location")).toObject();
            FuelStation s;
            s.name = o.value(QStringLiteral("name")).toString().simplified();
            s.address = loc.value(QStringLiteral("address")).toString().simplified();
            s.city = loc.value(QStringLiteral("city")).toString().simplified();
            s.lat = loc.value(QStringLiteral("latitude")).toDouble();
            s.lon = loc.value(QStringLiteral("longitude")).toDouble();
            s.open = o.value(QStringLiteral("open")).toBool(true);
            if (o.contains(QStringLiteral("distance"))) s.distanceKm = o.value(QStringLiteral("distance")).toDouble();
            for (const QJsonValue &pv : o.value(QStringLiteral("prices")).toArray()) {
                const QJsonObject po = pv.toObject();
                const QString ft = po.value(QStringLiteral("fuelType")).toString();
                if (ft.isEmpty() || ft == fuelType) { s.price = po.value(QStringLiteral("amount")).toDouble(); break; }
            }
            if (s.distanceKm < 0 && s.lat != 0) { // straight line
                const double k = M_PI / 180;
                const double x = (s.lon - lon) * k * std::cos((s.lat + lat) / 2 * k), y = (s.lat - lat) * k;
                s.distanceKm = std::sqrt(x * x + y * y) * 6371.0;
            }
            if (s.lat != 0 && s.lon != 0) out.append(s);
        }
        std::stable_sort(out.begin(), out.end(), [](const FuelStation &a, const FuelStation &b) {
            if (a.open != b.open) return a.open;
            if ((a.price > 0) != (b.price > 0)) return a.price > 0;
            if (a.price > 0 && qAbs(a.price - b.price) > 0.0005) return a.price < b.price;
            return a.distanceKm < b.distanceKm;
        });
        emit found(out, out.isEmpty() ? QStringLiteral("keine Tankstelle in der Nähe (nur Österreich)") : QString());
    });
}
