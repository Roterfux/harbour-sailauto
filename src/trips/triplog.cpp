#include "triplog.h"

#include <algorithm>

#include "../net/services.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>
#include <QUrlQuery>
#include <QtMath>

namespace {
double distKm(double la1, double lo1, double la2, double lo2)
{
    const double r = 6371.0, d2r = M_PI / 180.0;
    const double dla = (la2 - la1) * d2r, dlo = (lo2 - lo1) * d2r;
    const double a = std::sin(dla / 2) * std::sin(dla / 2)
                     + std::cos(la1 * d2r) * std::cos(la2 * d2r) * std::sin(dlo / 2) * std::sin(dlo / 2);
    return 2 * r * std::asin(std::sqrt(qMin(1.0, a)));
}
} // namespace

TripLog::TripLog(QObject *parent) : QObject(parent)
{
    QFile f(path());
    if (f.open(QIODevice::ReadOnly)) m_trips = QJsonDocument::fromJson(f.readAll()).array();
}

QString TripLog::path() const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/trips.json");
}

void TripLog::begin()
{
    if (!m_enabled) return;
    m_active = true;
    m_start = QDateTime::currentDateTime();
    m_startLat = m_lastLat = 999;
    m_gpsKm = m_wheelKm = m_maxKmh = 0;
    m_movingMs = 0;
    m_haveWheel = false;
    m_speedClock.invalidate();
    m_dest.clear();
    m_cons = m_tankFrom = m_tankTo = m_odoFrom = m_odoTo = -1;
    m_brakes = -1;
    m_accels = m_kicks = 0;
    m_latG = 0;
    m_temp = -999;
}

void TripLog::position(double lat, double lon)
{
    if (!m_active) return;
    if (m_startLat > 900) { m_startLat = lat; m_startLon = lon; }
    if (m_lastLat < 900) {
        const double d = distKm(m_lastLat, m_lastLon, lat, lon);
        if (d < 0.01) return;  // GPS jitter while standing
        if (d < 5) m_gpsKm += d; // bigger jumps: a bad fix
    }
    m_lastLat = lat;
    m_lastLon = lon;
}

void TripLog::speed(double mps)
{
    if (!m_active || mps < 0) return;
    if (m_speedClock.isValid()) {
        const qint64 ms = qMin<qint64>(m_speedClock.elapsed(), 2000); // gaps: no guessing
        m_wheelKm += mps * ms / 1000.0 / 1000.0;
        if (mps > 1.0) m_movingMs += ms;
    }
    m_speedClock.start();
    m_haveWheel = true;
    m_maxKmh = qMax(m_maxKmh, mps * 3.6);
}

void TripLog::end()
{
    if (!m_active) return;
    m_active = false;
    if (!m_samples.isEmpty()) saveSamples();
    const double km = m_haveWheel ? m_wheelKm : m_gpsKm;
    if (km < 0.2) return; // only switched on / moved the car a little
    const QDateTime end = QDateTime::currentDateTime();
    const qint64 moving = m_haveWheel ? m_movingMs : m_start.msecsTo(end);
    QJsonObject t;
    t[QStringLiteral("start")] = m_start.toString(Qt::ISODate);
    t[QStringLiteral("end")] = end.toString(Qt::ISODate);
    t[QStringLiteral("km")] = qRound(km * 10) / 10.0;
    t[QStringLiteral("movingMin")] = moving > 0 ? qMax(1, int(qRound(moving / 60000.0))) : 0;
    t[QStringLiteral("maxKmh")] = qRound(m_maxKmh);
    if (!m_dest.isEmpty()) t[QStringLiteral("dest")] = m_dest;
    if (m_cons >= 0) t[QStringLiteral("cons")] = qRound(m_cons * 10) / 10.0;
    if (m_tankFrom >= 0) { t[QStringLiteral("tankFrom")] = qRound(m_tankFrom); t[QStringLiteral("tankTo")] = qRound(m_tankTo); }
    if (m_odoTo >= 0) t[QStringLiteral("odo")] = m_odoTo;
    if (m_temp > -999) t[QStringLiteral("tempC")] = m_temp;
    if (m_brakes >= 0) {
        t[QStringLiteral("brakes")] = m_brakes;
        t[QStringLiteral("accels")] = m_accels;
        t[QStringLiteral("kicks")] = m_kicks;
        t[QStringLiteral("latG")] = qRound(m_latG * 100) / 100.0;
    }
    if (m_startLat < 900) {
        t[QStringLiteral("fromLat")] = m_startLat;
        t[QStringLiteral("fromLon")] = m_startLon;
    }
    if (m_lastLat < 900) {
        t[QStringLiteral("toLat")] = m_lastLat;
        t[QStringLiteral("toLon")] = m_lastLon;
    }
    // Connection dropped and came back within 5 min: still the same trip
    if (!m_trips.isEmpty()) {
        const QJsonObject prev = m_trips.first().toObject();
        const QDateTime prevEnd = QDateTime::fromString(prev[QStringLiteral("end")].toString(), Qt::ISODate);
        if (prevEnd.isValid() && prevEnd.secsTo(m_start) < 300) {
            t[QStringLiteral("start")] = prev[QStringLiteral("start")];
            t[QStringLiteral("km")] = qRound((prev[QStringLiteral("km")].toDouble() + km) * 10) / 10.0;
            t[QStringLiteral("movingMin")] = prev[QStringLiteral("movingMin")].toInt() + t[QStringLiteral("movingMin")].toInt();
            t[QStringLiteral("maxKmh")] = qMax(prev[QStringLiteral("maxKmh")].toInt(), t[QStringLiteral("maxKmh")].toInt());
            // consumption: by distance over both parts
            if (prev.contains(QStringLiteral("cons")) && t.contains(QStringLiteral("cons"))) {
                const double pk = prev[QStringLiteral("km")].toDouble();
                t[QStringLiteral("cons")] = qRound((prev[QStringLiteral("cons")].toDouble() * pk + t[QStringLiteral("cons")].toDouble() * km)
                                                   / qMax(0.1, pk + km) * 10) / 10.0;
            } else if (prev.contains(QStringLiteral("cons"))) {
                t[QStringLiteral("cons")] = prev[QStringLiteral("cons")];
            }
            if (prev.contains(QStringLiteral("tankFrom"))) t[QStringLiteral("tankFrom")] = prev[QStringLiteral("tankFrom")];
            for (const char *k : {"brakes", "accels", "kicks"})
                if (prev.contains(QLatin1String(k))) t[QLatin1String(k)] = prev[QLatin1String(k)].toInt() + t.value(QLatin1String(k)).toInt();
            if (prev.contains(QStringLiteral("latG")))
                t[QStringLiteral("latG")] = qMax(prev[QStringLiteral("latG")].toDouble(), t.value(QStringLiteral("latG")).toDouble());
            for (const char *k : {"fromLat", "fromLon", "from"})
                if (prev.contains(QLatin1String(k))) t[QLatin1String(k)] = prev[QLatin1String(k)];
            if (t.value(QStringLiteral("dest")).toString().isEmpty() && prev.contains(QStringLiteral("dest")))
                t[QStringLiteral("dest")] = prev.value(QStringLiteral("dest"));
            m_trips.removeFirst();
            m_startLat = 999; // start name known (or looked up) already
        }
    }
    m_trips.prepend(t);
    while (m_trips.size() > 500) m_trips.removeLast();
    save();
    emit log(QStringLiteral("Fahrt gespeichert: %1 km, %2 min").arg(t[QStringLiteral("km")].toDouble(), 0, 'f', 1)
                 .arg(t[QStringLiteral("movingMin")].toInt()));
    emit changed();
    const QString key = t[QStringLiteral("start")].toString();
    if (m_startLat < 900) lookupPlace(key, true, m_startLat, m_startLon);
    else if (!t.contains(QStringLiteral("from")) && t.contains(QStringLiteral("fromLat")))
        lookupPlace(key, true, t[QStringLiteral("fromLat")].toDouble(), t[QStringLiteral("fromLon")].toDouble());
    if (m_lastLat < 900) lookupPlace(key, false, m_lastLat, m_lastLon);
}

void TripLog::lookupPlace(const QString &startIso, bool isStart, double lat, double lon)
{
    // Photon reverse geocoding (as the destination search's online fallback)
    if (!Services::allowOnline(Services::Places)) return;
    QString base = QString::fromLocal8Bit(qgetenv("SAILAUTO_PHOTON_URL"));
    if (base.isEmpty()) base = Services::onlineUrl(Services::Places);
    base.replace(QStringLiteral("/api/"), QStringLiteral("/reverse"));
    if (base.endsWith(QLatin1String("/api"))) base.replace(base.size() - 4, 4, QStringLiteral("/reverse"));
    QUrl url(base);
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("lat"), QString::number(lat, 'f', 5));
    q.addQueryItem(QStringLiteral("lon"), QString::number(lon, 'f', 5));
    q.addQueryItem(QStringLiteral("lang"), QStringLiteral("de"));
    url.setQuery(q);
    if (!m_net) m_net = Services::newNet(this);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    QNetworkReply *r = Services::watch(m_net->get(req), Services::Normal, 20000);
    connect(r, &QNetworkReply::finished, this, [this, r, startIso, isStart]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) return; // stays without a name
        const QJsonArray f = QJsonDocument::fromJson(r->readAll()).object().value(QStringLiteral("features")).toArray();
        if (f.isEmpty()) return;
        const QJsonObject p = f.first().toObject().value(QStringLiteral("properties")).toObject();
        QString street = p.value(QStringLiteral("street")).toString();
        if (!street.isEmpty() && p.contains(QStringLiteral("housenumber")))
            street += QLatin1Char(' ') + p.value(QStringLiteral("housenumber")).toString();
        if (street.isEmpty()) street = p.value(QStringLiteral("name")).toString();
        const QString town = p.value(QStringLiteral("city")).toString().isEmpty() ? p.value(QStringLiteral("district")).toString()
                                                                                  : p.value(QStringLiteral("city")).toString();
        const QString place = street.isEmpty() ? town : town.isEmpty() || street == town ? street : street + QStringLiteral(", ") + town;
        if (place.isEmpty()) return;
        for (int i = 0; i < m_trips.size(); ++i) {
            QJsonObject t = m_trips[i].toObject();
            if (t[QStringLiteral("start")].toString() != startIso) continue;
            t[isStart ? QStringLiteral("from") : QStringLiteral("to")] = place;
            m_trips[i] = t;
            save();
            emit changed();
            break;
        }
    });
}

void TripLog::save()
{
    QDir().mkpath(QFileInfo(path()).path());
    QFile f(path() + QStringLiteral(".new"));
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(m_trips).toJson(QJsonDocument::Compact));
    f.close();
    QFile::remove(path());
    QFile::rename(path() + QStringLiteral(".new"), path());
}

QVariantList TripLog::trips(int max) const
{
    QVariantList out;
    const double avgCons = averageConsumption();
    for (int i = 0; i < m_trips.size() && i < max; ++i) {
        const QJsonObject t = m_trips[i].toObject();
        const QDateTime s = QDateTime::fromString(t[QStringLiteral("start")].toString(), Qt::ISODate);
        const QDateTime e = QDateTime::fromString(t[QStringLiteral("end")].toString(), Qt::ISODate);
        const double km = t[QStringLiteral("km")].toDouble();
        const int min = t[QStringLiteral("movingMin")].toInt();
        QVariantMap m;
        static const char *days[] = {"Mo", "Di", "Mi", "Do", "Fr", "Sa", "So"};
        m[QStringLiteral("when")] = QStringLiteral("%1 %2, %3–%4").arg(QString::fromLatin1(days[(s.date().dayOfWeek() + 6) % 7]),
                                                                       s.toString(QStringLiteral("dd.MM.yy")), s.toString(QStringLiteral("HH:mm")),
                                                                       e.toString(QStringLiteral("HH:mm")));
        const QString from = t[QStringLiteral("from")].toString(), to = t[QStringLiteral("to")].toString();
        const QString dest = t[QStringLiteral("dest")].toString();
        m[QStringLiteral("route")] = (from.isEmpty() ? QStringLiteral("?") : from) + QStringLiteral(" → ")
                                     + (to.isEmpty() ? (dest.isEmpty() ? QStringLiteral("?") : dest) : to);
        QString facts = QStringLiteral("%1 km · %2").arg(QLocale().toString(km, 'f', 1))
                            .arg(min >= 60 ? QStringLiteral("%1 h %2 min").arg(min / 60).arg(min % 60) : QStringLiteral("%1 min").arg(min));
        if (min > 0) facts += QStringLiteral(" · Ø %1 km/h").arg(qRound(km * 60 / min));
        if (t[QStringLiteral("maxKmh")].toInt() > 0) facts += QStringLiteral(" · max %1").arg(t[QStringLiteral("maxKmh")].toInt());
        if (t.contains(QStringLiteral("cons"))) facts += QStringLiteral(" · %1 l/100 km").arg(QLocale().toString(t[QStringLiteral("cons")].toDouble(), 'f', 1));
        m[QStringLiteral("facts")] = facts;
        m[QStringLiteral("cons")] = t.value(QStringLiteral("cons")).toDouble(-1);
        m[QStringLiteral("tempC")] = t.value(QStringLiteral("tempC")).toDouble(-999);
        m[QStringLiteral("tankFrom")] = t.value(QStringLiteral("tankFrom")).toDouble(-1);
        m[QStringLiteral("tankTo")] = t.value(QStringLiteral("tankTo")).toDouble(-1);
        m[QStringLiteral("odo")] = t.value(QStringLiteral("odo")).toDouble(-1);
        m[QStringLiteral("date")] = s.toString(QStringLiteral("dd.MM."));
        QString tip;
        const int sc = score(t, avgCons, &tip);
        m[QStringLiteral("score")] = sc;
        m[QStringLiteral("tip")] = tip;
        if (sc >= 0) m[QStringLiteral("facts")] = m.value(QStringLiteral("facts")).toString() + QStringLiteral(" · Effizienz %1").arg(sc);
        m[QStringLiteral("km")] = km;
        m[QStringLiteral("daysAgo")] = s.daysTo(QDateTime::currentDateTime());
        out.append(m);
    }
    return out;
}

QString TripLog::exportCsv(QString *error) const
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SailAuto");
    QDir().mkpath(dir);
    const QString file = dir + QStringLiteral("/fahrten.csv");
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = f.errorString();
        return QString();
    }
    QTextStream out(&f);
    out.setCodec("UTF-8");
    out << "Start;Ende;Von;Nach;Ziel;km;Fahrzeit min;max km/h\n";
    auto cell = [](QString s) { s.replace(QLatin1Char('"'), QStringLiteral("\"\"")); return QStringLiteral("\"") + s + QStringLiteral("\""); };
    for (int i = m_trips.size() - 1; i >= 0; --i) { // oldest first
        const QJsonObject t = m_trips[i].toObject();
        out << cell(t[QStringLiteral("start")].toString()) << ';' << cell(t[QStringLiteral("end")].toString()) << ';'
            << cell(t[QStringLiteral("from")].toString()) << ';' << cell(t[QStringLiteral("to")].toString()) << ';'
            << cell(t[QStringLiteral("dest")].toString()) << ';' << QString::number(t[QStringLiteral("km")].toDouble(), 'f', 1).replace(QLatin1Char('.'), QLatin1Char(','))
            << ';' << t[QStringLiteral("movingMin")].toInt() << ';' << t[QStringLiteral("maxKmh")].toInt() << '\n';
    }
    return file;
}

void TripLog::clear()
{
    m_trips = QJsonArray();
    save();
    emit changed();
}

void TripLog::carData(double consSinceStart, double tankPct, double odoKm, double tempC, double consLong, double kmh)
{
    if (!m_enabled) return;
    if (m_active) {
        if (consSinceStart >= 0) m_cons = consSinceStart;
        if (tankPct >= 0) { if (m_tankFrom < 0) m_tankFrom = tankPct; m_tankTo = tankPct; }
        if (odoKm >= 0) { if (m_odoFrom < 0) m_odoFrom = odoKm; m_odoTo = odoKm; }
        if (tempC > -999) m_temp = tempC;
    }
    // History: once a minute
    if (m_sampleClock.isValid() && m_sampleClock.elapsed() < 60000) return;
    m_sampleClock.start();
    QJsonObject o;
    o[QStringLiteral("t")] = QDateTime::currentDateTime().toString(Qt::ISODate);
    if (tankPct >= 0) o[QStringLiteral("tank")] = qRound(tankPct * 10) / 10.0;
    if (tempC > -999) o[QStringLiteral("temp")] = tempC;
    if (consLong > 0) o[QStringLiteral("consLong")] = qRound(consLong * 10) / 10.0;
    if (consSinceStart >= 0) o[QStringLiteral("cons")] = qRound(consSinceStart * 10) / 10.0;
    if (kmh >= 0) o[QStringLiteral("kmh")] = qRound(kmh);
    if (odoKm >= 0) o[QStringLiteral("odo")] = odoKm;
    if (o.size() <= 1) return;
    if (m_samples.isEmpty()) { // load once
        QFile f(samplesPath());
        if (f.open(QIODevice::ReadOnly)) m_samples = QJsonDocument::fromJson(f.readAll()).array();
    }
    m_samples.append(o);
    while (m_samples.size() > 20000) m_samples.removeFirst(); // ~1 year of daily driving
    if (m_samples.size() % 5 == 0) saveSamples();
}

QString TripLog::samplesPath() const
{
    return QFileInfo(path()).absolutePath() + QStringLiteral("/samples.json");
}

void TripLog::saveSamples()
{
    QDir().mkpath(QFileInfo(samplesPath()).absolutePath());
    QSaveFile f(samplesPath());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(m_samples).toJson(QJsonDocument::Compact));
    f.commit();
}

QVariantList TripLog::samples(int days) const
{
    QJsonArray all = m_samples;
    if (all.isEmpty()) {
        QFile f(samplesPath());
        if (f.open(QIODevice::ReadOnly)) all = QJsonDocument::fromJson(f.readAll()).array();
    }
    const QDateTime from = QDateTime::currentDateTime().addDays(-days);
    QVariantList out;
    for (const QJsonValue &v : all) {
        const QJsonObject o = v.toObject();
        const QDateTime t = QDateTime::fromString(o.value(QStringLiteral("t")).toString(), Qt::ISODate);
        if (!t.isValid() || t < from) continue;
        QVariantMap m = o.toVariantMap();
        m.insert(QStringLiteral("ms"), double(t.toMSecsSinceEpoch()));
        out.append(m);
    }
    return out;
}

void TripLog::driving(int hardBrakes, int hardAccels, int kickdowns, double maxLatG)
{
    if (!m_active) return;
    m_brakes = hardBrakes;
    m_accels = hardAccels;
    m_kicks = kickdowns;
    m_latG = maxLatG;
}

QVariantMap TripLog::usualTrip(double lat, double lon, const QDateTime &now) const
{
    struct Group { double lat, lon; int count; QString name; QDateTime last; QList<int> minutes; };
    QVector<Group> groups;
    const bool weekend = now.date().dayOfWeek() >= 6;
    const int nowMin = now.time().hour() * 60 + now.time().minute();
    int candidates = 0;
    for (const QJsonValue &v : m_trips) {
        const QJsonObject t = v.toObject();
        const QDateTime st = QDateTime::fromString(t[QStringLiteral("start")].toString(), Qt::ISODate).toLocalTime();
        if (!st.isValid() || st.daysTo(now) > 60 || st > now) continue;
        if ((st.date().dayOfWeek() >= 6) != weekend) continue;
        const int m = st.time().hour() * 60 + st.time().minute();
        if (qAbs(m - nowMin) > 75) continue;
        if (!t.contains(QStringLiteral("fromLat")) || !t.contains(QStringLiteral("toLat"))) continue;
        if (distKm(lat, lon, t[QStringLiteral("fromLat")].toDouble(), t[QStringLiteral("fromLon")].toDouble()) > 0.5) continue;
        const double tla = t[QStringLiteral("toLat")].toDouble(), tlo = t[QStringLiteral("toLon")].toDouble();
        if (distKm(lat, lon, tla, tlo) < 1.0) continue; // round trips
        ++candidates;
        int gi = -1;
        for (int i = 0; i < groups.size(); ++i)
            if (distKm(groups[i].lat, groups[i].lon, tla, tlo) <= 0.4) { gi = i; break; }
        if (gi < 0) { groups.append({tla, tlo, 0, QString(), QDateTime(), {}}); gi = groups.size() - 1; }
        Group &g = groups[gi];
        ++g.count;
        g.minutes << m;
        if (!g.last.isValid() || st > g.last) {
            g.last = st;
            // the name the user navigated to, else the place found for the end
            const QString n = !t[QStringLiteral("dest")].toString().isEmpty() ? t[QStringLiteral("dest")].toString()
                                                                              : t[QStringLiteral("to")].toString();
            if (!n.isEmpty()) g.name = n;
            g.lat = tla;
            g.lon = tlo;
        }
    }
    const Group *best = nullptr;
    for (const Group &g : groups)
        if (!best || g.count > best->count) best = &g;
    QVariantMap out;
    if (!best || best->count < 3 || best->count * 2 < candidates) return out;
    QList<int> mins = best->minutes;
    std::sort(mins.begin(), mins.end());
    const int med = mins[mins.size() / 2];
    out.insert(QStringLiteral("name"), best->name.isEmpty() ? QStringLiteral("dein übliches Ziel") : best->name);
    out.insert(QStringLiteral("lat"), best->lat);
    out.insert(QStringLiteral("lon"), best->lon);
    out.insert(QStringLiteral("count"), best->count);
    out.insert(QStringLiteral("usual"), QStringLiteral("%1:%2").arg(med / 60).arg(med % 60, 2, 10, QLatin1Char('0')));
    return out;
}

double TripLog::averageConsumption() const
{
    double sum = 0, km = 0;
    for (const QJsonValue &v : m_trips) {
        const QJsonObject t = v.toObject();
        const double c = t.value(QStringLiteral("cons")).toDouble(-1), k = t.value(QStringLiteral("km")).toDouble();
        if (c > 0 && k > 0) { sum += c * k; km += k; }
    }
    return km > 0 ? sum / km : -1;
}

int TripLog::score(const QJsonObject &t, double avgCons, QString *tip, QVariantMap *parts)
{
    const double km = t.value(QStringLiteral("km")).toDouble();
    const double cons = t.value(QStringLiteral("cons")).toDouble(-1);
    if (km < 0.5 || cons <= 0) return -1;
    // 1. consumption against the own average (same car, same roads)
    const double ratio = avgCons > 0 ? cons / avgCons : 1.0;
    const double pCons = qBound(0.0, 50.0 * (1.4 - ratio) / 0.8, 50.0);
    // 2. smoothness: hard braking / accelerating / kickdown per 10 km
    double pSmooth = 22; // unknown: a bit below full
    double events = -1;
    if (t.contains(QStringLiteral("brakes"))) {
        events = (t.value(QStringLiteral("brakes")).toInt() + t.value(QStringLiteral("accels")).toInt()
                  + t.value(QStringLiteral("kicks")).toInt()) / km * 10.0;
        pSmooth = qBound(0.0, 30.0 * (1.0 - events / 6.0), 30.0);
    }
    // 3. profile: average speed 40..90 best; stop-and-go and very fast cost; short = cold engine
    const int min = t.value(QStringLiteral("movingMin")).toInt();
    const double avg = min > 0 ? km * 60.0 / min : 50;
    double pProf = avg < 40 ? 10.0 + 10.0 * qBound(0.0, (avg - 15.0) / 25.0, 1.0)
                 : avg <= 90 ? 20.0 : qMax(5.0, 20.0 - (avg - 90.0) * 0.3);
    if (km < 3) pProf -= 5.0 * (3 - km) / 3; // engine never warm
    pProf = qMax(0.0, pProf);
    if (parts) {
        parts->insert(QStringLiteral("cons"), qRound(pCons));
        parts->insert(QStringLiteral("smooth"), qRound(pSmooth));
        parts->insert(QStringLiteral("profile"), qRound(pProf));
    }
    if (tip) {
        const double lCons = (50 - pCons) / 50, lSmooth = (30 - pSmooth) / 30, lProf = (20 - pProf) / 20;
        if (lCons < 0.25 && lSmooth < 0.25 && lProf < 0.25) *tip = QStringLiteral("Sehr effizient gefahren");
        else if (lSmooth >= lCons && lSmooth >= lProf)
            *tip = QStringLiteral("Vorausschauender fahren: weniger starkes Bremsen und Gasgeben");
        else if (lCons >= lProf)
            *tip = QStringLiteral("Verbrauch %1 % über deinem Schnitt").arg(qRound((ratio - 1) * 100));
        else if (avg > 90) *tip = QStringLiteral("Etwas langsamer spart am meisten (Ø %1 km/h)").arg(qRound(avg));
        else if (km < 3) *tip = QStringLiteral("Kurzstrecke: der Motor wird nicht warm");
        else *tip = QStringLiteral("Viel Stop-and-go (Ø %1 km/h)").arg(qRound(avg));
    }
    return qRound(pCons + pSmooth + pProf);
}

QJsonObject TripLog::current() const
{
    QJsonObject t;
    if (!m_active) return t;
    const double km = m_haveWheel ? m_wheelKm : m_gpsKm;
    const qint64 moving = m_haveWheel ? m_movingMs : m_start.msecsTo(QDateTime::currentDateTime());
    t[QStringLiteral("start")] = m_start.toString(Qt::ISODate);
    t[QStringLiteral("km")] = km;
    t[QStringLiteral("movingMin")] = moving > 0 ? qMax(1, int(qRound(moving / 60000.0))) : 0;
    t[QStringLiteral("minutes")] = qMax(1, int(m_start.secsTo(QDateTime::currentDateTime()) / 60));
    t[QStringLiteral("maxKmh")] = qRound(m_maxKmh);
    if (m_cons >= 0) t[QStringLiteral("cons")] = m_cons;
    if (m_tankFrom >= 0) { t[QStringLiteral("tankFrom")] = m_tankFrom; t[QStringLiteral("tankTo")] = m_tankTo; }
    if (m_brakes >= 0) {
        t[QStringLiteral("brakes")] = m_brakes;
        t[QStringLiteral("accels")] = m_accels;
        t[QStringLiteral("kicks")] = m_kicks;
        t[QStringLiteral("latG")] = m_latG;
    }
    if (!m_dest.isEmpty()) t[QStringLiteral("dest")] = m_dest;
    return t;
}
