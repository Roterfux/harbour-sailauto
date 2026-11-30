#include "triplog.h"

#include "../net/services.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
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
    if (!m_net) m_net = new QNetworkAccessManager(this);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    QNetworkReply *r = m_net->get(req);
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
        m[QStringLiteral("facts")] = facts;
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
