#include "speedcams.h"

#include "../net/services.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <cmath>

SpeedCams::SpeedCams(QObject *parent) : QObject(parent) {}

void SpeedCams::update(double lat, double lon)
{
    if (m_busy || !Services::allowOnline(Services::SpeedCams)) return;
    const double movedKm = std::hypot((lat - m_lat) * 111.0, (lon - m_lon) * 111.0 * std::cos(lat * M_PI / 180.0));
    if (m_lat < 900 && movedKm < 10) return;
    if (m_failedAt && QDateTime::currentMSecsSinceEpoch() - m_failedAt < 60000) return; // after an error: a minute
    m_busy = true;
    const double dlat = 0.14, dlon = 0.2; // ~31 x 30 km
    const QString bbox = QStringLiteral("%1,%2,%3,%4").arg(lat - dlat, 0, 'f', 3).arg(lon - dlon, 0, 'f', 3)
                             .arg(lat + dlat, 0, 'f', 3).arg(lon + dlon, 0, 'f', 3);
    const QString q = QStringLiteral("[out:json][timeout:25];"
                                     "(node[\"highway\"=\"speed_camera\"](%1);"
                                     "rel[\"type\"=\"enforcement\"][\"enforcement\"~\"^(maxspeed|average_speed)$\"](%1);)->.a;"
                                     ".a out body;node(r.a:\"device\");out;").arg(bbox);
    QUrl url(Services::onlineUrl(Services::SpeedCams, "SAILAUTO_OVERPASS_URL"));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("data"), q);
    url.setQuery(uq);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    if (!m_net) m_net = new QNetworkAccessManager(this);
    QNetworkReply *r = m_net->get(req);
    QTimer::singleShot(40000, r, [r]() { if (r->isRunning()) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r, lat, lon]() {
        r->deleteLater();
        m_busy = false;
        const QJsonDocument doc = QJsonDocument::fromJson(r->readAll());
        if (r->error() != QNetworkReply::NoError || !doc.isObject()) {
            m_failedAt = QDateTime::currentMSecsSinceEpoch();
            const int http = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            emit log(QStringLiteral("Blitzer: nicht geladen (%1)").arg(http > 0 ? QStringLiteral("HTTP %1").arg(http) : r->errorString().left(60)));
            return;
        }
        m_failedAt = 0;
        m_lat = lat;
        m_lon = lon;
        // relations first: their limit and kind go to their devices
        QHash<qint64, QPair<int, bool>> devInfo;
        const QJsonArray els = doc.object().value(QStringLiteral("elements")).toArray();
        auto speedOf = [](const QJsonObject &tags) {
            const QString v = tags.value(QStringLiteral("maxspeed")).toString();
            bool ok = false;
            const int n = v.section(QLatin1Char(' '), 0, 0).toInt(&ok);
            return ok ? (v.contains(QStringLiteral("mph")) ? qRound(n * 1.609) : n) : 0;
        };
        for (const QJsonValue &v : els) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("type")).toString() != QLatin1String("relation")) continue;
            const QJsonObject tags = o.value(QStringLiteral("tags")).toObject();
            const bool avg = tags.value(QStringLiteral("enforcement")).toString() == QLatin1String("average_speed");
            for (const QJsonValue &m : o.value(QStringLiteral("members")).toArray()) {
                const QJsonObject mo = m.toObject();
                if (mo.value(QStringLiteral("role")).toString() == QLatin1String("device") && mo.value(QStringLiteral("type")).toString() == QLatin1String("node"))
                    devInfo.insert(qint64(mo.value(QStringLiteral("ref")).toDouble()), qMakePair(speedOf(tags), avg));
            }
        }
        QVector<SpeedCam> cams;
        QHash<qint64, bool> seen;
        for (const QJsonValue &v : els) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("type")).toString() != QLatin1String("node")) continue;
            SpeedCam c;
            c.id = qint64(o.value(QStringLiteral("id")).toDouble());
            if (seen.contains(c.id)) continue;
            seen.insert(c.id, true);
            c.lat = o.value(QStringLiteral("lat")).toDouble();
            c.lon = o.value(QStringLiteral("lon")).toDouble();
            c.maxspeed = speedOf(o.value(QStringLiteral("tags")).toObject());
            if (devInfo.contains(c.id)) {
                if (!c.maxspeed) c.maxspeed = devInfo[c.id].first;
                c.average = devInfo[c.id].second;
            }
            cams.append(c);
        }
        m_cams = cams;
        emit log(QStringLiteral("Blitzer: %1 in der Umgebung").arg(cams.size()));
        emit changed();
    });
}
