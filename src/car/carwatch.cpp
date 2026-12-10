#include "carwatch.h"

#include "../net/services.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <QUrlQuery>
#include <QtMath>

namespace {
const qint64 kStopResetMs = 15 * 60 * 1000; // a stop this long counts as a break

double distKm(double lat1, double lon1, double lat2, double lon2)
{
    const double r = 6371.0, p = M_PI / 180;
    const double a = qSin((lat2 - lat1) * p / 2) * qSin((lat2 - lat1) * p / 2)
                     + qCos(lat1 * p) * qCos(lat2 * p) * qSin((lon2 - lon1) * p / 2) * qSin((lon2 - lon1) * p / 2);
    return 2 * r * qAsin(qSqrt(qMin(1.0, a)));
}

double bearingTo(double lat1, double lon1, double lat2, double lon2)
{
    const double p = M_PI / 180;
    const double y = qSin((lon2 - lon1) * p) * qCos(lat2 * p);
    const double x = qCos(lat1 * p) * qSin(lat2 * p) - qSin(lat1 * p) * qCos(lat2 * p) * qCos((lon2 - lon1) * p);
    double b = qAtan2(y, x) / p;
    return b < 0 ? b + 360 : b;
}

bool isOpen(const QString &v)
{
    const QString s = v.trimmed().toLower();
    return s == QLatin1String("open") || s == QLatin1String("opened") || s == QLatin1String("ajar") || s == QLatin1String("notclosed");
}

bool tyreOk(const QString &v)
{
    const QString s = v.trimmed().toLower();
    return s.isEmpty() || s == QLatin1String("ok") || s == QLatin1String("unknown") || s == QLatin1String("notavailable")
           || s == QLatin1String("not_available") || s == QLatin1String("valid");
}
} // namespace

CarWatch::CarWatch(QObject *parent) : QObject(parent) {}

void CarWatch::attach()
{
    QSettings st;
    m_driveMs = st.value(QStringLiteral("warn/driveMs"), 0).toLongLong();
    m_lastMove = st.value(QStringLiteral("warn/lastMove"), 0).toLongLong();
    m_warnedAtMs = st.value(QStringLiteral("warn/warnedAtMs"), 0).toLongLong();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastMove > kStopResetMs) { // rested in between
        m_driveMs = 0;
        m_warnedAtMs = 0;
    }
    m_lastTick = now;
    m_iceArmed = true;
    m_openShown.clear();
    m_tyreShown.clear();
}

void CarWatch::detach()
{
    saveDrive();
    m_openShown.clear();
}

void CarWatch::saveDrive()
{
    QSettings st;
    st.setValue(QStringLiteral("warn/driveMs"), m_driveMs);
    st.setValue(QStringLiteral("warn/lastMove"), m_lastMove);
    st.setValue(QStringLiteral("warn/warnedAtMs"), m_warnedAtMs);
    m_savedAt = QDateTime::currentMSecsSinceEpoch();
}

void CarWatch::update(const QVariantMap &vals, double outsideC, double kmh, double lat, double lon, double bearing, double avgCons)
{
    checkIce(outsideC);
    checkBreak(kmh, lat, lon, bearing);
    checkDriving(vals, kmh);
    checkEco(vals, kmh, avgCons);
}

void CarWatch::ecoTip(const QString &kind, const QString &text)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastTipAt < 5 * 60000) return;                  // at most one tip in 5 min
    if (now - m_tipAt.value(kind, 0) < 20 * 60000) return;      // the same one: 20 min
    m_lastTipAt = now;
    m_tipAt.insert(kind, now);
    emit log(QStringLiteral("Spar-Tipp: ") + kind);
    emit alert(QStringLiteral("Spar-Tipp"), text, 0);
}

void CarWatch::checkEco(const QVariantMap &vals, double kmh, double avgCons)
{
    const int mode = QSettings().value(QStringLiteral("warn/eco"), 2).toInt(); // 0 off, 1 show, 2 show + tips
    m_eco = Eco();
    if (mode <= 0) return;
    // consumption now: l/h (the usual unit) or already l/100 km
    bool ok = false;
    const double v = vals.value(QStringLiteral("currentConsumptionPrimary/value")).toDouble(&ok);
    const QString unit = vals.value(QStringLiteral("currentConsumptionPrimary/unit")).toString().toLower();
    if (ok && v >= 0) {
        double now;
        bool perHour;
        if (unit.contains(QLatin1String("100"))) { now = v; perHour = kmh <= 3; }
        else if (kmh > 3) { now = v / kmh * 100.0; perHour = false; }
        else { now = v; perHour = true; }
        now = qBound(0.0, now, 99.0);
        if (perHour) m_ecoSmooth = -1; // standing: the raw value
        else m_ecoSmooth = m_ecoSmooth < 0 ? now : m_ecoSmooth * 0.6 + now * 0.4;
        m_eco.value = perHour ? now : m_ecoSmooth;
        m_eco.perHour = perHour;
        m_eco.ratio = !perHour && avgCons > 1 ? m_eco.value / avgCons : 1;
    }
    // recommended gear (manual gearbox): "Gear4", "NoRecommendation", ...
    auto gearNo = [](const QString &g) {
        const QRegularExpression re(QStringLiteral("(\\d+)"));
        const QRegularExpressionMatch m = re.match(g);
        return m.hasMatch() ? m.captured(1).toInt() : 0;
    };
    const int rec = gearNo(vals.value(QStringLiteral("recommendedGear/recommendedGear")).toString());
    const int cur = gearNo(vals.value(QStringLiteral("currentGear/currentGear")).toString());
    if (rec > 0 && cur > 0 && rec != cur) m_eco.gear = (rec > cur ? QStringLiteral("↑") : QStringLiteral("↓")) + QString::number(rec);
    if (mode < 2) return;
    // tips, rarely
    const qint64 t = QDateTime::currentMSecsSinceEpoch();
    double pedal = vals.value(QStringLiteral("acceleratorPosition/acceleratorPosition")).toDouble(&ok);
    if (ok && pedal > 1.0) pedal /= 100.0; // percent or fraction
    if (ok && pedal >= 0.85 && kmh > 5 && kmh < 100) {
        if (!m_fullSince) m_fullSince = t;
        if (t - m_fullSince > 2500)
            ecoTip(QStringLiteral("Vollgas"), QStringLiteral("Zügig, aber nicht voll beschleunigen – spart bis zu 20 % Sprit"));
    } else {
        m_fullSince = 0;
    }
    const double rpm = vals.value(QStringLiteral("engineSpeed/engineSpeed")).toDouble(&ok);
    if (ok && rpm > 300 && kmh >= 0 && kmh < 1) {
        if (!m_idleSince) m_idleSince = t;
        if (t - m_idleSince > 120000)
            ecoTip(QStringLiteral("Leerlauf"), QStringLiteral("Motor läuft seit 2 min im Stand – bei längeren Halten abstellen"));
    } else {
        m_idleSince = 0;
    }
    if (kmh > 135) {
        if (!m_fastSince) m_fastSince = t;
        if (t - m_fastSince > 60000)
            ecoTip(QStringLiteral("Tempo"), QStringLiteral("120 statt 140 km/h braucht rund 15 % weniger Sprit"));
    } else {
        m_fastSince = 0;
    }
}

void CarWatch::checkIce(double outsideC)
{
    if (outsideC <= -999) return;
    if (outsideC > 5.0) { m_iceArmed = true; return; }
    if (!m_iceArmed || outsideC > 3.0) return;
    m_iceArmed = false;
    if (!QSettings().value(QStringLiteral("warn/ice"), true).toBool()) return;
    emit log(QStringLiteral("Glättewarnung: außen %1 °C").arg(QLocale(QLocale::German).toString(outsideC, 'f', 1)));
    emit alert(QStringLiteral("Glättegefahr"),
               QStringLiteral("Außen %1 °C – Brücken, Schatten und Waldstücke können glatt sein")
                   .arg(QLocale(QLocale::German).toString(outsideC, 'f', 1)),
               1);
}

void CarWatch::checkBreak(double kmh, double lat, double lon, double bearing)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 dt = qBound<qint64>(0, now - m_lastTick, 5000);
    m_lastTick = now;
    if (kmh > 5) {
        if (m_lastMove && now - m_lastMove > kStopResetMs && m_driveMs > 0) {
            emit log(QStringLiteral("Pause erkannt: Fahrzeit neu ab jetzt"));
            m_driveMs = 0;
            m_warnedAtMs = 0;
        }
        m_driveMs += dt;
        m_lastMove = now;
    }
    if (now - m_savedAt > 60000) saveDrive();
    const int limitMin = QSettings().value(QStringLiteral("warn/pauseMin"), 120).toInt();
    if (limitMin <= 0 || kmh <= 5 || m_driveMs < qint64(limitMin) * 60000) return;
    if (m_warnedAtMs > 0 && m_driveMs - m_warnedAtMs < 30 * 60000) return; // again every 30 min
    m_warnedAtMs = m_driveMs;
    saveDrive();
    emit log(QStringLiteral("Pause-Erinnerung nach %1 min Fahrt").arg(m_driveMs / 60000));
    if ((lat != 0 || lon != 0) && Services::allowOnline(Services::RestAreas)) findRestArea(lat, lon, bearing);
    else emit alert(QStringLiteral("Zeit für eine Pause"), QStringLiteral("%1 gefahren").arg(QStringLiteral("%1 h %2 min").arg(m_driveMs / 3600000).arg((m_driveMs / 60000) % 60)), 2);
}

void CarWatch::findRestArea(double lat, double lon, double bearing)
{
    const QString driven = m_driveMs >= 3600000 ? QStringLiteral("%1 h %2 min").arg(m_driveMs / 3600000).arg((m_driveMs / 60000) % 60)
                                                : QStringLiteral("%1 min").arg(m_driveMs / 60000);
    if (m_restBusy) return;
    m_restBusy = true;
    const QString q = QStringLiteral("[out:json][timeout:20];"
                                     "(node[\"highway\"~\"^(rest_area|services)$\"](around:30000,%1,%2);"
                                     "way[\"highway\"~\"^(rest_area|services)$\"](around:30000,%1,%2););out center tags;")
                          .arg(lat, 0, 'f', 5).arg(lon, 0, 'f', 5);
    QUrl url(Services::onlineUrl(Services::RestAreas, "SAILAUTO_OVERPASS_URL"));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("data"), q);
    url.setQuery(uq);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    if (!m_net) m_net = new QNetworkAccessManager(this);
    QNetworkReply *r = m_net->get(req);
    QTimer::singleShot(30000, r, [r]() { if (r->isRunning()) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r, lat, lon, bearing, driven]() {
        r->deleteLater();
        m_restBusy = false;
        const QJsonDocument doc = QJsonDocument::fromJson(r->readAll());
        QString best;
        double bestKm = 1e9;
        bool bestAhead = false;
        if (r->error() == QNetworkReply::NoError && doc.isObject()) {
            for (const QJsonValue &v : doc.object().value(QStringLiteral("elements")).toArray()) {
                const QJsonObject o = v.toObject();
                const QJsonObject c = o.value(QStringLiteral("center")).toObject();
                const double la = o.contains(QStringLiteral("lat")) ? o.value(QStringLiteral("lat")).toDouble() : c.value(QStringLiteral("lat")).toDouble();
                const double lo = o.contains(QStringLiteral("lon")) ? o.value(QStringLiteral("lon")).toDouble() : c.value(QStringLiteral("lon")).toDouble();
                if (la == 0 && lo == 0) continue;
                const double km = distKm(lat, lon, la, lo);
                double diff = bearing >= 0 ? qAbs(bearingTo(lat, lon, la, lo) - bearing) : 0;
                if (diff > 180) diff = 360 - diff;
                const bool ahead = bearing < 0 || diff <= 60;
                // ahead wins; among the same kind the nearer one
                if ((ahead && !bestAhead) || (ahead == bestAhead && km < bestKm)) {
                    const QJsonObject tags = o.value(QStringLiteral("tags")).toObject();
                    QString name = tags.value(QStringLiteral("name")).toString();
                    const bool services = tags.value(QStringLiteral("highway")).toString() == QLatin1String("services");
                    if (name.isEmpty()) name = services ? QStringLiteral("Raststätte") : QStringLiteral("Rastplatz");
                    else name = (services ? QStringLiteral("Raststätte ") : QStringLiteral("Rastplatz ")) + name;
                    best = name;
                    bestKm = km;
                    bestAhead = ahead;
                }
            }
        } else {
            emit log(QStringLiteral("Rastplätze: nicht geladen (%1)").arg(r->errorString().left(60)));
        }
        QString text = driven + QStringLiteral(" gefahren");
        if (!best.isEmpty())
            text += QStringLiteral(" · %1 in ca. %2 km%3").arg(best).arg(qMax(1, qRound(bestKm)))
                        .arg(bestAhead ? QString() : QStringLiteral(" (nicht in Fahrtrichtung)"));
        emit alert(QStringLiteral("Zeit für eine Pause"), text, 2);
    });
}

QStringList CarWatch::openParts(const QVariantMap &vals)
{
    static const QList<QPair<const char *, const char *>> parts = {
        {"driverDoorState", "Fahrertür"}, {"coDriverDoorState", "Beifahrertür"},
        {"fondDoorLeftState", "Tür hinten links"}, {"fondDoorRightState", "Tür hinten rechts"},
        {"hoodState", "Motorhaube"}, {"trunkState", "Kofferraum"}};
    QStringList out;
    for (const auto &p : parts)
        if (isOpen(vals.value(QStringLiteral("doorState/") + QLatin1String(p.first)).toString()))
            out << QString::fromUtf8(p.second);
    return out;
}

QStringList CarWatch::tyreIssues(const QVariantMap &vals)
{
    static const QList<QPair<const char *, const char *>> corners = {
        {"stateFrontLeft", "vorne links"}, {"stateFrontRight", "vorne rechts"},
        {"stateRearLeft", "hinten links"}, {"stateRearRight", "hinten rechts"}};
    QStringList out;
    for (const auto &c : corners)
        if (!tyreOk(vals.value(QStringLiteral("tyreStates/") + QLatin1String(c.first)).toString()))
            out << QString::fromUtf8(c.second);
    if (out.isEmpty() && !tyreOk(vals.value(QStringLiteral("tyreStates/compoundState")).toString()))
        out << QStringLiteral("Reifen");
    return out;
}

QString CarWatch::serviceDue(const QVariantMap &vals, const QString &url, const QString &name)
{
    const QString ds = vals.value(url + QStringLiteral("/distanceState")).toString().toLower();
    const QString ts = vals.value(url + QStringLiteral("/timeState")).toString().toLower();
    bool okD = false, okT = false;
    const double d = vals.value(url + QStringLiteral("/distance")).toDouble(&okD);
    const double t = vals.value(url + QStringLiteral("/time")).toDouble(&okT);
    if (ds.contains(QLatin1String("over")) || ts.contains(QLatin1String("over")) || (okD && d < 0) || (okT && t < 0))
        return name + QStringLiteral(" überfällig");
    QStringList when;
    if (okD && d <= 1000) when << QStringLiteral("%1 km").arg(qRound(d));
    if (okT && t <= 30) when << QStringLiteral("%1 Tagen").arg(qRound(t));
    return when.isEmpty() ? QString() : name + QStringLiteral(" in ") + when.join(QStringLiteral(" / "));
}

void CarWatch::checkDriving(const QVariantMap &vals, double kmh)
{
    if (!QSettings().value(QStringLiteral("warn/carCheck"), true).toBool()) return;
    const QStringList open = openParts(vals);
    for (auto it = m_openShown.begin(); it != m_openShown.end();) // closed again: may warn again
        it = open.contains(*it) ? it + 1 : m_openShown.erase(it);
    if (kmh > 10) {
        for (const QString &p : open) {
            if (m_openShown.contains(p)) continue;
            m_openShown.insert(p);
            emit log(QStringLiteral("Auto-Check: %1 offen während der Fahrt").arg(p));
            emit alert(QStringLiteral("Achtung"), QStringLiteral("%1 offen").arg(p), 2);
        }
    }
    const QString tyres = tyreIssues(vals).join(QStringLiteral(", "));
    if (tyres != m_tyreShown) {
        m_tyreShown = tyres;
        if (!tyres.isEmpty()) {
            emit log(QStringLiteral("Auto-Check: Reifendruck-Warnung (%1)").arg(tyres));
            emit alert(QStringLiteral("Reifendruck prüfen"), tyres, 2);
        }
    }
}

void CarWatch::parked(const QVariantMap &vals)
{
    if (!QSettings().value(QStringLiteral("warn/carCheck"), true).toBool()) return;
    QStringList items;
    const QStringList tyres = tyreIssues(vals);
    if (!tyres.isEmpty()) items << QStringLiteral("Reifendruck prüfen: ") + tyres.join(QStringLiteral(", "));
    const QStringList open = openParts(vals);
    if (!open.isEmpty()) items << open.join(QStringLiteral(", ")) + QStringLiteral(" offen");
    // service: at most once a day
    QSettings st;
    const QString today = QDate::currentDate().toString(Qt::ISODate);
    if (st.value(QStringLiteral("warn/serviceDay")).toString() != today) {
        QStringList svc;
        const QString oil = serviceDue(vals, QStringLiteral("serviceOil"), QStringLiteral("Ölservice"));
        const QString insp = serviceDue(vals, QStringLiteral("serviceInspection"), QStringLiteral("Inspektion"));
        if (!oil.isEmpty()) svc << oil;
        if (!insp.isEmpty()) svc << insp;
        if (!svc.isEmpty()) {
            st.setValue(QStringLiteral("warn/serviceDay"), today);
            items << svc;
        }
    }
    if (m_driveMs > 0) emit log(QStringLiteral("Fahrzeit seit der letzten Pause: %1 min").arg(m_driveMs / 60000));
    if (items.isEmpty()) return;
    emit log(QStringLiteral("Park-Check: ") + items.join(QStringLiteral("; ")));
    emit alert(QStringLiteral("Park-Check"), items.join(QStringLiteral(" · ")), 0);
}
