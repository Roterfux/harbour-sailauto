#include "weather.h"

#include "../net/services.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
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
#include <QtMath>

namespace {
const char *kAirUrl = "https://air-quality-api.open-meteo.com/v1/air-quality";

QNetworkRequest makeRequest(const QUrl &url)
{
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto (Sailfish OS)");
    return req;
}

// With a time limit: a hanging reply would keep m_busy set and stop the weather for good
QNetworkReply *getTimed(QNetworkAccessManager *net, const QUrl &url)
{
    return Services::watch(net->get(makeRequest(url)), Services::Normal, 30000);
}

qint64 nowSecs() { return QDateTime::currentMSecsSinceEpoch() / 1000; }
QDateTime fromSecs(qint64 s) { return QDateTime::fromMSecsSinceEpoch(s * 1000); }
// Local time at the forecast place (Open-Meteo sends the offset)
QDateTime placeTime(qint64 s, int offset) { return QDateTime::fromMSecsSinceEpoch((s + offset) * 1000, Qt::UTC); }

bool isSnow(int c) { return (c >= 71 && c <= 77) || c == 85 || c == 86; }
bool isFreezing(int c) { return c == 56 || c == 57 || c == 66 || c == 67; }
bool isWet(int c) { return (c >= 51 && c <= 67) || (c >= 80 && c <= 82) || c >= 95; }

QString hhmm(const QDateTime &t) { return t.toLocalTime().toString(QStringLiteral("HH:mm")); }
QString hhmm(const QTime &t) { return t.toString(QStringLiteral("HH:mm")); }

double num(const QJsonArray &a, int i, double fallback = 0)
{
    if (i < 0 || i >= a.size() || a[i].isNull()) return fallback;
    return a[i].toDouble(fallback);
}

qint64 secsOf(const QJsonValue &v) // a number or a string with a number
{
    return v.isString() ? v.toString().toLongLong() : qint64(v.toDouble());
}
} // namespace

QString weatherWhen(const QDateTime &t)
{
    static const char *names[] = {"Mo", "Di", "Mi", "Do", "Fr", "Sa", "So"};
    const QDateTime l = t.toLocalTime();
    const qint64 days = QDate::currentDate().daysTo(l.date());
    const QString day = days == 0 ? QStringLiteral("heute") : days == 1 ? QStringLiteral("morgen")
                                  : QString::fromLatin1(names[(l.date().dayOfWeek() + 6) % 7]);
    return day + QLatin1Char(' ') + l.toString(QStringLiteral("HH:mm"));
}

QString WeatherWarning::title() const
{
    static const char *types[] = {"Warnung", "Sturm", "Regen", "Schnee", "Glatteis", "Gewitter", "Hitze", "Kälte"};
    static const char *levels[] = {"", "gelb", "orange", "rot"};
    const QString t = QString::fromUtf8(types[(type >= 1 && type <= 7) ? type : 0]);
    return level >= 1 && level <= 3 ? t + QStringLiteral(", ") + QString::fromLatin1(levels[level]) : t;
}

QString WeatherData::rainSentence() const
{
    const QString what = isSnow(code) || (temp <= 1 && !rain15.isEmpty()) ? QStringLiteral("Niederschlag") : QStringLiteral("Regen");
    if (rain15.isEmpty()) {
        for (const Hour &h : hours)
            if (h.prob >= 50) return QStringLiteral("%1 wahrscheinlich gegen %2 Uhr").arg(what).arg(h.hour);
        return QStringLiteral("Kein %1 in den nächsten Stunden erwartet").arg(what);
    }
    auto at = [this](int i) { return rain15Start.addSecs(i * 15 * 60); };
    int first = -1, strongest = -1;
    for (int i = 0; i < rain15.size(); ++i) {
        if (rain15[i] >= 0.05 && first < 0) first = i;
        if (rain15[i] >= 0.05 && (strongest < 0 || rain15[i] > rain15[strongest])) strongest = i;
    }
    if (first < 0) return QStringLiteral("Kein %1 in den nächsten 2 Stunden").arg(what);
    if (first == 0) {
        int end = -1;
        for (int i = 1; i < rain15.size(); ++i)
            if (rain15[i] < 0.05) { end = i; break; }
        return end < 0 ? QStringLiteral("%1 hält die nächsten 2 Stunden an").arg(what)
                       : QStringLiteral("%1 hört gegen %2 auf").arg(what, hhmm(at(end)));
    }
    QString s = QStringLiteral("%1 ab ca. %2").arg(what, hhmm(at(first)));
    if (strongest > first) s += QStringLiteral(", am stärksten um %1").arg(hhmm(at(strongest)));
    return s;
}

WeatherClient::WeatherClient(QObject *parent) : QObject(parent), m_net(Services::newNet(this))
{
    // one retry timer: each failure restarts it (no new chain per failed attempt)
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &WeatherClient::fetch);
}

void WeatherClient::setPosition(double lat, double lon)
{
    m_lat = lat;
    m_lon = lon;
    m_havePos = true;
    if (!m_data.valid) loadLast();
    const double moved = qAbs(lat - m_fetchedLat) + qAbs(lon - m_fetchedLon);
    if (!m_lastFetch.isValid() || m_lastFetch.elapsed() > 15 * 60 * 1000 || moved > 0.08) fetch();
}

void WeatherClient::fetch()
{
    if (m_busy || !m_havePos || !Services::enabled(Services::Weather)) return;
    if (Services::mustWait(Services::Normal)) {
        if (!m_retry.isActive()) m_retry.start(3000);
        return;
    }
    m_busy = true;
    m_lastFetch.start();
    // Round: ~10 km is plenty for weather and keeps the exact position private.
    const double lat = qRound(m_lat * 10) / 10.0, lon = qRound(m_lon * 10) / 10.0;
    m_fetchedLat = m_lat;
    m_fetchedLon = m_lon;
    const QString base = Services::onlineUrl(Services::Weather, "SAILAUTO_WEATHER_URL");
    const QUrl url(base + QStringLiteral("?latitude=%1&longitude=%2"
        "&current=temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,is_day,wind_speed_10m,"
        "wind_gusts_10m,wind_direction_10m,pressure_msl,precipitation"
        "&hourly=temperature_2m,apparent_temperature,weather_code,precipitation_probability,precipitation,is_day,"
        "visibility,dew_point_2m,uv_index,pressure_msl"
        "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,sunrise,sunset"
        "&minutely_15=precipitation&forecast_minutely_15=12"
        "&timezone=auto&timeformat=unixtime&past_hours=3&forecast_days=7").arg(lat).arg(lon));
    QNetworkReply *r = getTimed(m_net, url);
    connect(r, &QNetworkReply::finished, this, [this, r, lat, lon]() {
        r->deleteLater();
        m_busy = false;
        m_retry.stop();
        if (r->error() != QNetworkReply::NoError) {
            emit log(QStringLiteral("Wetter: nicht geladen (%1), neuer Versuch in 1 min").arg(Services::errorText(r)));
            // Qt keeps a broken network session after a network change (mobile <-> WLAN): start fresh
            // also after a time-out: in the car the phone went from WLAN to mobile data, the old
            // connection of this manager hangs ("Socket operation timed out" every minute)
            const QNetworkReply::NetworkError e = r->error();
            if (e == QNetworkReply::NetworkSessionFailedError || e == QNetworkReply::UnknownNetworkError
                || e == QNetworkReply::TimeoutError || e == QNetworkReply::OperationCanceledError
                || e == QNetworkReply::TemporaryNetworkFailureError || e == QNetworkReply::RemoteHostClosedError
                || e == QNetworkReply::HostNotFoundError) {
                m_net->deleteLater();
                m_net = Services::newNet(this);
            }
            m_retry.start(60000);
            Services::diagnose(QStringLiteral("api.open-meteo.com"), this, [this](const QString &t) { emit log(t); });
            return;
        }
        const QByteArray body = r->readAll();
        if (!parse(body, QDateTime::currentDateTime())) {
            emit log(QStringLiteral("Wetter: unerwartete Antwort"));
            return;
        }
        saveLast(body, lat, lon);
        // Place name for the page (Photon reverse geocoding, same rounded position)
        reverseName(m_fetchedLat, m_fetchedLon, [this](const QString &name) {
            if (!name.isEmpty() && name != m_data.place) { m_data.place = name; emit changed(); }
        });
        fetchModels(lat, lon);
        fetchAir(lat, lon);
        fetchWarnings();
        if (!m_logged) {
            m_logged = true;
            emit log(QStringLiteral("Wetter: %1 °C, %2").arg(qRound(m_data.temp)).arg(describe(m_data.code)));
        }
        emit changed();
        // A running route: its weather gets old too
        if (!m_routeIn.isEmpty() && (!m_routeClock.isValid() || m_routeClock.elapsed() > 15 * 60 * 1000)) fetchRoute();
    });
}

bool WeatherClient::parse(const QByteArray &json, const QDateTime &when)
{
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    const QJsonObject cur = o.value(QStringLiteral("current")).toObject();
    if (cur.isEmpty()) return false;
    const int off = o.value(QStringLiteral("utc_offset_seconds")).toInt();
    WeatherData d;
    d.valid = true;
    d.fetched = when;
    const qint64 curT = secsOf(cur.value(QStringLiteral("time")));
    d.temp = cur.value(QStringLiteral("temperature_2m")).toDouble();
    d.code = cur.value(QStringLiteral("weather_code")).toInt();
    d.day = cur.value(QStringLiteral("is_day")).toInt(1) != 0;
    d.feels = cur.value(QStringLiteral("apparent_temperature")).toDouble(-999);
    d.humidity = cur.value(QStringLiteral("relative_humidity_2m")).toDouble(-1);
    d.wind = cur.value(QStringLiteral("wind_speed_10m")).toDouble(-1);
    d.gusts = cur.value(QStringLiteral("wind_gusts_10m")).toDouble(-1);
    d.windDir = cur.value(QStringLiteral("wind_direction_10m")).toDouble(-1);
    d.pressure = cur.value(QStringLiteral("pressure_msl")).toDouble(-1);
    const double precipNow = cur.value(QStringLiteral("precipitation")).toDouble();

    // Hours: index of the current hour, 3 hours back for the pressure trend
    const QJsonObject h = o.value(QStringLiteral("hourly")).toObject();
    const QJsonArray ht = h.value(QStringLiteral("time")).toArray();
    auto ha = [&h](const char *k) { return h.value(QString::fromLatin1(k)).toArray(); };
    const QJsonArray htemp = ha("temperature_2m"), hfeel = ha("apparent_temperature"), hcode = ha("weather_code"),
                     hprob = ha("precipitation_probability"), hrain = ha("precipitation"), hday = ha("is_day"),
                     hvis = ha("visibility"), hdew = ha("dew_point_2m"), huv = ha("uv_index"), hpres = ha("pressure_msl");
    int nowIdx = -1;
    for (int i = 0; i < ht.size(); ++i)
        if (secsOf(ht[i]) <= curT) nowIdx = i;
    if (nowIdx >= 0) {
        d.visibility = num(hvis, nowIdx, -1);
        d.dew = num(hdew, nowIdx, -999);
        d.uv = num(huv, nowIdx, -1);
        if (nowIdx >= 3 && d.pressure > 0) d.pressureTrend = d.pressure - num(hpres, nowIdx - 3, d.pressure);
    }
    for (int i = qMax(0, nowIdx); i < ht.size() && d.hours24.size() < 25; ++i) {
        const QDateTime lt = placeTime(secsOf(ht[i]), off);
        WeatherData::Hour hr{lt.time().hour(), num(htemp, i), int(num(hcode, i))};
        hr.feels = num(hfeel, i, hr.temp);
        hr.prob = int(num(hprob, i));
        hr.rain = num(hrain, i);
        hr.day = num(hday, i, 1) != 0;
        d.hours24.append(hr);
        if (i > nowIdx && d.hours.size() < 6) d.hours.append(hr);
    }
    // Rain in 15-minute steps (each value: the 15 minutes before its time)
    const QJsonObject m15 = o.value(QStringLiteral("minutely_15")).toObject();
    const QJsonArray mt = m15.value(QStringLiteral("time")).toArray();
    const QJsonArray mp = m15.value(QStringLiteral("precipitation")).toArray();
    for (int i = 0; i < mt.size() && d.rain15.size() < 8; ++i) {
        const qint64 t = secsOf(mt[i]);
        if (t <= curT) continue;
        if (d.rain15.isEmpty()) d.rain15Start = fromSecs(t - 15 * 60).time();
        d.rain15.append(num(mp, i));
    }
    // Days
    const QJsonObject dd = o.value(QStringLiteral("daily")).toObject();
    const QJsonArray dt = dd.value(QStringLiteral("time")).toArray();
    auto da = [&dd](const char *k) { return dd.value(QString::fromLatin1(k)).toArray(); };
    const QJsonArray dcode = da("weather_code"), dmax = da("temperature_2m_max"), dmin = da("temperature_2m_min"),
                     dprob = da("precipitation_probability_max"), drise = da("sunrise"), dset = da("sunset");
    for (int i = 0; i < dt.size() && i < 7; ++i) {
        WeatherData::Day day{placeTime(secsOf(dt[i]), off).date(), int(num(dcode, i)), num(dmax, i), num(dmin, i)};
        day.prob = int(num(dprob, i));
        d.days.append(day);
    }
    if (!drise.isEmpty()) d.sunrise = fromSecs(secsOf(drise[0])).time();
    if (!dset.isEmpty()) d.sunset = fromSecs(secsOf(dset[0])).time();
    // Keep what the other requests found until they answer again
    d.place = m_data.place;
    d.aqi = m_data.aqi;
    d.warnings = m_data.warnings;
    d.warningsKnown = m_data.warningsKnown;
    d.models = m_data.models;
    for (int i = 0; i < d.days.size(); ++i)
        for (const WeatherData::Day &old : m_data.days)
            if (old.date == d.days[i].date) d.days[i].agree = old.agree;
    m_data = d;
    if (precipNow > 0 && m_data.rain15.isEmpty()) m_data.rain15 = {precipNow / 4};
    deriveRoad();
    return true;
}

// The last answer stays on the phone: in the car the app often starts without a usable network
static QString lastFile() { return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/wetter.json"); }

void WeatherClient::saveLast(const QByteArray &json, double lat, double lon)
{
    QDir().mkpath(QFileInfo(lastFile()).path());
    QSaveFile f(lastFile());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QStringLiteral("%1 %2 %3\n").arg(nowSecs()).arg(lat).arg(lon).toLatin1() + json);
    f.commit();
}

void WeatherClient::loadLast()
{
    if (m_lastRead) return;
    m_lastRead = true;
    QFile f(lastFile());
    if (!f.open(QIODevice::ReadOnly)) return;
    const QList<QByteArray> head = f.readLine().trimmed().split(' ');
    const qint64 at = head.value(0).toLongLong(), age = nowSecs() - at;
    if (head.size() != 3 || age < 0 || age > 3 * 3600) return;
    if (qAbs(head[1].toDouble() - m_lat) > 0.3 || qAbs(head[2].toDouble() - m_lon) > 0.4) return; // ~30 km
    if (!parse(f.readAll(), fromSecs(at))) return;
    emit log(QStringLiteral("Wetter: letzte Daten von vor %1 min").arg(age / 60));
    emit changed();
}

void WeatherClient::deriveRoad()
{
    WeatherData &d = m_data;
    const bool wetNow = isWet(d.code) || isSnow(d.code) || (!d.rain15.isEmpty() && (d.rain15[0] >= 0.05 || (d.rain15.size() > 1 && d.rain15[1] >= 0.05)));
    const bool frostAir = d.humidity >= 92 && d.dew > -999 && d.temp - d.dew <= 1.5;
    bool iceWarning = false;
    for (const WeatherWarning &w : d.warnings)
        if (w.type == 4 && w.activeAt(QDateTime::currentDateTime())) iceWarning = true;
    if (iceWarning) d.road = QStringLiteral("Glatteis");
    else if (isFreezing(d.code) || (d.temp <= 1 && (wetNow || frostAir))) d.road = QStringLiteral("Glätte?");
    else if (isSnow(d.code)) d.road = QStringLiteral("Schnee");
    else if (wetNow) d.road = QStringLiteral("Nass");
    else d.road = QStringLiteral("Trocken");
    d.roadNote.clear();
    if (d.temp <= 0) {
        d.roadNote = QStringLiteral("Frost");
    } else {
        for (int i = 1; i < d.hours24.size(); ++i)
            if (d.hours24[i].temp <= 0) { d.roadNote = QStringLiteral("0° in %1 h").arg(i); break; }
        if (d.roadNote.isEmpty()) d.roadNote = QStringLiteral("kein Frost (24 h)");
    }
}

void WeatherClient::fetchModels(double lat, double lon)
{
    if (Services::weak()) return; // only a comparison
    if (Services::mode(Services::Weather) == Services::Custom) return; // own server: maybe no model choice
    const QUrl url(Services::onlineUrl(Services::Weather, "SAILAUTO_WEATHER_URL")
                   + QStringLiteral("?latitude=%1&longitude=%2&daily=temperature_2m_max,precipitation_sum"
                                    "&models=icon_seamless,ecmwf_ifs025,gfs_seamless&timezone=auto&timeformat=unixtime&forecast_days=7")
                         .arg(lat).arg(lon));
    QNetworkReply *r = getTimed(m_net, url);
    connect(r, &QNetworkReply::finished, this, [this, r]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) return;
        const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
        const QJsonObject dd = o.value(QStringLiteral("daily")).toObject();
        const int n = dd.value(QStringLiteral("time")).toArray().size();
        const QString tKey = QStringLiteral("temperature_2m_max_"), pKey = QStringLiteral("precipitation_sum_");
        QVector<QJsonArray> temps, rains;
        QStringList names;
        for (auto it = dd.constBegin(); it != dd.constEnd(); ++it) {
            if (!it.key().startsWith(tKey)) continue;
            const QString model = it.key().mid(tKey.size());
            names << model.section(QLatin1Char('_'), 0, 0).toUpper();
            temps << it.value().toArray();
            rains << dd.value(pKey + model).toArray();
        }
        if (temps.size() < 2) return;
        for (int i = 0; i < n && i < m_data.days.size(); ++i) {
            double tLo = 1e9, tHi = -1e9, rLo = 1e9, rHi = -1e9;
            int count = 0;
            for (int m = 0; m < temps.size(); ++m) {
                if (i >= temps[m].size() || temps[m][i].isNull()) continue;
                ++count;
                tLo = qMin(tLo, temps[m][i].toDouble());
                tHi = qMax(tHi, temps[m][i].toDouble());
                const double r = num(rains[m], i);
                rLo = qMin(rLo, r);
                rHi = qMax(rHi, r);
            }
            if (count < 2) continue;
            int agree = (tHi - tLo) <= 2.5 ? 0 : (tHi - tLo) <= 4.5 ? 1 : 2;
            if (rHi >= 3 && rLo < 0.5) agree = 2;                 // one says dry, one says wet
            else if (rHi >= 1 && rLo < 0.2) agree = qMax(agree, 1);
            m_data.days[i].agree = agree;
        }
        m_data.models = names;
        emit changed();
    });
}

void WeatherClient::fetchAir(double lat, double lon)
{
    if (Services::mode(Services::Weather) == Services::Custom) return;
    const QUrl url(QString::fromLatin1(kAirUrl) + QStringLiteral("?latitude=%1&longitude=%2&current=european_aqi").arg(lat).arg(lon));
    QNetworkReply *r = getTimed(m_net, url);
    connect(r, &QNetworkReply::finished, this, [this, r]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) return;
        const QJsonValue v = QJsonDocument::fromJson(r->readAll()).object().value(QStringLiteral("current")).toObject().value(QStringLiteral("european_aqi"));
        if (v.isDouble()) {
            m_data.aqi = v.toDouble();
            emit changed();
        }
    });
}

void WeatherClient::warningsFor(double lat, double lon, std::function<void(bool, const QVector<WeatherWarning> &, bool)> done)
{
    if (!Services::allowOnline(Services::Warnings)) {
        done(false, {}, false);
        return;
    }
    QUrl url(Services::onlineUrl(Services::Warnings, "SAILAUTO_WARN_URL"));
    QUrlQuery q;
    // ~1 km: the warnings are per municipality
    q.addQueryItem(QStringLiteral("lat"), QString::number(lat, 'f', 2));
    q.addQueryItem(QStringLiteral("lon"), QString::number(lon, 'f', 2));
    q.addQueryItem(QStringLiteral("lang"), QStringLiteral("de"));
    url.setQuery(q);
    QNetworkReply *r = getTimed(m_net, url);
    connect(r, &QNetworkReply::finished, this, [r, done]() {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (r->error() != QNetworkReply::NoError || status == 404) { // 404: no Austrian municipality there
            done(false, {}, status != 404);
            return;
        }
        const QJsonObject root = QJsonDocument::fromJson(r->readAll()).object();
        if (root.value(QStringLiteral("type")).toString() == QLatin1String("error")) {
            done(false, {}, false);
            return;
        }
        const QJsonArray arr = root.value(QStringLiteral("properties")).toObject().value(QStringLiteral("warnings")).toArray();
        QVector<WeatherWarning> out;
        const QDateTime now = QDateTime::currentDateTime();
        for (const QJsonValue &v : arr) {
            const QJsonObject p = v.toObject().value(QStringLiteral("properties")).toObject();
            WeatherWarning w;
            w.id = int(p.value(QStringLiteral("warnid")).toDouble());
            w.type = int(p.value(QStringLiteral("warntypid")).toDouble());
            w.level = int(p.value(QStringLiteral("warnstufeid")).toDouble());
            const QJsonObject raw = p.value(QStringLiteral("rawinfo")).toObject();
            const qint64 s = secsOf(raw.value(QStringLiteral("start"))), e = secsOf(raw.value(QStringLiteral("end")));
            if (s > 0 && e > 0) {
                w.start = fromSecs(s);
                w.end = fromSecs(e);
            } else { // fallback: local Vienna time as text
                w.start = QDateTime::fromString(p.value(QStringLiteral("begin")).toString(), QStringLiteral("dd.MM.yyyy HH:mm"));
                w.end = QDateTime::fromString(p.value(QStringLiteral("end")).toString(), QStringLiteral("dd.MM.yyyy HH:mm"));
            }
            w.text = p.value(QStringLiteral("text")).toString().simplified();
            w.impacts = p.value(QStringLiteral("auswirkungen")).toString().simplified();
            w.advice = p.value(QStringLiteral("empfehlungen")).toString().simplified();
            if (w.level < 1 || !w.end.isValid() || w.end < now) continue;
            out.append(w);
        }
        std::sort(out.begin(), out.end(), [](const WeatherWarning &a, const WeatherWarning &b) {
            return a.level != b.level ? a.level > b.level : a.start < b.start;
        });
        done(true, out, false);
    });
}

void WeatherClient::fetchWarnings()
{
    warningsFor(m_fetchedLat, m_fetchedLon, [this](bool known, const QVector<WeatherWarning> &ws, bool unreachable) {
        if (unreachable && m_data.warningsKnown) { // keep what was known, as long as it is in force
            const QDateTime now = QDateTime::currentDateTime();
            for (int i = m_data.warnings.size() - 1; i >= 0; --i)
                if (m_data.warnings[i].end < now) m_data.warnings.removeAt(i);
            deriveRoad();
            emit changed();
            return;
        }
        m_data.warningsKnown = known;
        m_data.warnings = ws;
        if (!m_warnLogged) {
            m_warnLogged = true;
            emit log(known ? QStringLiteral("Wetter: %1 Unwetterwarnung(en)").arg(ws.size())
                           : QStringLiteral("Wetter: keine Warnungen abrufbar (GeoSphere: nur Österreich)"));
        }
        for (const WeatherWarning &w : ws)
            if (!m_seenWarnings.contains(w.id)) {
                m_seenWarnings.insert(w.id);
                emit newWarning(w);
            }
        deriveRoad();
        emit changed();
    });
}

void WeatherClient::reverseName(double lat, double lon, std::function<void(const QString &)> done)
{
    static QHash<QString, QString> cache;
    const QString key = QString::number(lat, 'f', 2) + QLatin1Char(',') + QString::number(lon, 'f', 2);
    if (cache.contains(key)) {
        done(cache.value(key));
        return;
    }
    if (!Services::allowOnline(Services::Places)) {
        done(QString());
        return;
    }
    QUrl rev(Services::onlineUrl(Services::Places, "SAILAUTO_REVERSE_URL"));
    QUrlQuery rq;
    rq.addQueryItem(QStringLiteral("lat"), QString::number(lat, 'f', 2));
    rq.addQueryItem(QStringLiteral("lon"), QString::number(lon, 'f', 2));
    rq.addQueryItem(QStringLiteral("lang"), QStringLiteral("de"));
    rev.setQuery(rq);
    QNetworkReply *pr = getTimed(m_net, rev);
    connect(pr, &QNetworkReply::finished, this, [pr, key, done]() {
        pr->deleteLater();
        const QJsonArray fs = QJsonDocument::fromJson(pr->readAll()).object().value(QStringLiteral("features")).toArray();
        QString name;
        if (!fs.isEmpty()) {
            const QJsonObject p = fs.first().toObject().value(QStringLiteral("properties")).toObject();
            name = p.value(QStringLiteral("city")).toString();
            if (name.isEmpty()) name = p.value(QStringLiteral("name")).toString();
            cache.insert(key, name);
        }
        done(name);
    });
}

void WeatherClient::setRoute(const QVector<RouteSample> &pts, const QString &destTitle)
{
    if (pts.size() < 2) {
        clearRoute();
        return;
    }
    const bool newDest = m_routeIn.isEmpty() || qAbs(m_routeIn.last().lat - pts.last().lat) + qAbs(m_routeIn.last().lon - pts.last().lon) > 0.005;
    m_routeIn = pts;
    m_routeDest = destTitle.section(QLatin1Char(','), 0, 0).section(QStringLiteral(" · "), 0, 0).trimmed();
    // Re-routes come often: same destination, then at most every 10 minutes
    if (newDest || !m_routeClock.isValid() || m_routeClock.elapsed() > 10 * 60 * 1000) fetchRoute();
}

void WeatherClient::clearRoute()
{
    if (m_routeIn.isEmpty() && !m_route.valid) return;
    m_routeIn.clear();
    m_route = RouteWeather();
    ++m_routeGen;
    m_routeClock.invalidate();
    emit routeChanged();
}

void WeatherClient::fetchRoute()
{
    if (m_routeIn.size() < 2 || !Services::enabled(Services::Weather)) return;
    m_routeClock.start();
    const int gen = ++m_routeGen;
    const QVector<RouteSample> in = m_routeIn;
    QStringList lats, lons;
    for (const RouteSample &s : in) {
        lats << QString::number(qRound(s.lat * 10) / 10.0);
        lons << QString::number(qRound(s.lon * 10) / 10.0);
    }
    const QUrl url(Services::onlineUrl(Services::Weather, "SAILAUTO_WEATHER_URL")
                   + QStringLiteral("?latitude=%1&longitude=%2&hourly=temperature_2m,weather_code,precipitation,is_day,wind_speed_10m"
                                    "&timezone=GMT&timeformat=unixtime&forecast_days=2")
                         .arg(lats.join(QLatin1Char(',')), lons.join(QLatin1Char(','))));
    QNetworkReply *r = getTimed(m_net, url);
    connect(r, &QNetworkReply::finished, this, [this, r, gen, in]() {
        r->deleteLater();
        if (gen != m_routeGen) return;
        if (r->error() != QNetworkReply::NoError) {
            emit log(QStringLiteral("Wetter Route: nicht geladen (%1)").arg(Services::errorText(r)));
            m_routeClock.invalidate(); // try again with the next update
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(r->readAll());
        QJsonArray places;
        if (doc.isArray()) places = doc.array();
        else places.append(doc.object());
        if (places.size() != in.size()) {
            emit log(QStringLiteral("Wetter Route: unerwartete Antwort"));
            return;
        }
        const qint64 now = nowSecs();
        RouteWeather rw;
        rw.valid = true;
        for (int i = 0; i < in.size(); ++i) {
            const QJsonObject h = places[i].toObject().value(QStringLiteral("hourly")).toObject();
            const QJsonArray t = h.value(QStringLiteral("time")).toArray();
            RouteWeather::Point p;
            p.lat = in[i].lat;
            p.lon = in[i].lon;
            p.km = in[i].km;
            const qint64 eta = now + qint64(in[i].secs);
            p.eta = fromSecs(eta);
            int best = -1;
            for (int k = 0; k < t.size(); ++k) // hour that contains the arrival there
                if (secsOf(t[k]) <= eta) best = k;
            if (best < 0) best = 0;
            p.temp = num(h.value(QStringLiteral("temperature_2m")).toArray(), best);
            p.code = int(num(h.value(QStringLiteral("weather_code")).toArray(), best));
            p.rain = num(h.value(QStringLiteral("precipitation")).toArray(), best);
            p.wind = num(h.value(QStringLiteral("wind_speed_10m")).toArray(), best);
            p.day = num(h.value(QStringLiteral("is_day")).toArray(), best, 1) != 0;
            if (i == 0) p.place = m_data.place;
            if (i == in.size() - 1 && !m_routeDest.isEmpty()) p.place = m_routeDest;
            rw.points.append(p);
        }
        m_route = rw;
        finishRoute();
        if (!m_routeLogged) {
            m_routeLogged = true;
            emit log(QStringLiteral("Wetter Route: %1 Punkte, %2").arg(rw.points.size()).arg(m_route.hint));
        }
        // Names and warnings for the points; each answer updates the page
        for (int i = 0; i < m_route.points.size(); ++i) {
            const RouteWeather::Point &p = m_route.points[i];
            if (p.place.isEmpty() || i == 0)
                reverseName(p.lat, p.lon, [this, gen, i](const QString &name) {
                    if (gen != m_routeGen || i >= m_route.points.size() || name.isEmpty()) return;
                    if (i == m_route.points.size() - 1 && !m_routeDest.isEmpty()) return;
                    m_route.points[i].place = name;
                    finishRoute();
                });
            warningsFor(p.lat, p.lon, [this, gen, i](bool, const QVector<WeatherWarning> &ws, bool) {
                if (gen != m_routeGen || i >= m_route.points.size()) return;
                const QDateTime eta = m_route.points[i].eta;
                for (const WeatherWarning &w : ws)
                    if (w.activeAt(eta) && w.level > m_route.points[i].warning.level) m_route.points[i].warning = w;
                finishRoute();
            });
        }
    });
}

void WeatherClient::finishRoute()
{
    // The one thing worth knowing about the drive
    RouteWeather &rw = m_route;
    rw.hint.clear();
    rw.hintLevel = 0;
    auto name = [](const RouteWeather::Point &p) {
        return p.place.isEmpty() ? QStringLiteral("km %1").arg(qRound(p.km)) : p.place;
    };
    int bestScore = 0;
    for (const RouteWeather::Point &p : rw.points) {
        int score = 0;
        QString text;
        if (p.warning.level > 0) {
            score = 10 + p.warning.level;
            text = QStringLiteral("%1: %2 (Warnung) um %3").arg(name(p), p.warning.title(), hhmm(p.eta));
        } else if (isFreezing(p.code) || (p.temp <= 1 && (p.rain >= 0.1 || isSnow(p.code)))) {
            score = 8;
            text = QStringLiteral("%1: Glätte möglich um %2 (%3°)").arg(name(p), hhmm(p.eta)).arg(qRound(p.temp));
        } else if (isSnow(p.code)) {
            score = 7;
            text = QStringLiteral("%1: Schnee um %2").arg(name(p), hhmm(p.eta));
        } else if (p.code >= 95) {
            score = 6;
            text = QStringLiteral("%1: Gewitter um %2").arg(name(p), hhmm(p.eta));
        } else if (p.rain >= 2.5) {
            score = 5;
            text = QStringLiteral("%1: starker Regen um %2").arg(name(p), hhmm(p.eta));
        } else if (p.wind >= 60) {
            score = 4;
            text = QStringLiteral("%1: starker Wind um %2").arg(name(p), hhmm(p.eta));
        } else if (p.rain >= 0.3) {
            score = 2;
            text = QStringLiteral("%1: Regen um %2").arg(name(p), hhmm(p.eta));
        }
        if (score > bestScore) {
            bestScore = score;
            rw.hint = text;
        }
    }
    if (bestScore == 0) {
        bool wet = false;
        for (const RouteWeather::Point &p : rw.points)
            if (p.rain >= 0.1) wet = true;
        rw.hint = wet ? QStringLiteral("Nur etwas Niesel unterwegs") : QStringLiteral("Trocken bis zum Ziel");
    }
    rw.hintLevel = bestScore >= 8 ? 2 : bestScore >= 2 ? 1 : 0;
    emit routeChanged();
}

QString WeatherClient::describe(int c)
{
    if (c == 0) return QStringLiteral("klar");
    if (c == 1) return QStringLiteral("überwiegend klar");
    if (c == 2) return QStringLiteral("teilweise bewölkt");
    if (c == 3) return QStringLiteral("bedeckt");
    if (c == 45 || c == 48) return QStringLiteral("Nebel");
    if (c >= 51 && c <= 55) return QStringLiteral("Nieselregen");
    if (c == 56 || c == 57) return QStringLiteral("gefrierender Niesel");
    if (c >= 61 && c <= 65) return QStringLiteral("Regen");
    if (c == 66 || c == 67) return QStringLiteral("gefrierender Regen");
    if (c >= 71 && c <= 77) return QStringLiteral("Schnee");
    if (c >= 80 && c <= 82) return QStringLiteral("Regenschauer");
    if (c == 85 || c == 86) return QStringLiteral("Schneeschauer");
    if (c >= 95) return QStringLiteral("Gewitter");
    return QStringLiteral("Wetter %1").arg(c);
}
