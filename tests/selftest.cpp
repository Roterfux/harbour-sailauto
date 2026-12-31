// Self-test of every network service on the "Dienste" page: the real client class asks a fake
// server in this process, and the test checks what came out of the answer. CI runs it before
// each RPM build.
//   qmake CONFIG+=desktop CONFIG+=selftest ../harbour-sailauto.pro && make
//   ./sailauto-selftest           fake server, must pass
//   ./sailauto-selftest --live    are the real servers there? (report only)
#include <QtCore> // Qt first: the define below is for the two app headers only
#include <QtGui>
#define private public // rest areas need hours of driving, place names the raster map
#include "aap/usbaccessory.h"
#include "audio/audiotest.h"
#include "car/carwatch.h"
#include "car/obd.h"
#include "nav/mapview.h"
#include "nav/navigator.h"
#include "phone/phonestatus.h"
#undef private
#include "audio/arrival.h"
#include "diag/watchdog.h"
#include "media/mprisclient.h"
#include "media/ownplayer.h"
#include "media/piped.h"
#include "media/radioart.h"
#include "media/radionow.h"
#include "media/videoplayer.h"
#include "media/ytdlp.h"
#include "nav/fuelprices.h"
#include "nav/geosearch.h"
#include "nav/puremaps.h"
#include "nav/speedcams.h"
#include "nav/speedlimit.h"
#include "nav/traffic.h"
#include "nav/vehicles.h"
#include "ui/mdi.h"
#include "net/dbusasync.h"
#include "net/selftest.h"
#include "net/services.h"
#include "phone/callmonitor.h"
#include "phone/smssender.h"
#include "video/carscreen.h"
#include "weather/weather.h"

#include <QBuffer>
#include <QDBusMetaType>
#include <QDBusVirtualObject>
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

void registerFakeCodec(); // tests/fakecodec.cpp
bool fakeCodecUsedGraphicsMemory();
void fakeCodecReadMs(int ms);

struct PlaylistRow { QDBusObjectPath id; QString name, icon; }; // D-Bus (oss)
Q_DECLARE_METATYPE(PlaylistRow)
Q_DECLARE_METATYPE(QList<PlaylistRow>)
QDBusArgument &operator<<(QDBusArgument &a, const PlaylistRow &p) { a.beginStructure(); a << p.id << p.name << p.icon; a.endStructure(); return a; }
const QDBusArgument &operator>>(const QDBusArgument &a, PlaylistRow &p) { a.beginStructure(); a >> p.id >> p.name >> p.icon; a.endStructure(); return a; }

namespace {

QStringList hits;  // request paths the fake server saw
quint16 port = 0;
int failed = 0, passed = 0;
int throttle = 0;  // bytes per second for all connections together, like one weak mobile link; 0: full speed
QList<QPair<QPointer<QTcpSocket>, QByteArray>> line; // what still has to go over it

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

// The weak link: every open answer gets the same small share
void trickle()
{
    static double credit = 0;
    credit = throttle > 0 ? qMin(credit + throttle * 0.025, 1000.0) : 1e9;
    while (credit >= 1 && !line.isEmpty()) {
        auto one = line.takeFirst();
        if (!one.first || one.first->state() != QAbstractSocket::ConnectedState) continue; // given up
        const int n = throttle > 0 ? 50 : one.second.size();
        one.first->write(one.second.left(n));
        credit -= n;
        one.second.remove(0, n);
        if (one.second.isEmpty()) one.first->disconnectFromHost();
        else line.append(one);
    }
}

void serve(QTcpServer &server)
{
    auto *clock = new QTimer(&server);
    QObject::connect(clock, &QTimer::timeout, &trickle);
    clock->start(25);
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
            if (path == "/never") return;
            QByteArray body, extra;
            if (path == "/stream") { // internet radio with a title
                QByteArray meta = "StreamTitle='Band - Testlied';";
                while (meta.size() % 16) meta += '\0';
                body = QByteArray(16, 'x') + char(meta.size() / 16) + meta + QByteArray(16, 'x');
                extra = "icy-metaint: 16\r\n";
            } else {
                body = answer(path, query);
            }
            if (throttle > 0) { // as big as in real life
                if (path == "/photon") body += QByteArray(4000, ' ');
                else if (path.startsWith("/vt/")) body = QByteArray("\x1a\x00", 2).repeated(15000);
                else if (!body.isEmpty()) body += QByteArray(15000, ' ');
            }
            const QByteArray all = QByteArray(body.isEmpty() ? "HTTP/1.1 404 Not Found\r\n" : "HTTP/1.1 200 OK\r\n") + extra
                     + "Connection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
            if (throttle > 0) {
                line.append(qMakePair(QPointer<QTcpSocket>(s), all));
                return;
            }
            s->write(all);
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

int count(const QString &prefix)
{
    int n = 0;
    for (const QString &h : hits) n += h.startsWith(prefix);
    return n;
}

// Step 4 of docs/STABILITAET.md: on a weak mobile link the search comes first
void weakNet()
{
    const double lat = 47.0, lon = 15.0; // no tiles kept from there
    QObject owner;
    { // the phone's word for it
        PhoneStatus phone;
        PhoneState s;
        s.signal = 40;
        s.tech = "2G";
        phone.update(s);
        const bool slow = Services::weak();
        s.wifi = true; // 2G for calls, but the data go over WLAN
        phone.update(s);
        check("Netz: 2G erkannt", slow && !Services::weak());
    }
    { // time limit: only without progress
        QNetworkAccessManager *net = Services::newNet(&owner);
        auto ask = [&](const QString &path, qint64 *ms) {
            QElapsedTimer t;
            t.start();
            QNetworkReply *r = Services::watch(net->get(QNetworkRequest(QUrl(base() + path))), Services::Normal, 800);
            wait([&] { return r->isFinished(); });
            *ms = t.elapsed();
            r->deleteLater();
            return r->error();
        };
        qint64 slow = 0, never = 0;
        throttle = 10000;
        const auto e1 = ask("/warn", &slow);
        throttle = 0;
        const auto e2 = ask("/never", &never);
        check("Netz: langsam ist nicht tot", e1 == QNetworkReply::NoError && slow > 1000, QStringLiteral("%1 ms").arg(slow));
        check("Netz: ohne Antwort Schluss", e2 == QNetworkReply::OperationCanceledError && never > 700 && never < 2000, QStringLiteral("%1 ms").arg(never));
    }
    {
        throttle = 6000;
        Services::setSlowMobile(true);
        hits.clear();
        MapView m;
        SpeedCams cams;
        WeatherClient w;
        QImage img(800, 480, QImage::Format_RGB32);
        bool others = false;
        QTimer tick; // the app's own rhythm: position and picture
        QObject::connect(&tick, &QTimer::timeout, [&] {
            m.updateFix(lat, lon, 0, 10);
            QPainter p(&img);
            m.paint(p, img.rect());
            if (!others) return;
            w.setPosition(lat, lon);
            cams.update(lat, lon);
        });
        tick.start(100);
        wait([&] { return hit("/vt/"); });
        wait([] { return false; }, 500);
        const int tiles = count("/vt/");
        check("Schwaches Netz: Kacheln", tiles >= 1 && tiles <= 2, QStringLiteral("%1 zugleich").arg(tiles));
        GeoSearch g;
        QString got;
        QObject::connect(&g, &GeoSearch::finished, &owner, [&](const QString &, const QVector<GeoResult> &r, const QString &e) {
            got = r.isEmpty() ? e : r.first().title;
        });
        QElapsedTimer t;
        t.start();
        g.search("gasse");
        others = true;
        wait([&] { return !got.isEmpty(); }, 25000);
        const bool before = hit("/weather") || hit("/overpass");
        check("Schwaches Netz: Suche", got == "Online Gasse" && t.elapsed() < 4000, QStringLiteral("%1 nach %2 ms").arg(got).arg(t.elapsed()));
        check("Schwaches Netz: Rest wartet", !before);
        throttle = 60000;
        wait([&] { return w.data().valid && !cams.cams().isEmpty(); }, 12000);
        check("Schwaches Netz: Rest kommt nach", w.data().valid && cams.cams().size() == 1);
        const int then = count("/vt/");
        Services::setSlowMobile(false);
        throttle = 0;
        wait([&] { return count("/vt/") > then; });
        check("Schwaches Netz: Karte kommt nach", count("/vt/") > then);
    }
    line.clear();
    { // the last good data stay, with their time
        WeatherClient w;
        w.setPosition(lat, lon);
        wait([&] { return w.data().valid && w.data().warnings.size() == 1; });
        const QByteArray weatherUrl = qgetenv("SAILAUTO_WEATHER_URL"), warnUrl = qgetenv("SAILAUTO_WARN_URL");
        qputenv("SAILAUTO_WARN_URL", "http://127.0.0.1:9/x");
        hits.clear();
        w.setPosition(lat + 0.1, lon);
        wait([&] { return hit("/weather"); });
        wait([] { return false; }, 700);
        check("Ohne Netz: Warnungen bleiben", w.data().warnings.size() == 1);
        qputenv("SAILAUTO_WEATHER_URL", "http://127.0.0.1:9/x");
        WeatherClient next; // the app starts again without internet
        next.setPosition(lat + 0.1, lon);
        wait([] { return false; }, 300);
        check("Ohne Netz: letztes Wetter", next.data().valid && qRound(next.data().temp) == 7 && next.data().fetched.isValid());
        WeatherClient far;
        far.setPosition(lat + 3, lon);
        check("Ohne Netz: nur von hier", !far.data().valid);
        qputenv("SAILAUTO_WEATHER_URL", weatherUrl);
        qputenv("SAILAUTO_WARN_URL", warnUrl);
    }
    { // no route: not again with every position
        const QByteArray url = qgetenv("SAILAUTO_ROUTE_URL"), online = qgetenv("SAILAUTO_ROUTE_ONLINE_URL");
        qputenv("SAILAUTO_ROUTE_URL", (base() + "/nichts").toLatin1());
        qputenv("SAILAUTO_ROUTE_ONLINE_URL", (base() + "/nichts").toLatin1());
        hits.clear();
        Navigator n;
        n.setDestination("Fern", lat, lon);
        QTimer fix;
        QObject::connect(&fix, &QTimer::timeout, [&] { n.updatePosition(lat - 0.1, lon, 0, 10); });
        fix.start(100);
        wait([] { return false; }, 2000);
        check("Ohne Netz: Route mit Pause", count("/nichts") >= 1 && count("/nichts") <= 2, QStringLiteral("%1 Anfragen in 2 s").arg(count("/nichts")));
        n.stop();
        qputenv("SAILAUTO_ROUTE_URL", url);
        qputenv("SAILAUTO_ROUTE_ONLINE_URL", online);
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

// ---- The other programs on the phone (players, calls, Pure Maps, BlueZ ...) ----
const char *const kPeers[] = {"org.mpris.MediaPlayer2.neu", "org.mpris.MediaPlayer2.alt", "org.nemomobile.voicecall",
                              "io.github.rinigus.PureMaps", "org.ofono", "net.connman", "org.bluez",
                              "org.freedesktop.Telepathy.AccountManager"};

// Plays all of them. "alt" only knows Get, as some players do.
class Peer : public QDBusVirtualObject
{
public:
    explicit Peer(bool old) : old(old) {}
    const bool old;
    qlonglong position = 5000000;
    QString introspect(const QString &) const override { return QString(); }
    bool handleMessage(const QDBusMessage &m, const QDBusConnection &bus) override
    {
        const QString iface = m.arguments().value(0).toString(), name = m.arguments().value(1).toString();
        const auto answer = [&](const QVariant &v) { return bus.send(m.createReply(v)); };
        const QVariantMap play{{"PlaybackStatus", old ? "Paused" : "Playing"}, {"Position", QVariant::fromValue<qlonglong>(position)},
                               {"Metadata", QVariantMap{{"xesam:title", old ? "Altes Lied" : "Neues Lied"}, {"mpris:length", QVariant::fromValue<qlonglong>(200000000)},
                                                         {"mpris:trackid", QVariant::fromValue(QDBusObjectPath("/lied/1"))}}}};
        const QVariantMap root{{"Identity", old ? "Alt" : "Neu"}, {"DesktopEntry", old ? "harbour-alt" : "harbour-neu"},
                               {"SupportedUriSchemes", QStringList{"tunebridge"}}, {"HasTrackList", true}, {"CanQuit", !old}};
        const QVariantMap mpris = iface.endsWith(".Player") ? play : root;
        if (m.member() == "GetAll") {
            if (iface.startsWith("org.mpris")) return old ? bus.send(m.createErrorReply(QDBusError::UnknownMethod, "nur Get")) : answer(mpris);
            if (iface.endsWith("VoiceCallManager")) return answer(QVariantMap{{"voiceCalls", QStringList{"7"}}, {"providers", QStringList{"sim:cellular"}}});
            if (iface.endsWith("VoiceCall")) return answer(QVariantMap{{"status", 5}, {"lineId", "+431234567"}});
            return answer(QVariantMap{{"running", true}, {"hasRoute", true}, {"street", "Testweg"}});
        }
        if (m.member() == "Get" && iface.startsWith("org.mpris") && name != "Tracks")
            return mpris.contains(name) ? answer(QVariant::fromValue(QDBusVariant(mpris.value(name))))
                                        : bus.send(m.createErrorReply(QDBusError::InvalidArgs, "gibt es nicht"));
        const auto path = [](const char *p) { return QVariant::fromValue(QDBusObjectPath(p)); };
        if (m.member() == "Get" && name == "Tracks")
            return answer(QVariant::fromValue(QDBusVariant(QVariant::fromValue(QList<QDBusObjectPath>{QDBusObjectPath("/lied/1")}))));
        if (m.member() == "GetTracksMetadata")
            return answer(QVariant::fromValue(QList<QVariantMap>{QVariantMap{{"mpris:trackid", path("/lied/1")}, {"xesam:title", "Neues Lied"}}}));
        if (m.member() == "GetPlaylists")
            return answer(QVariant::fromValue(QList<PlaylistRow>{{QDBusObjectPath("/liste/1"), "Meine Liste", ""}, {QDBusObjectPath("/liste/2"), "Zweite", ""}}));
        if (m.member() == "SetPosition") {
            position = m.arguments().value(1).toLongLong();
            return bus.send(m.createReply());
        }
        if (m.member() == "Quit") {
            bus.send(m.createReply());
            return QDBusConnection(bus).unregisterService("org.mpris.MediaPlayer2.neu");
        }
        if (m.member() == "Get" && name == "ValidAccounts") // no SIM among them
            return answer(QVariant::fromValue(QDBusVariant(QVariant::fromValue(QList<QDBusObjectPath>{QDBusObjectPath("/konto/gabble/jabber/x")}))));
        if (m.member() == "answer") return answer(true);
        if (m.member() == "Next" || m.member() == "Pause") return bus.send(m.createReply());
        return false;
    }
};

int playPeers(const QString &how) // gut, stumm; apps: silent as well, but not the network services
{
    const bool silent = how != "gut";
    QDBusConnection bus = QDBusConnection::sessionBus();
    qDBusRegisterMetaType<PlaylistRow>();
    qDBusRegisterMetaType<QList<PlaylistRow>>();
    qDBusRegisterMetaType<QList<QVariantMap>>();
    QDBusConnection second = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "alt");
    Peer peer(false), oldPlayer(true);
    if (!silent) {
        bus.registerVirtualObject("/", &peer, QDBusConnection::SubPath);
        second.registerVirtualObject("/", &oldPlayer, QDBusConnection::SubPath);
    }
    for (const char *n : kPeers)
        if (how == "apps" && (QString(n) == "net.connman" || QString(n) == "org.ofono")) continue;
        else if (!(QString(n).endsWith(".alt") ? second : bus).registerService(n)) return 1;
    std::puts("bereit");
    std::fflush(stdout);
    if (silent) for (;;) QThread::sleep(60); // has the names, never answers: like a frozen app
    return QCoreApplication::exec();
}

int askPeers(const QString &how, const QString &file)
{
    Watchdog dog(file);
    QStringList hangs, lines;
    QObject::connect(&dog, &Watchdog::log, [&](const QString &l) { hangs << l; });
    qint64 longest = 0;
    QElapsedTimer last;
    QTimer beat; // finer than the watchdog: how long did the car have to wait at most?
    beat.setTimerType(Qt::PreciseTimer);
    QObject::connect(&beat, &QTimer::timeout, [&] { longest = qMax(longest, last.restart()); });
    MprisClient music;
    PureMapsClient maps;
    CallMonitor calls;
    PhoneStatus phone;
    SmsSender sms;
    Obd obd;
    const auto note = [&](const QString &l) { lines << l; };
    QObject::connect(&music, &MprisClient::log, note);
    QObject::connect(&maps, &PureMapsClient::log, note);
    QObject::connect(&calls, &CallMonitor::log, note);
    QObject::connect(&sms, &SmsSender::log, note);
    dog.start();
    last.start();
    beat.start(10);
    music.start();
    maps.start();
    calls.start();
    phone.start();
    if (how == "gut") {
        wait([&] { return music.title() == "Neues Lied" && calls.call().state != CallInfo::None && maps.state().running; }, 5000);
        check("Apps: Player", music.title() == "Neues Lied" && music.playing() && music.playerName() == "Neu" && music.lengthMs() == 200000, music.title());
        check("Apps: Anruf", calls.call().state == CallInfo::Incoming && calls.call().number == "+431234567");
        check("Apps: Pure Maps", maps.state().app && maps.state().running && maps.state().street == "Testweg");
        check("Apps: TuneBridge-Befehle", music.supportsScheme(music.serviceFor("harbour-neu"), "tunebridge"));
        music.setPreferred("harbour-alt"); // no GetAll there: asked one by one
        wait([&] { return music.title() == "Altes Lied"; }, 5000);
        check("Apps: Player ohne GetAll", music.title() == "Altes Lied" && !music.playing() && music.playerName() == "Alt", music.title());
        music.setPreferred("harbour-neu");
        wait([&] { return music.title() == "Neues Lied"; }, 5000);
        calls.answer();
        music.next();
        wait([&] { return lines.filter("angenommen").size() && lines.filter("Next -> Neu").size(); }, 3000);
        check("Apps: Befehle kommen an", lines.filter("Anruf: angenommen").size() == 1 && lines.filter("Fehler").isEmpty(), lines.value(lines.size() - 1));
        QVector<MprisClient::Entry> lists;
        QString info;
        music.browse([&](const QVector<MprisClient::Entry> &l, const QString &i) { lists = l; info = i; });
        wait([&] { return !info.isEmpty(); }, 3000);
        check("Apps: Listen des Players", lists.size() == 3 && lists[0].title == "Meine Liste" && lists[0].playlist && lists[2].title == "Neues Lied"
                                              && !lists[2].playlist, info);
        music.seekToFraction(0.5);
        wait([&] { return music.positionMs() >= 100000; }, 3000);
        wait([] { return false; }, 1500); // and the player says so as well
        check("Apps: Spulen", music.positionMs() >= 100000 && music.positionMs() < 104000, QString::number(music.positionMs()));
        QString smsError;
        QObject::connect(&sms, &SmsSender::done, [&](const QString &, bool, const QString &e) { smsError = e; });
        sms.send("1", "x");
        wait([&] { return !smsError.isEmpty(); }, 3000);
        check("Apps: SMS ohne SIM", smsError.contains("kein SIM-Konto") && !sms.busy(), smsError);
        music.quitCurrent();
        wait([&] { return music.playerName() == "Alt"; }, 4000);
        check("Apps: Player beenden", music.playerName() == "Alt" && lines.filter("Neu beendet").size() == 1);
    } else {
        // everything the car can trigger, while nobody answers
        obd.start(Obd::Ble, QString());
        sms.send("1", "x");
        calls.dial("1");
        calls.silenceRingtone();
        maps.search("x");
        maps.showPoi("x", 1, 2);
        maps.stopNavigation();
        wait([&] { return music.hasPlayer(); }, 4000);
        check("Apps stumm: Player bleibt sichtbar", music.hasPlayer() && lines.filter("antwortet nicht").size() >= 1, lines.value(0));
        music.next();
        music.seek(1000);
        music.browse([](const QVector<MprisClient::Entry> &, const QString &) {});
        music.openUri("org.mpris.MediaPlayer2.neu", "tunebridge:x");
        wait([] { return false; }, 6500);
        check("Apps stumm: Fehler gemeldet", lines.filter("Next -> ").size() == 1 && lines.filter("Klingelton").size() + lines.filter("Stumm fehlgeschlagen").size() == 1);
    }
    dog.stop();
    check(how == "gut" ? "Apps: kein Hänger" : "Apps stumm: kein Hänger", hangs.isEmpty() && longest < 300,
          QString("längste Pause %1 ms").arg(longest));
    std::fflush(stdout);
    return failed;
}

// Own bus, so nothing on the machine takes part
void otherApps()
{
    QTemporaryDir dir;
    QProcess daemon;
    daemon.start("dbus-daemon", {"--session", "--nofork", "--print-address"});
    if (!daemon.waitForStarted(5000) || !daemon.waitForReadyRead(5000)) {
        check("Apps: dbus-daemon", false, "fehlt");
        return;
    }
    const QString address = QString::fromLatin1(daemon.readLine()).trimmed();
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("DBUS_SESSION_BUS_ADDRESS", address);
    env.insert("DBUS_SYSTEM_BUS_ADDRESS", address);
    env.insert("SAILAUTO_BLE_BUS", "session");
    for (const QString &how : {QString("gut"), QString("stumm")}) {
        QProcess peers, asker;
        peers.setProcessEnvironment(env);
        peers.start(QCoreApplication::applicationFilePath(), {"--peers", how});
        peers.waitForReadyRead(5000);
        asker.setProcessEnvironment(env);
        asker.start(QCoreApplication::applicationFilePath(), {"--ask", how, dir.path() + "/lauf.txt"});
        const bool ended = asker.waitForFinished(40000);
        for (const QByteArray &l : asker.readAllStandardOutput().split('\n')) {
            if (l.startsWith("OK ")) ++passed;
            else if (l.startsWith("FAIL")) ++failed;
            if (!l.isEmpty()) std::printf("%s\n", l.constData());
        }
        if (!ended || asker.exitStatus() != QProcess::NormalExit) check("Apps: Testlauf", false, how);
        peers.kill();
        peers.waitForFinished(2000);
    }
    daemon.kill();
    daemon.waitForFinished(2000);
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

// The bell for unread messages once covered the small player's button on the map
void mapButtons()
{
    MapView map;
    CarScreen s;
    s.setMap(&map);
    s.setNowPlaying(true, "Player", "Titel", "", "", QImage(), true, 0, 0);
    s.setUnread(3, false);
    QStringList got;
    QObject::connect(&s, &CarScreen::mediaCommand, [&](const QString &c) { got << c; });
    QObject::connect(&s, &CarScreen::readRequested, [&] { got << "lesen"; });
    auto tap = [&](int x, int y) { s.render(); s.touch(0, x, y); s.touch(1, x, y); };
    tap(50, 160); // Karte
    tap(745, 408);
    tap(753, 330);
    check("Karte: Player und Glocke frei", got == QStringList({"playpause", "lesen"}), got.join(", "));
}

// Tap on the own car: menu of vehicles, the choice goes to the settings and onto the map
void vehicleMenu()
{
    MapView map;
    map.m_day = QDate(2027, 6, 15); // no vehicle of the season
    CarScreen s;
    s.setMap(&map);
    QStringList got;
    QObject::connect(&s, &CarScreen::settingPicked, [&](const QString &k, const QVariant &v) {
        got << k + "=" + v.toString();
        map.setMarker(v.toInt());
    });
    auto tap = [&](int x, int y) { s.render(); s.touch(0, x, y); s.touch(1, x, y); return s.render().copy(); };
    const QImage before = tap(50, 160); // Karte
    for (int i = 0; i < 2; ++i) { map.updateFix(48.2, 16.3, 0, 0); s.render(); wait([] { return false; }, 100); }
    const QPoint car = map.carArea().center().toPoint() + QPoint(800 - int(map.m_viewW), 0);
    const QImage menu = tap(car.x(), car.y());
    wait([] { return false; }, 400);
    const bool turning = s.render() != menu;
    const QImage picked = tap(720, 390); // last one of the first page
    wait([] { return false; }, 100);
    check("Fahrzeuge: Menü dreht sich, Auswahl gespeichert", turning && got.size() == 1 && got[0] == "map/marker=" + QString::number(Vehicles::atPlace(5)), got.join(", "));
    tap(car.x(), car.y());
    tap(130, 400); // next page
    tap(720, 390);
    check("Fahrzeuge: zweite Seite", got.size() == 2 && got[1] == "map/marker=" + QString::number(Vehicles::atPlace(11)), got.join(", "));
    QStringList bad;
    QSet<QString> names;
    QVector<QImage> seen;
    for (int k = 0; k < Vehicles::count(); ++k) {
        QImage img(120, 120, QImage::Format_RGB32);
        img.fill(Qt::gray);
        const QImage empty = img;
        QPainter p(&img);
        Vehicles::draw(p, k, QTransform(1.6, 0, 0, 0.9, 60, 70), 1, 30, 0, false);
        p.end();
        names << Vehicles::name(k);
        if (img == empty || seen.contains(img)) bad << QString::number(k);
        seen << img;
    }
    QStringList dull;
    for (int k = 0; k < Vehicles::count(); ++k) { // light on the dark road around it, the arrow has none
        QImage img(200, 200, QImage::Format_RGB32);
        const QColor road(24, 28, 38);
        img.fill(road);
        QPainter p(&img);
        Vehicles::draw(p, k, QTransform(1.6, 0, 0, 0.9, 100, 120), 1, 0, 0, true);
        p.end();
        int lit = 0;
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 200; ++x) {
                const QColor c = img.pixelColor(x, y);
                const int more = c.red() + c.green() + c.blue() - road.red() - road.green() - road.blue();
                lit += more > 4 && more < 90;
            }
        if ((lit > 900) != (k != 1)) dull << QString("%1 (%2)").arg(k).arg(lit);
    }
    check("Fahrzeuge: Lichter schimmern auf der Straße", dull.isEmpty(), dull.join(", "));
    check("Fahrzeuge: jedes sieht anders aus", bad.isEmpty() && names.size() == Vehicles::count(), bad.join(", "));
}

// The model answers to braking, curves, accelerating and the indicator
void vehicleMoves()
{
    const auto shot = [](int kind, const Vehicles::Motion &mo) {
        QImage img(200, 200, QImage::Format_RGB32);
        img.fill(QColor(24, 28, 38));
        QPainter p(&img);
        Vehicles::draw(p, kind, QTransform(1.6, 0, 0, 0.9, 100, 110), 1, 0, 1, true, mo);
        return img;
    };
    const auto sum = [](const QImage &a, const QImage &b, int x0, int x1, bool orange) { // how much more red / orange in b
        double s = 0;
        for (int y = 0; y < 200; ++y)
            for (int x = x0; x < x1; ++x) {
                const QColor c = a.pixelColor(x, y), d = b.pixelColor(x, y);
                const int g = d.green() - c.green();
                if (d.red() - c.red() > 25 && (orange ? g > 12 : g < (d.red() - c.red()) / 2)) ++s;
            }
        return s;
    };
    QStringList bad;
    for (int k = 0; k < Vehicles::count(); ++k) {
        if (k == 1) continue; // the arrow stays an arrow
        Vehicles::Motion still, brake, left, right, curveL, curveR, faster;
        still.speed = brake.speed = left.speed = right.speed = curveL.speed = curveR.speed = faster.speed = 12;
        brake.brake = true;
        left.blink = -1;
        right.blink = 1;
        curveL.turn = -18;
        curveR.turn = 18;
        faster.accel = 2.5;
        const QImage s = shot(k, still), l = shot(k, left), r = shot(k, right);
        const double red = sum(s, shot(k, brake), 0, 200, false);
        const double ll = sum(s, l, 0, 100, true), lr = sum(s, l, 100, 200, true), rl = sum(s, r, 0, 100, true), rr = sum(s, r, 100, 200, true);
        if (red < 60) bad << QString("%1 bremst nicht (%2)").arg(k).arg(red);
        if (ll < 12 || lr > ll / 3 || rr < 12 || rl > rr / 3) bad << QString("%1 blinkt falsch (%2/%3 %4/%5)").arg(k).arg(ll).arg(lr).arg(rl).arg(rr);
        if (shot(k, curveL) == s || shot(k, curveL) == shot(k, curveR)) bad << QString("%1 Kurve").arg(k);
        if (shot(k, faster) == s) bad << QString("%1 Schub").arg(k);
    }
    check("Fahrzeug: bremst, blinkt, neigt sich", bad.isEmpty(), bad.join(", "));

    MapView m;
    QImage img(800, 480, QImage::Format_RGB32);
    auto run = [&](double mps, int ms) {
        for (int i = 0; i < ms / 50; ++i) {
            m.updateFix(48.2, 16.3, 0, mps);
            if (i % 4 == 0) m.setCarSpeed(mps);
            QPainter p(&img);
            m.renderLayer(p, img.size());
            wait([] { return false; }, 50);
        }
    };
    run(14, 600);
    const bool rolling = m.m_motion.brake;
    for (int v = 13; v >= 10; --v) run(v, 200); // wheel speed only: 5 m/s2
    const bool slowing = m.m_motion.brake;
    run(10, 1800);
    const bool after = m.m_motion.brake;
    run(0, 3000);
    const double rest = qAbs(m.m_motion.accel) + qAbs(m.m_motion.turn);
    check("Fahrzeug: Bremse aus dem Tempo", !rolling && slowing && !after && rest == 0,
          QString("%1 %2 %3, Rest %4").arg(rolling).arg(slowing).arg(after).arg(rest));
    check("Fahrzeug: Blinker nach der Route", Navigator::side(15) == -1 && Navigator::side(10) == 1 && Navigator::side(20) == 1
          && Navigator::side(8) == 0 && Navigator::side(26) == 0);
    Navigator nav; // left turn after 500 m, at 10 m/s
    for (const auto &e : QVector<QPair<int, double>>{{1, 0}, {15, 500}, {4, 900}}) {
        Navigator::Maneuver man;
        man.type = e.first;
        man.alongM = e.second;
        nav.m_man << man;
    }
    nav.m_totalM = 900;
    nav.m_speed = 10;
    nav.m_state.alongRoute = true;
    QString seen;
    for (double at : {300.0, 460.0, 498.0, 506.0, 530.0}) {
        nav.m_along = at;
        nav.update();
        seen += QString::number(nav.state().blink) + " ";
    }
    check("Fahrzeug: blinkt kurz vor dem Abbiegen", seen == "0 -1 -1 -1 0 ", seen);
}

// One short sound per vehicle: no crackle at the ends, never too loud
void arrivalSounds()
{
    QStringList bad;
    QVector<QVector<float>> all;
    for (int k = 0; k < Vehicles::count(); ++k)
        for (const int rate : {16000, 48000}) {
            const QVector<float> s = arrivalSound(k, rate);
            float peak = 0;
            bool sound = true;
            for (float v : s) { peak = qMax(peak, qAbs(v)); sound = sound && std::isfinite(v); }
            const double secs = double(s.size()) / rate;
            if (!sound || secs < 0.4 || secs > 4 || peak < 0.15f || peak > 0.71f || qAbs(s.first()) > 0.02f || qAbs(s.last()) > 0.02f || all.contains(s))
                bad << QString("%1: %2 s, laut %3").arg(k).arg(secs).arg(peak);
            all << s;
        }
    check("Ankunft: Klang für jedes Fahrzeug", bad.isEmpty(), bad.join("; "));
    QStringList harsh; // creaking on the car's 16 kHz channel: jumps in the curve, too much right at its upper end
    for (int k = 12; k < Vehicles::count(); ++k) {
        const QVector<float> s = arrivalSound(k, 16000);
        double e = 0, d = 0, peak = 0, jump = 0;
        for (int i = 2; i < s.size(); ++i) {
            const double x = s[i] - 2 * s[i - 1] + s[i - 2];
            e += s[i] * s[i];
            d += x * x;
            jump = qMax(jump, qAbs(x));
            peak = qMax(peak, double(qAbs(s[i])));
        }
        if (std::sqrt(d / e) > 0.6 || jump > 0.4 || peak > 0.51) harsh << QString("%1: %2/%3/%4").arg(k).arg(std::sqrt(d / e), 0, 'f', 2).arg(jump, 0, 'f', 2).arg(peak, 0, 'f', 2);
    }
    check("Ankunft: festliche Klänge weich", harsh.isEmpty(), harsh.join("; "));
    AudioTest a; // in the middle of a sound; the channel itself is tested by fahrt.py
    a.m_kind = AudioTest::Sound;
    a.m_channel = 5;
    a.m_rate = 16000;
    a.m_channels = 1;
    a.m_sound = arrivalSound(9, 16000);
    a.m_maxFrames = a.m_sound.size();
    a.m_framesSent = 8000;
    QString err;
    const bool before = a.warning(), took = a.beep(nullptr, 2, 880, 0, &err);
    const QByteArray now = a.generate(8000 + 320, 1600), pause = a.generate(8000 + 2600, 1600);
    check("Warnton geht vor Fahrzeug-Klang", !before && took && a.warning() && a.m_maxFrames == 8000 + 9600
          && now.count('\0') < 200 && pause.count('\0') == pause.size());
    a.m_channel = -1;
}

// The house at the destination and the own one keep their colour without buildings and details
void markedPlaces()
{
    const double lat = 48.2, lon = 16.3;
    auto count = [](const QImage &img, bool gold) {
        int n = 0;
        for (int y = 0; y < img.height(); ++y)
            for (int x = 0; x < img.width(); ++x) {
                const QColor c = img.pixelColor(x, y);
                n += gold ? c.red() > 190 && c.green() > 120 && c.green() < 215 && c.blue() < 95
                          : c.red() > 150 && c.blue() > 90 && c.red() - c.green() > 90;
            }
        return n;
    };
    for (const bool house : {true, false}) {
        MapView m;
        m.setMinimal(true);
        m.setBuildings3d(false);
        m.setMarker(1);
        const double tLat = lat + 0.0006;
        const QPointF w = m.worldPixel(tLat, lon, 14);
        const int tx = int(w.x() / 256), ty = int(w.y() / 256);
        QSharedPointer<VectorTile> tile(new VectorTile);
        VtLayer l;
        l.name = "building";
        VtFeature f;
        f.type = VtFeature::Polygon;
        const QPoint c(int((w.x() - tx * 256) * 16), int((w.y() - ty * 256) * 16));
        f.parts << QVector<QPoint>{c + QPoint(-20, -20), c + QPoint(20, -20), c + QPoint(20, 20), c + QPoint(-20, 20)};
        if (house) l.features << f;
        tile->layers.insert(l.name, l);
        m.m_vm.insert(14, tx, ty, tile);
        QImage img(800, 480, QImage::Format_RGB32);
        auto paint = [&] {
            for (int i = 0; i < 4; ++i) {
                m.updateFix(lat, lon, 0, 0);
                QPainter p(&img);
                m.renderLayer(p, img.size());
                wait([] { return false; }, 60);
            }
        };
        paint();
        const int d0 = count(img, false), h0 = count(img, true);
        m.setDestination(tLat, lon);
        paint();
        const int d1 = count(img, false);
        const bool found = m.m_destPlace.ring.size() == 4;
        m.setDestination(0, 0);
        m.setHome(tLat, lon);
        paint();
        const int h1 = count(img, true), d2 = count(img, false);
        check(house ? "Karte: Zielhaus farbig" : "Karte: Zielplatz farbig", d1 > d0 + 150 && found == house, QString("%1 statt %2 Punkte").arg(d1).arg(d0));
        check(house ? "Karte: Zuhause golden" : "Karte: Zuhause ohne Haus", h1 > h0 + 150 && d2 < d1 / 2, QString("%1 statt %2 Punkte").arg(h1).arg(h0));
    }
}

// Work and favourites have colours of their own; decorations go by the date
void morePlaces()
{
    const double lat = 48.2, lon = 16.3, tLat = lat + 0.0012;
    MapView m;
    m.setSourceMode(2);
    m.setMinimal(true);
    m.m_day = QDate(2027, 6, 15);
    QImage img(800, 480, QImage::Format_RGB32);
    auto paint = [&] {
        for (int i = 0; i < 4; ++i) {
            m.updateFix(lat, lon, 0, 0);
            QPainter p(&img);
            m.renderLayer(p, img.size());
            wait([] { return false; }, 60);
        }
        return img;
    };
    auto count = [&](int hue0, int hue1) {
        const QImage i = paint();
        int n = 0;
        for (int y = 0; y < i.height() * 2 / 3; ++y)
            for (int x = 200; x < 600; ++x) {
                const QColor c = i.pixelColor(x, y);
                if (c.hue() >= hue0 && c.hue() <= hue1 && c.saturation() > 110) ++n;
            }
        return n;
    };
    auto diff = [](const QImage &a, const QImage &b) {
        int n = 0;
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x) n += a.pixel(x, y) != b.pixel(x, y);
        return n;
    };
    const int blue0 = count(205, 225), violet0 = count(255, 280);
    m.setWork(tLat, lon);
    const int blue1 = count(205, 225);
    m.setWork(0, 0);
    m.setFavorites({QPointF(tLat, lon)});
    const int violet1 = count(255, 280);
    m.setDestination(tLat, lon); // the same place: only the destination
    const int violet2 = count(255, 280);
    check("Karte: Arbeit blau, Favorit violett", blue1 > blue0 + 150 && violet1 > violet0 + 150 && violet2 < violet0 + 40,
          QString("%1/%2 %3/%4/%5").arg(blue0).arg(blue1).arg(violet0).arg(violet1).arg(violet2));

    check("Feiertage: Kalender", MapView::festive(QDate(2026, 11, 30)) == 0 && MapView::festive(QDate(2026, 12, 1)) == MapView::Snow
          && MapView::festive(QDate(2026, 12, 31)) == (MapView::Snow | MapView::Fireworks) && MapView::festive(QDate(2027, 1, 1)) == (MapView::Snow | MapView::Fireworks)
          && MapView::festive(QDate(2027, 1, 6)) == MapView::Snow && MapView::festive(QDate(2027, 1, 7)) == 0);
    m.setFavorites({});
    for (int i = 0; i < 250; ++i) { // let the zoom come to rest
        m.updateFix(lat, lon, 0, 0);
        QPainter p(&img);
        m.renderLayer(p, img.size());
    }
    const QImage plain = paint();
    m.m_day = QDate(2026, 12, 10);
    const int snow = diff(plain, paint());
    m.setFestive(false);
    const int off = diff(plain, paint());
    m.setFestive(true);
    const QImage winter = paint();
    auto look = [](const QImage &i, int *white) { // most frequent grey of the ground, and how much is as white as snow
        QVector<int> of(256, 0);
        *white = 0;
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < i.width(); ++x) {
                const int g = qGray(i.pixel(x, y));
                ++of[g];
                *white += g > 246;
            }
        return int(std::max_element(of.begin(), of.end()) - of.begin());
    };
    int flakes = 0, none = 0;
    const int ground = look(winter, &flakes), summer = look(plain, &none);
    check("Winterkarte: Schnee am Tag gut sichtbar", ground <= 222 && ground >= 170 && flakes > none + 1500 && summer > 230,
          QString("Boden %1, weiß %2; Sommer %3, weiß %4").arg(ground).arg(flakes).arg(summer).arg(none));
    m.m_day = QDate(2026, 12, 31);
    const int rockets = diff(winter, paint());
    m.setDestination(0, 0);
    const QImage gone = paint();
    m.celebrate();
    const int party = diff(gone, paint());
    m.m_day = QDate(2027, 6, 15);
    const QImage june = paint();
    m.celebrate();
    const int quiet = diff(june, paint());
    check("Feiertage: Schnee, Feuerwerk, abschaltbar", snow > 300 && off < 20 && rockets > 200 && party > 200 && quiet == 0,
          QString("Schnee %1, aus %2, Ziel %3, Ankunft %4, Juni %5").arg(snow).arg(off).arg(rockets).arg(party).arg(quiet));
}

void specialDays()
{
    auto text = [](int y, int m, int d) { return festiveDay(QDate(y, m, d)).text; };
    check("Feiertage: bewegliche Feste", easterSunday(2027) == QDate(2027, 3, 28) && easterSunday(2028) == QDate(2028, 4, 16) && easterSunday(2038) == QDate(2038, 4, 25)
          && text(2027, 3, 29).contains("Ostern") && text(2027, 3, 26).isEmpty() && text(2027, 2, 9).contains("Fasching") && text(2027, 2, 10).isEmpty()
          && text(2027, 5, 9).contains("Muttertag") && text(2027, 6, 13).contains("Vatertag") && text(2027, 4, 25).contains("Tag des Baumes"));
    // the vehicle of the season, until another one is picked
    MapView m;
    m.setMarker(4);
    auto drives = [&](int y, int mo, int d) { m.m_day = QDate(y, mo, d); return Vehicles::name(m.marker()); };
    const QString own = Vehicles::name(4);
    check("Feiertage: eigenes Fahrzeug", drives(2026, 11, 30) == own && drives(2026, 12, 1) == "Rentierschlitten" && drives(2026, 12, 24) == "Christkind"
          && drives(2026, 12, 31) == "Silvesterrakete" && drives(2027, 1, 1) == "Silvesterrakete" && drives(2027, 1, 5) == "Rentierschlitten" && drives(2027, 1, 7) == own
          && drives(2027, 2, 9) == "Faschingswagen" && drives(2027, 2, 10) == own && drives(2027, 3, 28) == "Osterhase" && drives(2027, 3, 30) == own);
    m.m_day = QDate(2026, 12, 10);
    m.setKeepMarker(m.seasonId()); // picked by hand on that day
    const QString picked = drives(2026, 12, 12), eve = drives(2026, 12, 24), later = drives(2027, 12, 10);
    m.setFestive(false);
    check("Feiertage: selbst gewählt geht vor", picked == own && eve == "Christkind" && later == "Rentierschlitten" && drives(2027, 12, 11) == own, picked + ", " + eve + ", " + later);
    QStringList bad;
    int days = 0;
    for (QDate d(2027, 1, 1); d.year() == 2027; d = d.addDays(1)) {
        const FestiveDay f = festiveDay(d);
        if (f.text.isEmpty()) continue;
        ++days;
        if (f.icons.isEmpty() || f.colors.isEmpty()) bad << d.toString(Qt::ISODate);
        for (const QString &icon : f.icons)
            if (icon != "confetti" && icon != "flag_at" && mdiPath(icon).isEmpty()) bad << icon;
    }
    check("Feiertage: jeder Tag hat Bilder", bad.isEmpty() && days > 35, QString("%1 Tage %2").arg(days).arg(bad.join(", ")));
}

// Map up to the very top at any speed and direction, and a long route costs no time
void mapFull()
{
    const double lat = 48.2, lon = 16.3;
    QImage img(800, 480, QImage::Format_RGB32);
    auto fill = [&](MapView &m, double la) {
        const QPointF w = m.worldPixel(la, lon, 14);
        for (int X = -3; X <= 3; ++X)
            for (int Y = -3; Y <= 3; ++Y) {
                QSharedPointer<VectorTile> tile(new VectorTile);
                VtLayer l;
                l.name = "water";
                VtFeature f;
                f.type = VtFeature::Polygon;
                f.parts << QVector<QPoint>{QPoint(-64, -64), QPoint(4160, -64), QPoint(4160, 4160), QPoint(-64, 4160)};
                l.features << f;
                tile->layers.insert(l.name, l);
                m.m_vm.insert(14, int(w.x() / 256) + X, int(w.y() / 256) + Y, tile);
            }
    };
    auto frame = [&](MapView &m, double la, double heading, double speed) {
        m.updateFix(la, lon, heading, speed);
        QPainter p(&img);
        m.renderLayer(p, img.size());
    };
    QStringList bad;
    for (const double speed : {0.0, 36.0})
        for (const double heading : {0.0, 25.0, 45.0, 90.0, 200.0})
            for (const double shift : {0.0, 0.0085}) {
                MapView m;
                m.setSourceMode(2);
                m.setFestive(false);
                fill(m, lat + shift);
                m.m_shownBearing = heading;
                for (int i = 0; i < 260; ++i) frame(m, lat + shift, heading, speed); // zoom and tilt at rest
                for (int i = 0; i < 40; ++i) { frame(m, lat + shift, heading, speed); wait([] { return false; }, 4); }
                wait([&] { return !m.m_canvasBusy; });
                frame(m, lat + shift, heading, speed);
                int land = 0;
                const QColor sea = img.pixelColor(400, 200);
                for (int x = 0; x < 800; ++x) {
                    const QColor c = img.pixelColor(x, 1);
                    land += qAbs(c.red() - sea.red()) + qAbs(c.green() - sea.green()) + qAbs(c.blue() - sea.blue()) > 24;
                }
                if (land > 4) bad << QString("%1 km/h, %2 Grad: %3").arg(speed * 3.6).arg(heading).arg(land);
            }
    check("Karte: bis zum oberen Rand", bad.isEmpty(), bad.mid(0, 4).join("; "));

    double ms[2];
    for (const bool lang : {false, true}) {
        MapView m;
        m.setSourceMode(2);
        m.setFestive(false);
        fill(m, lat);
        QVector<QPointF> route;
        for (int i = -100; i < (lang ? 30000 : 100); ++i) route << QPointF(lat + i * 0.00003, lon + 0.0005 * std::sin(i * 0.05));
        m.setRoute(route);
        for (int i = 0; i < 20; ++i) frame(m, lat, 0, 10);
        QElapsedTimer t;
        t.start();
        for (int i = 0; i < 40; ++i) frame(m, lat, 0, 10);
        ms[lang] = t.nsecsElapsed() / 40e6;
    }
    check("Karte: lange Route bremst nicht", ms[1] < ms[0] * 1.5 + 1, QString("%1 statt %2 ms je Bild").arg(ms[1], 0, 'f', 1).arg(ms[0], 0, 'f', 1));
}

// A lost cable and a car that only stopped the data must read differently in the log
void usbLine()
{
    QTemporaryDir d;
    auto put = [&](const char *path, const char *text) {
        const QString p = d.path() + path;
        QDir().mkpath(QFileInfo(p).path());
        QFile f(p);
        f.open(QIODevice::WriteOnly);
        f.write(text);
    };
    const QString none = UsbAccessoryDevice::describe(UsbAccessoryDevice::line(d.path()));
    put("/class/udc/a600000.dwc3/state", "configured\n");
    put("/class/power_supply/usb/online", "1\n");
    put("/class/power_supply/usb/voltage_now", "5012000\n");
    const QString on = UsbAccessoryDevice::describe(UsbAccessoryDevice::line(d.path()));
    put("/class/udc/a600000.dwc3/state", "not attached\n");
    put("/class/power_supply/usb/online", "0\n");
    put("/class/power_supply/usb/voltage_now", "0\n");
    const QString off = UsbAccessoryDevice::describe(UsbAccessoryDevice::line(d.path()));
    check("USB: Kabel weg erkannt", none == "Anschluss unbekannt, Strom vom Auto unbekannt" && on == "Anschluss configured, Strom vom Auto ja (5.0 V)"
          && off == "Anschluss not attached, Strom vom Auto nein (0.0 V)", off);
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

// Pictures must arrive on both ways: one address (playbin) and picture + sound apart (yt-dlp)
void videoPlayer()
{
    registerFakeCodec();
    QTemporaryFile wav; // three seconds of silence, 8 kHz
    wav.open();
    {
        QDataStream d(&wav);
        d.setByteOrder(QDataStream::LittleEndian);
        const quint32 size = 3 * 8000 * 2;
        d.writeRawData("RIFF", 4); d << quint32(36 + size); d.writeRawData("WAVEfmt ", 8);
        d << quint32(16) << quint16(1) << quint16(1) << quint32(8000) << quint32(16000) << quint16(2) << quint16(16);
        d.writeRawData("data", 4); d << size;
        wav.write(QByteArray(int(size), 0));
        wav.flush();
    }
    for (const bool apart : {false, true}) {
        VideoPlayer v;
        const QSize screen = apart ? QSize(800, 480) : QSize(1280, 720), size = apart ? QSize(852, 480) : screen;
        v.setScreen(screen);
        QStringList lines;
        QString error;
        bool ended = false;
        QObject::connect(&v, &VideoPlayer::log, [&](const QString &l) { lines << l; });
        QObject::connect(&v, &VideoPlayer::error, [&](const QString &e) { error = e; });
        QObject::connect(&v, &VideoPlayer::finished, [&] { ended = true; });
        v.play(QStringLiteral("file://" SAILAUTO_TESTS "/bild.mp4"), "Test", apart ? "file://" + wav.fileName() : QString());
        wait([&] { return v.frameSerial() > 20 || !error.isEmpty(); }, 8000);
        const int lag = v.lagMs(); // counts from the wanted delay on
        const QImage f = v.frame();
        const quint64 n = v.frameSerial();
        const bool seen = qAbs(f.width() - size.width()) < 4 && f.height() == size.height() && qGreen(f.pixel(320, 180)) > 20;
        wait([&] { return ended || !error.isEmpty(); }, 8000);
        check(apart ? "Video: Bild und Ton getrennt" : "Video: eine Adresse", seen && n > 20 && ended && error.isEmpty() && (!apart || qAbs(lag) < 100),
              QString("%1 Bilder %2x%3, %6 ms versetzt, %4%5").arg(n).arg(f.width()).arg(f.height()).arg(fakeCodecUsedGraphicsMemory() ? "Grafikspeicher" : "normaler Speicher", error.isEmpty() ? "" : ", " + error).arg(lag));
        if (!error.isEmpty()) std::printf("      %s\n", qPrintable(lines.join("\n      ")));
    }
    // A phone too slow for every picture must leave some out, not fall behind the sound
    fakeCodecReadMs(45); // a new one is due every 33 ms
    VideoPlayer v;
    int worst = 0;
    bool ended = false;
    QObject::connect(&v, &VideoPlayer::finished, [&] { ended = true; });
    v.play(QStringLiteral("file://" SAILAUTO_TESTS "/bild.mp4"), "Test", "file://" + wav.fileName());
    wait([&] { worst = qMax(worst, v.lagMs()); return ended; }, 12000);
    fakeCodecReadMs(0);
    // Driving off: picture and sound stop, in the middle and while it is still loading
    for (const int after : {0, 700}) {
        VideoPlayer q;
        q.play(QStringLiteral("file://" SAILAUTO_TESTS "/bild.mp4"), "Test", "file://" + wav.fileName());
        if (after) wait([] { return false; }, after);
        q.pause();
        wait([] { return false; }, 300);
        const qint64 at = q.positionMs();
        wait([] { return false; }, 1200);
        const qint64 later = q.positionMs();
        q.resume();
        wait([&] { return q.positionMs() > at + 200; }, 4000);
        check(after ? "Video: Pause mittendrin" : "Video: Pause beim Laden", later == at && q.positionMs() > at + 200,
              QString("%1 -> %2 ms, danach %3").arg(at).arg(later).arg(q.positionMs()));
    }
    { // the smaller picture goes on where the big one was
        VideoPlayer q;
        bool over = false;
        QObject::connect(&q, &VideoPlayer::finished, [&] { over = true; });
        QElapsedTimer t;
        t.start();
        q.play(QStringLiteral("file://" SAILAUTO_TESTS "/bild.mp4"), "Test", "file://" + wav.fileName());
        q.startAt(2000);
        const qint64 first = q.positionMs();
        wait([&] { return over; }, 6000);
        check("Video: Start mittendrin", first == 2000 && over && t.elapsed() < 2600, QString("fertig nach %1 ms (ganz: 3000)").arg(t.elapsed()));
    }
    { // yt-dlp is asked for the size, and says which it found
        QTemporaryDir dir;
        QFile f(dir.path() + "/yt-dlp");
        f.open(QIODevice::WriteOnly);
        f.write("#!/bin/sh\nh=$(echo \"$*\" | sed 's/.*height<=\\([0-9]*\\).*/\\1/')\n"
                "echo \"{\\\"url\\\":\\\"http://127.0.0.1/v\\\",\\\"height\\\":$h}\"\n");
        f.close();
        f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        qputenv("SAILAUTO_YTDLP", f.fileName().toLocal8Bit());
        QStringList got;
        YtDlp y;
        QObject::connect(&y, &YtDlp::streamReady, [&](const VideoStream &s, const QString &e) { got << (e.isEmpty() ? QString::number(s.height) : e); });
        VideoItem item;
        item.id = "abcdefghijk";
        for (const int limit : {0, 360, 144}) {
            const int n = got.size();
            y.stream(item, false, limit);
            wait([&] { return got.size() > n; }, 5000);
        }
        qunsetenv("SAILAUTO_YTDLP");
        check("Video: kleinere Auflösung", got == QStringList({"480", "360", "144"}), got.join(", "));
    }
    check("Video: Bild bleibt beim Ton", ended && v.frameSerial() > 15 && worst < 200,
          QString("%1 Bilder, höchstens %2 ms zurück").arg(v.frameSerial()).arg(worst));
}

int main(int argc, char **argv)
{
    QTemporaryDir home; // no real settings, caches or trips
    qputenv("HOME", home.path().toLocal8Bit());
    for (const char *v : {"XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME"}) qunsetenv(v);
    if (qgetenv("QT_QPA_PLATFORM").isEmpty()) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    app.setOrganizationName("selftest");
    app.setApplicationName("selftest");
    if (argc > 1 && QString(argv[1]) == "--video") { videoPlayer(); return failed; } // only this one
    if (argc > 1 && QString(argv[1]) == "--live") return live() ? 1 : 0;
    if (argc > 2 && QString(argv[1]) == "--peers") return playPeers(argv[2]);
    if (argc > 3 && QString(argv[1]) == "--ask") return askPeers(argv[2], argv[3]);
    if (argc > 3 && QString(argv[1]) == "--end") return endLike(argv[2], argv[3]);

    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) return 2;
    port = server.serverPort();
    serve(server);
    if (argc > 1 && QString(argv[1]) == "--serve") { // for tests/fahrt.py: the fake services alone
        throttle = qEnvironmentVariableIntValue("SAILAUTO_TEST_THROTTLE");
        std::printf("%d\n", port);
        std::fflush(stdout);
        QTimer forget; // hours long: the list of requests must not grow
        QObject::connect(&forget, &QTimer::timeout, [] { hits.clear(); });
        forget.start(10000);
        return app.exec();
    }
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
    if (argc > 1 && QString(argv[1]) == "--karte") { mapButtons(); vehicleMenu(); vehicleMoves(); arrivalSounds(); markedPlaces(); morePlaces(); specialDays(); mapFull(); return failed; }
    if (argc > 1 && QString(argv[1]) == "--weaknet") { qputenv("SAILAUTO_GEOCODER_URL", "http://127.0.0.1:9/scout"); weakNet(); return failed; }
    watchdog();
    otherApps();
    run();
    weakNet();
    overpassFallback();
    usbLine();
    mapButtons();
    vehicleMenu();
    vehicleMoves();
    arrivalSounds();
    markedPlaces();
    morePlaces();
    specialDays();
    mapFull();
    const QString stats = Services::takeStats();
    check("Bilanz: Netz", stats.contains("Anfragen; ") && stats.contains(" Fehler + "), stats);
    appSelfTest();
    videoPlayer();
    std::printf("Selbsttest: %d OK, %d FEHLER\n", passed, failed);
    return failed ? 1 : 0;
}
