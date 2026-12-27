#include "services.h"

#include <QElapsedTimer>
#include <QHash>
#include <QMap>
#include <QTcpSocket>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QUrlQuery>
#include <QTimer>
#include <QNetworkAccessManager>
#include <QNetworkConfigurationManager>
#include <QNetworkReply>
#include <QPointer>
#include <QSettings>
#include <QVariantMap>

namespace Services {

namespace {
struct Info { const char *key; const char *title; const char *online; const char *offline; };
const Info kInfo[Count] = {
    {"routing", "Route und Spuren", "https://valhalla1.openstreetmap.de", "http://127.0.0.1:8553"},
    {"search", "Adresssuche", "https://photon.komoot.io/api/", "http://127.0.0.1:8553/v1/search"},
    {"places", "Ortsnamen (Fahrten, Wetter)", "https://photon.komoot.io/reverse", ""},
    {"map", "Karte", "https://tiles.openfreemap.org/planet", "http://127.0.0.1:8553"},
    {"labels", "Ortsschilder auf der Karte", "https://overpass-api.de/api/interpreter", ""},
    {"weather", "Wetter", "https://api.open-meteo.com/v1/forecast", ""},
    {"radio", "Radiosender", "https://all.api.radio-browser.info", ""},
    {"traffic", "Verkehr (TomTom)", "https://api.tomtom.com/traffic/services/5/incidentDetails", ""},
    {"fuel", "Spritpreise (E-Control, Österreich)", "https://api.e-control.at/sprit/1.0", ""},
    {"terrain", "Geländedaten (Hangschatten)", "https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png", ""},
    {"warnings", "Unwetterwarnungen (GeoSphere, Österreich)", "https://warnungen.zamg.at/wsapp/api/getWarningsForCoords", ""},
    {"video", "Video (Piped, YouTube) – Test", "https://pipedapi.kavin.rocks", ""},
    {"speedcams", "Blitzer (OpenStreetMap)", "https://overpass-api.de/api/interpreter", ""},
    {"restareas", "Rastplätze (OpenStreetMap)", "https://overpass-api.de/api/interpreter", ""},
    {"covers", "Cover fürs Autoradio (iTunes-Suche)", "https://itunes.apple.com/search", ""},
    {"radionow", "Liedtitel fürs Autoradio (Internetstream des Senders)", "https://all.api.radio-browser.info", ""},
};

// overpass-api.de is two machines; the name leads to either, and often only one of them is
// overloaded (502). Checked 2026-12: other public servers (private.coffee, kumi.systems,
// openstreetmap.fr) had no working database or did not answer.
const char *const kOverpassMirrors[] = {"https://z.overpass-api.de/api/interpreter", "https://lz4.overpass-api.de/api/interpreter"};
bool isOverpass(Kind k) { return k == Labels || k == SpeedCams || k == RestAreas; }

int rawMode(Kind k)
{
    return QSettings().value(QStringLiteral("svc/%1/mode").arg(key(k)), int(Auto)).toInt();
}
} // namespace

QString key(Kind k) { return QString::fromLatin1(kInfo[k].key); }
QString title(Kind k) { return QString::fromUtf8(kInfo[k].title); }
bool hasOffline(Kind k) { return *kInfo[k].offline; }
QString defaultOnline(Kind k) { return QString::fromLatin1(kInfo[k].online); }
QString defaultOffline(Kind k) { return QString::fromLatin1(kInfo[k].offline); }

bool offlineOnly() { return QSettings().value(QStringLiteral("svc/offlineOnly"), false).toBool(); }

Mode mode(Kind k)
{
    int m = rawMode(k);
    if (m < Auto || m > Off) m = Auto;
    if (!hasOffline(k) && m == Offline) m = Auto;
    if (m == Custom && QSettings().value(QStringLiteral("svc/%1/url").arg(key(k))).toString().trimmed().isEmpty()) m = Auto;
    if (offlineOnly()) { // the own address stays allowed: the user typed it
        if (m == Online) m = hasOffline(k) ? Offline : Off;
        else if (m == Auto) m = hasOffline(k) ? Offline : Off;
    }
    return Mode(m);
}

bool enabled(Kind k) { return mode(k) != Off; }
bool allowOffline(Kind k) { const Mode m = mode(k); return hasOffline(k) && (m == Auto || m == Offline); }
bool allowOnline(Kind k) { const Mode m = mode(k); return m == Auto || m == Online || m == Custom; }

QString onlineUrl(Kind k, const char *envVar)
{
    if (rawMode(k) == Custom) {
        const QString u = QSettings().value(QStringLiteral("svc/%1/url").arg(key(k))).toString().trimmed();
        if (!u.isEmpty()) return u;
    }
    if (envVar) {
        const QString env = QString::fromLocal8Bit(qgetenv(envVar));
        if (!env.isEmpty()) return env;
    }
    return defaultOnline(k);
}

QString offlineUrl(Kind k, const char *envVar)
{
    if (envVar) {
        const QString env = QString::fromLocal8Bit(qgetenv(envVar));
        if (!env.isEmpty()) return env;
    }
    return defaultOffline(k);
}

QVariantList describe()
{
    QVariantList out;
    QSettings st;
    for (int i = 0; i < Count; ++i) {
        const Kind k = Kind(i);
        QVariantMap m;
        m.insert(QStringLiteral("key"), key(k));
        m.insert(QStringLiteral("title"), title(k));
        m.insert(QStringLiteral("mode"), st.value(QStringLiteral("svc/%1/mode").arg(key(k)), int(Auto)).toInt());
        m.insert(QStringLiteral("url"), st.value(QStringLiteral("svc/%1/url").arg(key(k))).toString());
        m.insert(QStringLiteral("hasOffline"), hasOffline(k));
        m.insert(QStringLiteral("customAllowed"), k != Map);
        m.insert(QStringLiteral("defaultOnline"), defaultOnline(k));
        m.insert(QStringLiteral("fallback"), isOverpass(k) ? QStringLiteral("z.overpass-api.de, lz4.overpass-api.de") : QString());
        out.append(m);
    }
    return out;
}

QString probeUrl(Kind k)
{
    const Mode m = mode(k);
    if (m == Off) return QString();
    if (m == Offline) {
        if (k == Routing) return QStringLiteral("http://127.0.0.1:8553/v2/route");
        if (k == Map) return QStringLiteral("http://127.0.0.1:8553/v1/mbgl/tile?z=0&x=0&y=0");
        return defaultOffline(k);
    }
    // environment overrides: the same as the clients use (tests)
    static const char *kEnv[] = {nullptr, "SAILAUTO_PHOTON_URL", "SAILAUTO_REVERSE_URL", "SAILAUTO_TILEJSON_URL",
                                 "SAILAUTO_OVERPASS_URL", "SAILAUTO_WEATHER_URL", "SAILAUTO_RADIO_URL", "SAILAUTO_TRAFFIC_URL",
                                 "SAILAUTO_FUEL_URL", "SAILAUTO_TERRAIN_URL", "SAILAUTO_WARN_URL", "SAILAUTO_PIPED_URL",
                                 "SAILAUTO_OVERPASS_URL", "SAILAUTO_OVERPASS_URL", "SAILAUTO_COVER_URL", "SAILAUTO_RADIO_URL"};
    static_assert(sizeof(kEnv) / sizeof(*kEnv) == Count, "one per service");
    QString u = isOverpass(k) ? overpassServers(k).first() : onlineUrl(k, k == Routing ? "SAILAUTO_STATUS_URL" : kEnv[k]);
    if (k == Routing && rawMode(k) != Custom && qgetenv("SAILAUTO_STATUS_URL").isEmpty()) u += QStringLiteral("/status");
    if (k == Search) u += QStringLiteral("?q=Berlin&limit=1");
    if (k == Places) u += QStringLiteral("?lat=52.52&lon=13.40");
    if (k == Weather) u += QStringLiteral("?latitude=52.5&longitude=13.4&current=temperature_2m");
    if (k == Radio || k == RadioNow) u += QStringLiteral("/json/stats");
    if (k == Video) u += QStringLiteral("/trending?region=AT");
    if (k == Covers) u += QStringLiteral("?term=test&entity=song&limit=1");
    if (isOverpass(k)) u += QStringLiteral("?data=%5Bout%3Ajson%5D%3Bnode(47.0%2C9.5%2C47.001%2C9.501)%3Bout%3B");
    if (k == Warnings) u += QStringLiteral("?lat=48.21&lon=16.37&lang=de");
    if (k == Fuel) u += QStringLiteral("/search/gas-stations/by-address?latitude=48.2&longitude=16.37&fuelType=DIE&includeClosed=false");
    if (k == Terrain) u.replace(QStringLiteral("{z}"), QStringLiteral("0")).replace(QStringLiteral("{x}"), QStringLiteral("0")).replace(QStringLiteral("{y}"), QStringLiteral("0"));
    return u;
}

QStringList overpassServers(Kind k)
{
    if (rawMode(k) == Custom) return QStringList() << onlineUrl(k);
    const QString env = QString::fromLocal8Bit(qgetenv("SAILAUTO_OVERPASS_URL")); // tests: "a,b"
    if (!env.isEmpty()) return env.split(QLatin1Char(','));
    QStringList l(defaultOnline(k));
    for (const char *m : kOverpassMirrors) l << QString::fromLatin1(m);
    return l;
}

namespace {
QString overpassGood;        // the further server that helped out last goes first ...
QElapsedTimer overpassSince; // ... for half an hour, then the main one gets another chance
int overpassFails = 0;       // rounds in a row without any answer

void overpassTry(QNetworkAccessManager *net, Rank rank, QStringList servers, const QString &query, QObject *context,
                 const std::function<void(const QJsonArray &, const QString &)> &done)
{
    const QString server = servers.takeFirst();
    QUrl url(server);
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("data"), query);
    url.setQuery(q);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    QNetworkReply *r = watch(net->get(req), rank, 20000);
    QObject::connect(r, &QNetworkReply::finished, context, [=]() {
        r->deleteLater();
        const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
        QString err;
        if (r->error() != QNetworkReply::NoError) err = errorText(r);
        else if (!o.value(QStringLiteral("elements")).isArray()) err = QStringLiteral("unlesbare Antwort");
        // too busy to finish: HTTP 200, a remark and few or no elements - not "there is nothing here"
        else if (o.value(QStringLiteral("remark")).toString().contains(QLatin1String("runtime error"))) err = QStringLiteral("Server überlastet");
        if (err.isEmpty()) {
            if (server != overpassGood) {
                overpassGood = server;
                overpassSince.start();
            }
            overpassFails = 0;
            done(o.value(QStringLiteral("elements")).toArray(), QString());
        } else if (!servers.isEmpty()) {
            overpassTry(net, rank, servers, query, context, done);
        } else {
            ++overpassFails;
            done(QJsonArray(), err);
        }
    });
}
} // namespace

int overpassPauseMs() { return 60000 << qBound(0, overpassFails - 1, 4); }

void overpass(QNetworkAccessManager *net, Kind k, const QString &query, QObject *context,
              std::function<void(const QJsonArray &, const QString &)> done)
{
    QStringList servers = overpassServers(k);
    if (overpassSince.isValid() && overpassSince.elapsed() < 30 * 60 * 1000 && servers.removeOne(overpassGood))
        servers.prepend(overpassGood);
    overpassTry(net, k == RestAreas ? Urgent : Normal, servers, query, context, done);
}

QString errorText(QNetworkReply *r)
{
    const int http = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (http > 0) return QStringLiteral("HTTP %1").arg(http);
    switch (r->error()) {
    case QNetworkReply::NoError: return QString();
    case QNetworkReply::ConnectionRefusedError: return QStringLiteral("Verbindung abgelehnt");
    case QNetworkReply::RemoteHostClosedError: return QStringLiteral("Verbindung vom Server geschlossen");
    case QNetworkReply::HostNotFoundError: return QStringLiteral("Server nicht gefunden");
    case QNetworkReply::TimeoutError: return QStringLiteral("Zeitüberschreitung");
    case QNetworkReply::OperationCanceledError: return QStringLiteral("abgebrochen (keine Antwort)");
    case QNetworkReply::SslHandshakeFailedError: return QStringLiteral("SSL-Fehler");
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError: return QStringLiteral("kein Netz");
    default: return QStringLiteral("Netzwerkfehler %1").arg(int(r->error()));
    }
}

namespace {
QList<QPointer<QNetworkAccessManager>> &allNets()
{
    static QList<QPointer<QNetworkAccessManager>> l;
    return l;
}
bool deadConnection(QNetworkReply::NetworkError e)
{
    return e == QNetworkReply::TimeoutError || e == QNetworkReply::OperationCanceledError
           || e == QNetworkReply::RemoteHostClosedError || e == QNetworkReply::TemporaryNetworkFailureError
           || e == QNetworkReply::NetworkSessionFailedError || e == QNetworkReply::UnknownNetworkError
           || e == QNetworkReply::HostNotFoundError;
}
// clearAccessCache() also kills what is still running: the reply then never finishes, the caller
// only sees its own time-out. So flush when the manager is idle; else with the next reply.
void flush(QNetworkAccessManager *n)
{
    bool busy = false;
    for (QNetworkReply *r : n->findChildren<QNetworkReply *>(QString(), Qt::FindDirectChildrenOnly))
        busy = busy || r->isRunning();
    n->setProperty("stale", busy);
    if (!busy) n->clearAccessCache();
}
} // namespace

void networkChanged()
{
    QList<QPointer<QNetworkAccessManager>> &l = allNets();
    for (int i = l.size() - 1; i >= 0; --i) {
        if (!l[i]) { l.removeAt(i); continue; }
        flush(l[i]);
    }
}

void diagnose(const QString &host, QObject *context, std::function<void(const QString &)> report)
{
    static QHash<QString, QElapsedTimer> lastFor; // per host: weather must not use up the search's turn
    QElapsedTimer &last = lastFor[host];
    if (last.isValid() && last.elapsed() < 4 * 60 * 1000) return;
    last.start();
    QNetworkConfigurationManager mgr;
    int active = 0;
    QStringList bearers;
    for (const QNetworkConfiguration &c : mgr.allConfigurations(QNetworkConfiguration::Active))
        if (c.type() == QNetworkConfiguration::InternetAccessPoint || c.type() == QNetworkConfiguration::ServiceNetwork) {
            ++active;
            bearers << c.bearerTypeName();
        }
    const QString head = QStringLiteral("Netz-Diagnose: %1, aktive Zugänge %2 (%3)")
                             .arg(mgr.isOnline() ? QStringLiteral("online") : QStringLiteral("offline"))
                             .arg(active).arg(bearers.isEmpty() ? QStringLiteral("-") : bearers.join(QLatin1Char('/')));
    // one socket does both: hostFound() when the name is resolved, then connected(). (The lambda form of
    // QHostInfo::lookupHost() needs Qt 5.9, the phone has 5.6.)
    auto *sock = new QTcpSocket(context);
    auto *t = new QTimer(sock);
    t->setSingleShot(true);
    QElapsedTimer clock;
    clock.start();
    auto done = [=](const QString &text) {
        if (!sock->property("done").isNull()) return;
        sock->setProperty("done", true);
        t->stop();
        report(head + QStringLiteral(", ") + text);
        sock->abort();
        sock->deleteLater();
    };
    auto dns = [=]() {
        const QVariant v = sock->property("dns");
        return v.isNull() ? QStringLiteral("%1 noch nicht aufgelöst").arg(host)
                          : QStringLiteral("%1 in %2 ms aufgelöst").arg(host).arg(v.toLongLong());
    };
    QObject::connect(sock, &QTcpSocket::hostFound, sock, [=]() { sock->setProperty("dns", clock.elapsed()); });
    QObject::connect(sock, &QTcpSocket::connected, sock, [=]() {
        done(dns() + QStringLiteral(", TCP-Verbindung (%1) nach %2 ms")
                         .arg(sock->peerAddress().protocol() == QAbstractSocket::IPv6Protocol ? QStringLiteral("IPv6") : QStringLiteral("IPv4"))
                         .arg(clock.elapsed()));
    });
    QObject::connect(sock, static_cast<void (QAbstractSocket::*)(QAbstractSocket::SocketError)>(&QAbstractSocket::error), sock, [=]() {
        done(dns() + QStringLiteral(", Fehler nach %1 ms (%2)").arg(clock.elapsed()).arg(sock->errorString().left(40)));
    });
    QObject::connect(t, &QTimer::timeout, sock, [=]() { done(dns() + QStringLiteral(", keine Verbindung in 8 s")); });
    t->start(8000);
    sock->connectToHost(host, 443);
}

namespace {
const char *const kUrlEnv[] = {"SAILAUTO_ROUTE_ONLINE_URL", "SAILAUTO_PHOTON_URL", "SAILAUTO_REVERSE_URL", "SAILAUTO_TILEJSON_URL",
                               nullptr, "SAILAUTO_WEATHER_URL", "SAILAUTO_RADIO_URL", "SAILAUTO_TRAFFIC_URL",
                               "SAILAUTO_FUEL_URL", "SAILAUTO_TERRAIN_URL", "SAILAUTO_WARN_URL", "SAILAUTO_PIPED_URL",
                               nullptr, nullptr, "SAILAUTO_COVER_URL", "SAILAUTO_RADIO_URL"};
struct Stat { int all = 0, failed = 0, cancelled = 0; };
QMap<QString, Stat> stats;
QHash<QString, QString> statNames; // host -> service, looked up once per drive

QString statName(const QString &host)
{
    const auto it = statNames.constFind(host);
    if (it != statNames.constEnd()) return it.value();
    QString name = QStringLiteral("Sonstige");
    if (host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1")) name = QStringLiteral("OSM Scout");
    for (int k = Count - 1; k >= 0; --k) {
        if (isOverpass(Kind(k))) {
            for (const QString &s : overpassServers(Kind(k)))
                if (QUrl(s).host() == host) name = QStringLiteral("Overpass");
        } else if (QUrl(onlineUrl(Kind(k), kUrlEnv[k])).host() == host) {
            name = title(Kind(k));
        }
    }
    statNames.insert(host, name);
    return name;
}

void count(QNetworkReply *r)
{
    Stat &s = stats[statName(r->request().url().host())];
    ++s.all;
    // our own time limit, or an answer nobody needs any more
    if (r->error() == QNetworkReply::OperationCanceledError) ++s.cancelled;
    else if (r->error() != QNetworkReply::NoError) ++s.failed;
}
} // namespace

QString takeStats()
{
    int all = 0;
    QStringList bad;
    for (auto it = stats.constBegin(); it != stats.constEnd(); ++it) {
        all += it->all;
        if (it->failed || it->cancelled)
            bad << QStringLiteral("%1 %2 Fehler + %3 abgebrochen von %4").arg(it.key()).arg(it->failed).arg(it->cancelled).arg(it->all);
    }
    stats.clear();
    statNames.clear();
    return QStringLiteral("%1 Anfragen; ").arg(all) + (bad.isEmpty() ? QStringLiteral("alle gut") : bad.join(QStringLiteral(", ")));
}

namespace {
bool slowMobile = false;
QElapsedTimer slowSince; // a map tile took very long: weak for a minute
QList<QPointer<QNetworkReply>> underWay[3];

int running(Rank rank)
{
    QList<QPointer<QNetworkReply>> &l = underWay[rank];
    for (int i = l.size() - 1; i >= 0; --i)
        if (!l[i] || !l[i]->isRunning()) l.removeAt(i);
    return l.size();
}
// OSM Scout Server on the phone itself: takes nothing from the mobile link
bool onPhone(const QUrl &u) { return u.port() == 8553 && u.host() == QLatin1String("127.0.0.1"); }
} // namespace

bool weak() { return slowMobile || (slowSince.isValid() && slowSince.elapsed() < 60000); }
void setSlowMobile(bool slow) { slowMobile = slow; }

bool mustWait(Rank rank)
{
    if (rank == Urgent) return false;
    if (running(Urgent) > 0) return true;
    return rank == Picture && weak() && (running(Normal) > 0 || running(Picture) >= 2);
}

bool yielded(const QNetworkReply *r) { return r->property("yielded").toBool(); }

QNetworkReply *watch(QNetworkReply *r, Rank rank, int ms)
{
    auto *quiet = new QTimer(r);
    quiet->setSingleShot(true);
    auto giveUp = [r]() { if (r->isRunning()) r->abort(); };
    QObject::connect(quiet, &QTimer::timeout, r, giveUp);
    QObject::connect(r, &QNetworkReply::downloadProgress, quiet, [quiet, ms]() { quiet->start(ms); });
    QObject::connect(r, &QNetworkReply::finished, quiet, &QTimer::stop);
    quiet->start(ms);
    QTimer::singleShot(4 * ms, r, giveUp);
    if (onPhone(r->request().url())) return r;
    underWay[rank].append(r);
    if (rank == Picture) {
        QElapsedTimer t;
        t.start();
        QObject::connect(r, &QNetworkReply::finished, r, [r, t]() {
            const bool late = r->error() == QNetworkReply::NoError ? t.elapsed() > 6000
                                                                   : r->error() == QNetworkReply::OperationCanceledError && !yielded(r);
            if (late) slowSince.start();
            else if (r->error() == QNetworkReply::NoError && t.elapsed() < 2000) slowSince.invalidate();
        });
    }
    if (rank == Urgent && weak()) {
        const QList<QPointer<QNetworkReply>> pictures = underWay[Picture];
        for (const QPointer<QNetworkReply> &p : pictures)
            if (p && p->isRunning()) {
                p->setProperty("yielded", true);
                p->abort();
            }
    }
    return r;
}

QNetworkAccessManager *newNet(QObject *parent)
{
    // one watcher for the whole app: connman tells when the network changes
    static QNetworkConfigurationManager *watch = nullptr;
    if (!watch) {
        watch = new QNetworkConfigurationManager();
        QObject::connect(watch, &QNetworkConfigurationManager::onlineStateChanged, [](bool) { networkChanged(); });
        QObject::connect(watch, &QNetworkConfigurationManager::configurationChanged,
                         [](const QNetworkConfiguration &c) {
            if (c.state() & QNetworkConfiguration::Active) networkChanged(); // a network came up (or went)
        });
        QObject::connect(watch, &QNetworkConfigurationManager::configurationRemoved, [](const QNetworkConfiguration &) { networkChanged(); });
    }
    QNetworkAccessManager *n = new QNetworkAccessManager(parent);
    allNets().append(n);
    QObject::connect(n, &QNetworkAccessManager::finished, n, [n](QNetworkReply *r) {
        count(r);
        // next request: a fresh connection
        if ((deadConnection(r->error()) && !yielded(r)) || n->property("stale").toBool()) flush(n);
    });
    return n;
}

} // namespace Services
