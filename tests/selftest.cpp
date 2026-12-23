// Self-test of every network service on the "Dienste" page: the real client class asks a fake
// server in this process, and the test checks what came out of the answer. CI runs it before
// each RPM build.
//   qmake CONFIG+=desktop CONFIG+=selftest ../harbour-sailauto.pro && make
//   ./sailauto-selftest           fake server, must pass
//   ./sailauto-selftest --live    are the real servers there? (report only)
#include <QtCore> // Qt first: the define below is for the two app headers only
#include <QtGui>
#define private public // rest areas need hours of driving, place names the raster map
#include "car/carwatch.h"
#include "nav/mapview.h"
#undef private
#include "diag/watchdog.h"
#include "media/ownplayer.h"
#include "media/piped.h"
#include "media/radioart.h"
#include "media/radionow.h"
#include "nav/fuelprices.h"
#include "nav/geosearch.h"
#include "nav/navigator.h"
#include "nav/speedcams.h"
#include "nav/speedlimit.h"
#include "nav/traffic.h"
#include "net/selftest.h"
#include "net/services.h"
#include "weather/weather.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QProcess>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrlQuery>
#include <csignal>
#include <cstdio>
#include <functional>

namespace {

QStringList hits;  // request paths the fake server saw
quint16 port = 0;
int failed = 0, passed = 0;

QByteArray json(const QJsonValue &v)
{
    return v.isArray() ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)
                       : QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact);
}
QByteArray j(const char *text) // JSON written with ' for "
{
    return QByteArray(text).replace('\'', '"');
}
QString base() { return QStringLiteral("http://127.0.0.1:%1").arg(port); }

QByteArray png(int w, int h, QRgb color)
{
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer b(&out);
    b.open(QIODevice::WriteOnly);
    img.save(&b, "PNG");
    return out;
}

QByteArray weather(const QString &query)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch() / 1000, h = now - now % 3600;
    QJsonArray t, v, one, m15t, m15p, dt, dv;
    for (int i = -3; i < 48; ++i) {
        t.append(double(h + i * 3600));
        v.append(7);
        one.append(1);
    }
    for (int i = 0; i < 12; ++i) {
        m15t.append(double(h + i * 900));
        m15p.append(0);
    }
    for (int i = 0; i < 7; ++i) {
        dt.append(double(now - now % 86400 + i * 86400));
        dv.append(3);
    }
    const QJsonObject cur{{"time", double(now)}, {"temperature_2m", 7.0}, {"weather_code", 61}, {"is_day", 1}};
    const QJsonObject hourly{{"time", t}, {"temperature_2m", v}, {"weather_code", one}, {"precipitation", one}, {"is_day", one},
                             {"wind_speed_10m", v}, {"apparent_temperature", v}, {"precipitation_probability", v}};
    const QJsonObject all{{"utc_offset_seconds", 0}, {"current", cur}, {"hourly", hourly},
                          {"minutely_15", QJsonObject{{"time", m15t}, {"precipitation", m15p}}},
                          {"daily", QJsonObject{{"time", dt}, {"weather_code", dv}, {"temperature_2m_max", dv}, {"temperature_2m_min", dv}}}};
    Q_UNUSED(query)
    return json(all);
}

// path (without query) and query of one request -> body; empty: 404
QByteArray answer(const QString &path, const QString &query)
{
    if (path == "/status") return j("{'version':'test'}");
    if (path == "/radio/json/stats") return j("{'stations':1}");
    if (path == "/piped/trending") return "[]";
    if (path == "/weather") return weather(query);
    if (path == "/reverse") return j("{'features':[{'properties':{'city':'Teststadt'}}]}");
    if (path == "/warn") {
        const QString end = QDateTime::currentDateTime().addDays(1).toString("dd.MM.yyyy HH:mm");
        const QString begin = QDateTime::currentDateTime().addSecs(-3600).toString("dd.MM.yyyy HH:mm");
        const QJsonObject w{{"warnid", 1}, {"warntypid", 4}, {"warnstufeid", 2}, {"begin", begin}, {"end", end}, {"text", "Glatteis"}};
        const QJsonArray list{QJsonObject{{"properties", w}}};
        return json(QJsonObject{{"properties", QJsonObject{{"warnings", list}}}});
    }
    if (path == "/photon")
        return j("{'features':[{'geometry':{'coordinates':[16.3,48.2]},'properties':{'name':'Online Gasse','city':'Wien'}}]}");
    if (path == "/scout") return j("[{'title':'Offline Gasse','admin_region':'Wien','lat':48.2,'lng':16.3}]");
    if (path == "/route") // one leg from (48.2, 16.3) north, polyline6
        return j("{'trip':{'summary':{'time':120},'legs':[{'shape':'_mcpzA_oxc^_ibE?_ibE?','maneuvers':["
                 "{'type':1,'instruction':'Los','begin_shape_index':0,'end_shape_index':1},"
                 "{'type':4,'instruction':'Ziel','begin_shape_index':2,'end_shape_index':2}]}]}}");
    if (path == "/trace") return j("{'edges':[{'speed_limit':70,'begin_shape_index':0,'end_shape_index':2}]}");
    if (path == "/traffic")
        return j("{'incidents':[{'geometry':{'type':'LineString','coordinates':[[16.3,48.201],[16.3,48.202]]},"
                 "'properties':{'iconCategory':6,'magnitudeOfDelay':2,'events':[{'description':'Stau'}],'length':100,'delay':60}}]}");
    if (path == "/fuel/search/gas-stations/by-address")
        return j("[{'name':'Teststation','location':{'latitude':48.21,'longitude':16.37},'open':true,"
                 "'prices':[{'fuelType':'DIE','amount':1.555}]}]");
    if (path == "/overpass-busy") return j("{'elements':[],'remark':'runtime error: Query timed out'}");
    if (path == "/overpass") {
        if (query.contains("speed_camera"))
            return j("{'elements':[{'type':'node','id':5,'lat':48.2,'lon':16.3,'tags':{'maxspeed':'50'}}]}");
        if (query.contains("rest_area"))
            return j("{'elements':[{'type':'node','lat':48.25,'lon':16.3,'tags':{'highway':'services','name':'Test'}}]}");
        return j("{'elements':[{'type':'node','lat':48.2,'lon':16.3,'tags':{'place':'town','name':'Testdorf'}}]}");
    }
    if (path == "/radio/json/stations/search")
        return json(QJsonArray{QJsonObject{{"name", "Testradio"}, {"url_resolved", base() + "/stream"}, {"favicon", base() + "/logo.png"}}});
    if (path == "/logo.png") return png(64, 64, qRgb(200, 30, 30));
    if (path == "/cover")
        return json(QJsonObject{{"results", QJsonArray{QJsonObject{{"artworkUrl100", base() + "/art.png"}, {"trackTimeMillis", 180000}}}}});
    if (path.startsWith("/art")) return png(100, 100, qRgb(30, 30, 200));
    if (path == "/piped/search")
        return j("{'items':[{'type':'stream','url':'/watch?v=abc','title':'Testvideo','uploaderName':'x','duration':60}]}");
    if (path == "/tilejson") return json(QJsonObject{{"tiles", QJsonArray{base() + "/vt/{z}/{x}/{y}"}}});
    if (path.startsWith("/vt/")) return QByteArray("\x1a\x00", 2); // an empty vector tile
    if (path.startsWith("/terrain/")) return png(256, 256, qRgb(128, 0, 0));
    return QByteArray();
}

// No way out: whatever a class asks elsewhere (air quality has a fixed address) ends at the
// fake server too, which has no tunnel for it. A test run must not depend on the internet.
class OnlyLocal : public QNetworkProxyFactory
{
    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery &q) override
    {
        if (q.peerHostName() == "127.0.0.1") return {QNetworkProxy(QNetworkProxy::NoProxy)};
        return {QNetworkProxy(QNetworkProxy::HttpProxy, "127.0.0.1", port)};
    }
};

void serve(QTcpServer &server)
{
    QObject::connect(&server, &QTcpServer::newConnection, [&server]() {
        QTcpSocket *s = server.nextPendingConnection();
        QObject::connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
        QObject::connect(s, &QTcpSocket::readyRead, [s]() {
            const QByteArray head = s->peek(65536);
            const int end = head.indexOf("\r\n\r\n");
            if (end < 0) return;
            int length = 0;
            const int cl = head.toLower().indexOf("content-length:");
            if (cl > 0 && cl < end) length = head.mid(cl + 15, head.indexOf('\r', cl) - cl - 15).trimmed().toInt();
            if (head.size() < end + 4 + length) return;
            s->readAll();
            const QByteArray target = head.split(' ').value(1);
            const QString path = QString::fromLatin1(target).section('?', 0, 0);
            const QString query = QUrl::fromPercentEncoding(target.mid(path.size() + 1));
            hits << path;
            QByteArray body, extra;
            if (path == "/stream") { // internet radio with a title
                QByteArray meta = "StreamTitle='Band - Testlied';";
                while (meta.size() % 16) meta += '\0';
                body = QByteArray(16, 'x') + char(meta.size() / 16) + meta + QByteArray(16, 'x');
                extra = "icy-metaint: 16\r\n";
            } else {
                body = answer(path, query);
            }
            s->write(QByteArray(body.isEmpty() ? "HTTP/1.1 404 Not Found\r\n" : "HTTP/1.1 200 OK\r\n") + extra
                     + "Connection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
            s->disconnectFromHost();
        });
    });
}

bool wait(const std::function<bool()> &done, int ms = 8000)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 50);
    return done();
}

void check(const char *name, bool ok, const QString &detail = QString())
{
    ok ? ++passed : ++failed;
    std::printf("%s  %-28s %s\n", ok ? "OK  " : "FAIL", name, qPrintable(detail));
    std::fflush(stdout);
}

bool hit(const QString &prefix)
{
    for (const QString &h : hits)
        if (h.startsWith(prefix)) return true;
    return false;
}

void run()
{
    const double lat = 48.2, lon = 16.3;
    QObject owner;

    { // weather, place names, warnings
        WeatherClient w;
        w.setPosition(lat, lon);
        wait([&] { return w.data().valid && !w.data().place.isEmpty() && w.data().warningsKnown; });
        check("Wetter", w.data().valid && qRound(w.data().temp) == 7 && w.data().days.size() == 7);
        check("Ortsnamen", w.data().place == "Teststadt");
        check("Unwetterwarnungen", w.data().warnings.size() == 1 && w.data().warnings[0].level == 2);
    }
    { // address search: OSM Scout Server, then online
        GeoSearch g;
        QStringList got;
        QObject::connect(&g, &GeoSearch::finished, &owner, [&](const QString &, const QVector<GeoResult> &r, const QString &e) {
            got << (r.isEmpty() ? e : r.first().title);
        });
        g.search("gasse");
        wait([&] { return got.size() == 1; });
        check("Adresssuche offline", got.value(0) == "Offline Gasse", got.value(0));
        qputenv("SAILAUTO_GEOCODER_URL", "http://127.0.0.1:9/scout"); // nothing listens: online
        g.search("gasse");
        wait([&] { return got.size() == 2; });
        check("Adresssuche online", got.value(1) == "Online Gasse", got.value(1));
    }
    { // route and speed limit
        Navigator n;
        n.setDestination("Ziel", lat + 0.002, lon);
        n.updatePosition(lat, lon, 0, 10);
        wait([&] { return n.shape().size() >= 3; });
        check("Route", n.shape().size() == 3, QString::number(n.shape().size()) + " Punkte");
        SpeedLimit s;
        s.setRoute(n.shape());
        s.updatePosition(lat, lon, 10);
        wait([&] { return s.limit() == 70; });
        check("Tempolimit", s.limit() == 70);
        n.stop();
    }
    {
        TrafficService t;
        t.setKey("test");
        t.setRoute(QVector<QPointF>{QPointF(lat, lon), QPointF(lat + 0.01, lon)});
        wait([&] { return !t.ahead().isEmpty(); });
        check("Verkehr", t.ahead().size() == 1 && t.ahead()[0].text == "Stau");
    }
    {
        FuelPrices f;
        QVector<FuelStation> got;
        bool done = false;
        QObject::connect(&f, &FuelPrices::found, &owner, [&](const QVector<FuelStation> &s, const QString &) { got = s; done = true; });
        f.search(48.2, 16.37, "DIE");
        wait([&] { return done; });
        check("Spritpreise", got.size() == 1 && qAbs(got[0].price - 1.555) < 0.001);
    }
    {
        SpeedCams c;
        c.update(lat, lon);
        wait([&] { return !c.cams().isEmpty(); });
        check("Blitzer", c.cams().size() == 1 && c.cams()[0].maxspeed == 50);
    }
    {
        CarWatch c;
        QString text;
        QObject::connect(&c, &CarWatch::alert, &owner, [&](const QString &, const QString &t, int) { text = t; });
        c.findRestArea(lat, lon, 0);
        wait([&] { return !text.isEmpty(); });
        check("Rastplätze", text.contains("Test"), text);
    }
    { // radio station search and logos
        OwnPlayer p;
        QVector<RadioStation> got;
        bool done = false;
        QObject::connect(&p, &OwnPlayer::stationsFound, &owner, [&](const QVector<RadioStation> &s, const QString &) { got = s; done = true; });
        p.searchStations("test");
        wait([&] { return done; });
        check("Radiosender", got.size() == 1 && got[0].name == "Testradio");
    }
    RadioArt::Station st;
    st.fullName = "Testradio";
    {
        RadioArt a;
        a.logo(st);
        wait([&] { return !a.logo(st).isNull(); });
        check("Radiosender-Logo", !a.logo(st).isNull());
        a.want(st, "Band", "Testlied");
        wait([&] { return a.kind() == "cover"; });
        check("Cover", a.kind() == "cover" && a.durationMs() == 180000, a.kind());
    }
    {
        RadioNow r;
        r.follow(st);
        wait([&] { return !r.title().isEmpty(); });
        check("Liedtitel aus dem Stream", r.artist() == "Band" && r.title() == "Testlied");
        r.follow(RadioArt::Station());
    }
    {
        PipedClient p;
        QVector<VideoItem> got;
        bool done = false;
        QObject::connect(&p, &PipedClient::listReady, &owner, [&](const QVector<VideoItem> &v, const QString &) { got = v; done = true; });
        p.search("test");
        wait([&] { return done; });
        check("Video", got.size() == 1 && got[0].title == "Testvideo");
    }
    { // map, place names on it, terrain: fetched while painting
        MapView m;
        QStringList lines;
        QObject::connect(&m, &MapView::log, &owner, [&](const QString &l) { lines << l; });
        m.setHillshade(true);
        QImage img(800, 480, QImage::Format_RGB32);
        auto paint = [&] {
            m.updateFix(lat, lon, 0, 10);
            QPainter p(&img);
            m.paint(p, img.rect());
        };
        wait([&] { paint(); return hit("/vt/") && hit("/terrain/"); }, 15000);
        check("Karte", hit("/tilejson") && hit("/vt/"));
        m.fetchPlaces(lat, lon); // drawn over the raster map only
        wait([&] { return !m.m_places.isEmpty(); });
        check("Ortsschilder", m.m_places.size() == 1 && m.m_places[0].name == "Testdorf");
        check("Geländedaten", hit("/terrain/"));
    }
}

// Runs this program again as a child that ends in the given way, then reads what it left behind
QStringList afterRun(const QString &dir, const QString &how)
{
    const QString file = dir + "/" + how + "/letzter-lauf.txt";
    QProcess p;
    p.start(QCoreApplication::applicationFilePath(), {"--end", how, file});
    p.waitForFinished(20000);
    return Watchdog(file).lastRun();
}

void watchdog()
{
    QTemporaryDir dir;
    {
        Watchdog w(dir.path() + "/run.txt");
        QStringList lines;
        QObject::connect(&w, &Watchdog::log, [&](const QString &l) { lines << l; });
        const auto stand = [&](int ms, const char *task) { // like a call that does not come back
            wait([] { return false; }, 250);
            lines.clear();
            {
                QScopedPointer<Watchdog::Task> t(task ? new Watchdog::Task(task) : nullptr);
                QThread::msleep(ulong(ms));
            }
            wait([] { return false; }, 250);
        };
        w.start();
        stand(200, "kurz");
        check("Hänger: 200 ms zählen nicht", lines.isEmpty(), lines.value(0));
        stand(900, "Player abfragen");
        check("Hänger: mit Aufgabe", lines.size() == 1 && lines[0].contains("ms bei: Player abfragen"), lines.value(0));
        stand(700, nullptr);
        check("Hänger: unbekannt mit Kette", lines.size() == 2 && lines[0].contains("unbekannt") && lines[1].contains("selftest+0x"),
              lines.value(0));
        w.stop();
        check("Hänger: Bilanz", w.summary().contains("Hänger 2, längster") && w.summary().contains("(Player abfragen)"), w.summary());
        stand(700, nullptr);
        check("Hänger: ohne Auto still", lines.isEmpty());
    }
    const QStringList crash = afterRun(dir.path(), "crash"), kill = afterRun(dir.path(), "kill"), hung = afterRun(dir.path(), "hung");
    check("Absturz: Spur", crash.value(1).contains("Signal 11") && crash.value(1).contains("bei: Testaufgabe")
                               && crash.value(2).contains("selftest+0x") && crash.size() > 4, crash.value(1));
    check("Absturz: in einem Nebenthread", afterRun(dir.path(), "thread").value(1).contains("Nebenthread"));
    check("Absturz: Stapel voll", afterRun(dir.path(), "overflow").value(1).contains("Signal 11"));
    check("Abgeschossen", kill.size() == 2 && kill[1].contains("vom System beendet"), kill.value(1));
    check("Abgeschossen beim Hängen", hung.value(1).contains("Hing seit") && hung.value(1).contains("Testaufgabe"), hung.value(1));
    check("Sauber beendet", afterRun(dir.path(), "clean").isEmpty());
}

int __attribute__((noinline)) overflow(int n) // endless recursion
{
    volatile char big[4096];
    big[n % 4096] = char(n);
    return n < 0 ? 0 : overflow(n + 1) + big[(n + 1) % 4096];
}

int endLike(const QString &how, const QString &file)
{
    Watchdog w(file);
    const Watchdog::Task t("Testaufgabe");
    volatile int *nowhere = nullptr;
    if (how == "crash") *nowhere = 1;
    if (how == "thread") {
        struct T : QThread { void run() override { volatile int *p = nullptr; *p = 1; } } t2;
        t2.start();
        t2.wait();
    }
    if (how == "overflow") return overflow(1);
    if (how == "kill") ::raise(SIGKILL);
    if (how == "hung") {
        w.start();
        QTimer::singleShot(200, [] { QThread::msleep(5600); ::raise(SIGKILL); });
        return QCoreApplication::exec();
    }
    return 0;
}

// Overpass: the second server takes over when the first is gone, too busy or sends rubbish
void overpassFallback()
{
    struct { const char *name; QString servers; int cams; } cases[] = {
        {"Ersatz: Server weg", "http://127.0.0.1:9/x," + base() + "/overpass", 1},
        {"Ersatz: HTTP-Fehler", base() + "/nichts," + base() + "/overpass", 1},
        {"Ersatz: überlastet", base() + "/overpass-busy," + base() + "/overpass", 1},
        {"Ersatz: alle weg", base() + "/nichts," + base() + "/overpass-busy", 0}};
    for (const auto &c : cases) {
        qputenv("SAILAUTO_OVERPASS_URL", c.servers.toLatin1());
        SpeedCams s;
        QStringList lines;
        QObject::connect(&s, &SpeedCams::log, [&](const QString &l) { lines << l; });
        s.update(48.2, 16.3);
        wait([&] { return !lines.isEmpty(); });
        check(c.name, s.cams().size() == c.cams && lines.size() == 1, lines.value(0));
    }
    const int after1 = Services::overpassPauseMs();
    {
        SpeedCams s;
        bool done = false;
        QObject::connect(&s, &SpeedCams::log, [&](const QString &) { done = true; });
        s.update(48.2, 16.3);
        wait([&] { return done; });
    }
    check("Ersatz: Pausen wachsen", after1 == 60000 && Services::overpassPauseMs() == 120000);
    // the one that helped is asked first now
    qputenv("SAILAUTO_OVERPASS_URL", (base() + "/nichts," + base() + "/overpass").toLatin1());
    hits.clear();
    SpeedCams s;
    s.update(48.2, 16.3);
    wait([&] { return !s.cams().isEmpty(); });
    check("Ersatz: merkt sich den guten", s.cams().size() == 1 && !hit("/nichts"));
    // left like this for appSelfTest(): it has to use the second one as well
}

// The self-test of the "Dienste" page itself, against the same server
void appSelfTest()
{
    SelfTest t;
    QStringList bad;
    QString summary;
    QObject::connect(&t, &SelfTest::result, [&](const QString &key, bool ok, const QString &text) {
        if (!ok) bad << key + ": " + text;
    });
    QObject::connect(&t, &SelfTest::done, [&](const QString &s) { summary = s; });
    QSettings().setValue("traffic/key", "test");
    t.runAll();
    wait([&] { return !summary.isEmpty(); });
    check("Selbsttest in der App", bad.isEmpty() && summary.startsWith(QString::number(int(Services::Count)) + " in Ordnung"),
          summary + bad.join(", "));
    // and it must notice a wrong answer
    qputenv("SAILAUTO_FUEL_URL", (base() + "/nichts").toLatin1());
    qputenv("SAILAUTO_WEATHER_URL", (base() + "/reverse").toLatin1());
    summary.clear();
    bad.clear();
    t.runAll();
    wait([&] { return !summary.isEmpty(); });
    check("Selbsttest merkt Fehler", bad.size() == 2, bad.join(", "));
}

// Is every real server there? Any answer below HTTP 500 counts (no key: 401 / 403).
int live()
{
    QNetworkAccessManager net;
    int down = 0;
    for (int i = 0; i < Services::Count; ++i) {
        const Services::Kind k = Services::Kind(i);
        QNetworkRequest req{QUrl(Services::probeUrl(k))};
        req.setRawHeader("User-Agent", "SailAuto self-test");
        req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
        QNetworkReply *r = net.get(req);
        wait([r] { return r->isFinished(); }, 15000);
        if (!r->isFinished()) r->abort();
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = code > 0 && code < 500;
        if (!ok) ++down;
        std::printf("%s  %-12s %s\n", ok ? "OK  " : "WEG ", qPrintable(Services::key(k)),
                    qPrintable(code ? QStringLiteral("HTTP %1").arg(code) : Services::errorText(r)));
        if (!ok) std::printf("::warning::Dienst %s antwortet nicht\n", qPrintable(Services::key(k)));
        delete r;
    }
    // each Overpass server by itself, with the app's kind of question (speed cameras around Vienna)
    for (const QString &s : Services::overpassServers(Services::SpeedCams)) {
        QUrl url(s);
        QUrlQuery q;
        q.addQueryItem("data", "[out:json][timeout:25];node[\"highway\"=\"speed_camera\"](48.1,16.2,48.3,16.5);out body;");
        url.setQuery(q);
        QNetworkRequest req(url);
        req.setRawHeader("User-Agent", "SailAuto self-test");
        QElapsedTimer t;
        t.start();
        QNetworkReply *r = net.get(req);
        wait([r] { return r->isFinished(); }, 40000);
        if (!r->isFinished()) r->abort();
        const int n = QJsonDocument::fromJson(r->readAll()).object().value("elements").toArray().size();
        std::printf("%s  %s: %d Blitzer, HTTP %d, %lld ms\n", n ? "OK  " : "WEG ", qPrintable(url.host()), n,
                    r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), t.elapsed());
        delete r;
    }
    return down;
}

} // namespace

int main(int argc, char **argv)
{
    QTemporaryDir home; // no real settings, caches or trips
    qputenv("HOME", home.path().toLocal8Bit());
    for (const char *v : {"XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME"}) qunsetenv(v);
    if (qgetenv("QT_QPA_PLATFORM").isEmpty()) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    app.setOrganizationName("selftest");
    app.setApplicationName("selftest");
    if (argc > 1 && QString(argv[1]) == "--live") return live() ? 1 : 0;
    if (argc > 3 && QString(argv[1]) == "--end") return endLike(argv[2], argv[3]);

    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) return 2;
    port = server.serverPort();
    serve(server);
    QNetworkProxyFactory::setApplicationProxyFactory(new OnlyLocal);
    const struct { const char *name, *path; } env[] = {
        {"SAILAUTO_WEATHER_URL", "/weather"}, {"SAILAUTO_REVERSE_URL", "/reverse"}, {"SAILAUTO_WARN_URL", "/warn"},
        {"SAILAUTO_PHOTON_URL", "/photon"}, {"SAILAUTO_GEOCODER_URL", "/scout"}, {"SAILAUTO_ROUTE_URL", "/route"},
        {"SAILAUTO_ROUTE_ONLINE_URL", "/route"}, {"SAILAUTO_TRACE_URL", "/trace"}, {"SAILAUTO_TRACE_ONLINE_URL", "/trace"},
        {"SAILAUTO_TRAFFIC_URL", "/traffic"}, {"SAILAUTO_FUEL_URL", "/fuel"}, {"SAILAUTO_OVERPASS_URL", "/overpass"},
        {"SAILAUTO_RADIO_URL", "/radio"}, {"SAILAUTO_COVER_URL", "/cover"}, {"SAILAUTO_PIPED_URL", "/piped"},
        {"SAILAUTO_TILEJSON_URL", "/tilejson"}, {"SAILAUTO_STATUS_URL", "/status"}, {"SAILAUTO_TERRAIN_URL", "/terrain/{z}/{x}/{y}.png"}};
    for (const auto &e : env) qputenv(e.name, (base() + e.path).toLatin1());
    qunsetenv("SAILAUTO_VT_URL");
    QSettings().setValue("svc/map/mode", int(Services::Online)); // the offline map server is not faked
    watchdog();
    run();
    overpassFallback();
    const QString stats = Services::takeStats();
    check("Bilanz: Netz", stats.contains("Anfragen; ") && stats.contains(" Fehler + "), stats);
    appSelfTest();
    std::printf("Selbsttest: %d OK, %d FEHLER\n", passed, failed);
    return failed ? 1 : 0;
}
