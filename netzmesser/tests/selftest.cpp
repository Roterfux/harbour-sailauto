// Meter against a fake oFono on a private bus:  dbus-run-session ./netzmesser-selftest
#include "meter.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QTemporaryDir>
#include <climits>
#include <cstdio>

static int failed = 0;
#define CHECK(x) do { const bool ok = (x); std::printf("%s %s\n", ok ? "ok  " : "FAIL", #x); if (!ok) ++failed; } while (0)

struct FakeCell { QString type; bool registered; QVariantMap props; };

class FakeOfono : public QDBusVirtualObject
{
public:
    bool online = true;
    QString status = QStringLiteral("registered"), tech = QStringLiteral("lte");
    QList<FakeCell> cells;
    int unsubscribed = 0;
    QStringList forbidden; // anything that is not a plain question

    QString introspect(const QString &) const override { return QString(); }
    bool handleMessage(const QDBusMessage &m, const QDBusConnection &c) override
    {
        QDBusConnection bus(c);
        const QString key = m.interface().section(QLatin1Char('.'), -1) + QLatin1Char('.') + m.member();
        if (key == QLatin1String("Manager.GetModems")) {
            return bus.send(m.createReply(QVariant::fromValue(modems())));
        }
        if (key == QLatin1String("Manager.GetServices")) {
            QList<Modem> l;
            for (const Service &s : services)
                l << Modem{QDBusObjectPath(QStringLiteral("/net/connman/service/x%1").arg(l.size())),
                           {{QStringLiteral("Type"), s.type}, {QStringLiteral("State"), s.state}, {QStringLiteral("Name"), QStringLiteral("Heimnetz")},
                            {QStringLiteral("Strength"), QVariant::fromValue(uchar(s.strength))}, {QStringLiteral("Frequency"), QVariant::fromValue(ushort(s.mhz))}}};
            return bus.send(m.createReply(QVariant::fromValue(l)));
        }
        const bool second = m.path() == QLatin1String("/ril_1");
        if (key == QLatin1String("NetworkRegistration.GetProperties")) {
            if (second) return bus.send(m.createErrorReply(QStringLiteral("org.freedesktop.DBus.Error.UnknownMethod"), QString()));
            QVariantMap p{{QStringLiteral("Status"), status}, {QStringLiteral("Name"), QStringLiteral("Testnetz")}};
            if (status == QLatin1String("registered")) {
                p.insert(QStringLiteral("Technology"), tech);
                p.insert(QStringLiteral("Strength"), QVariant::fromValue(uchar(17)));
            }
            return bus.send(m.createReply(p));
        }
        if (key == QLatin1String("RadioSettings.GetProperties"))
            return bus.send(m.createReply(QVariantMap{{QStringLiteral("TechnologyPreference"), QStringLiteral("lte")}}));
        if (key == QLatin1String("CellInfo.GetCells")) {
            QList<QDBusObjectPath> l;
            if (!second) for (int i = 0; i < cells.size(); ++i) l << QDBusObjectPath(QStringLiteral("/ril_0/cell_%1").arg(i));
            l << QDBusObjectPath(QStringLiteral("/ril_0/cell_99")); // gone meanwhile
            return bus.send(m.createReply(QVariant::fromValue(l)));
        }
        if (key == QLatin1String("CellInfo.Unsubscribe")) { ++unsubscribed; return bus.send(m.createReply()); }
        if (key == QLatin1String("Cell.GetAll")) {
            const int i = m.path().section(QLatin1Char('_'), -1).toInt();
            if (i >= cells.size()) return bus.send(m.createErrorReply(QStringLiteral("org.freedesktop.DBus.Error.UnknownObject"), QString()));
            return bus.send(m.createReply(QVariantList{1, cells[i].type, cells[i].registered, cells[i].props}));
        }
        forbidden << key;
        return false;
    }
    // {type, state, strength, MHz}; order as in ConnMan: the default route first
    struct Service { QString type, state; int strength, mhz; };
    QList<Service> services;
    struct Modem { QDBusObjectPath path; QVariantMap props; };
    QList<Modem> modems() const
    {
        const QVariantMap p{{QStringLiteral("Online"), online}};
        return {{QDBusObjectPath(QStringLiteral("/ril_0")), p}, {QDBusObjectPath(QStringLiteral("/ril_1")), p}};
    }
};
Q_DECLARE_METATYPE(FakeOfono::Modem)
Q_DECLARE_METATYPE(QList<FakeOfono::Modem>)
QDBusArgument &operator<<(QDBusArgument &a, const FakeOfono::Modem &m)
{ a.beginStructure(); a << m.path << m.props; a.endStructure(); return a; }
const QDBusArgument &operator>>(const QDBusArgument &a, FakeOfono::Modem &m)
{ a.beginStructure(); a >> m.path >> m.props; a.endStructure(); return a; }

// Sends as much as the address asks for, chunk bytes every 20 ms per connection
class FakeDownloads : public QTcpServer
{
public:
    QByteArray status = "200 OK";
    int chunk = 25000;
    bool stall = false;
    FakeDownloads()
    {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = nextPendingConnection()) {
                auto *t = new QTimer(s);
                connect(s, &QTcpSocket::readyRead, t, [this, s, t]() {
                    const QByteArray q = s->readAll();
                    if (stall) return;
                    qint64 left = q.mid(q.indexOf("bytes=") + 6, 12).split(' ').first().toLongLong();
                    s->write("HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(left) + "\r\n\r\n");
                    t->setProperty("left", left);
                    t->start(20);
                });
                connect(t, &QTimer::timeout, s, [this, s, t]() {
                    const qint64 left = t->property("left").toLongLong(), n = qMin<qint64>(left, chunk);
                    if (!n) { t->stop(); return; }
                    s->write(QByteArray(int(n), 'x'));
                    t->setProperty("left", left - n);
                });
            }
        });
    }
};

// Takes chunk bytes every 20 ms per connection and confirms an upload when all of it is in
class FakeUploads : public QTcpServer
{
public:
    QByteArray status = "200 OK";
    int chunk = 25000;
    qint64 taken = 0;
    bool stall = false;
    FakeUploads()
    {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = nextPendingConnection()) {
                s->setReadBufferSize(65536);
                auto *t = new QTimer(s);
                t->start(20);
                connect(t, &QTimer::timeout, s, [this, s]() {
                    if (stall) return;
                    qint64 left = s->property("left").toLongLong();
                    if (!left) {
                        QByteArray head = s->peek(4096);
                        const int end = head.indexOf("\r\n\r\n");
                        if (end < 0) return;
                        s->read(end + 4);
                        head = head.left(end).toLower();
                        left = head.mid(head.indexOf("content-length:") + 15).split('\r').first().trimmed().toLongLong();
                    }
                    const qint64 n = s->read(qMin<qint64>(left, chunk)).size();
                    taken += n;
                    left -= n;
                    s->setProperty("left", left);
                    if (!left) s->write("HTTP/1.1 " + status + "\r\nContent-Length: 2\r\n\r\nok");
                });
            }
        });
    }
};

template <typename F> static bool waitFor(F f, int ms = 3000)
{
    QElapsedTimer t;
    t.start();
    while (!f() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 20);
    return f();
}

static QVariantMap lte(int rsrp, int rsrq, int snr, int earfcn, int ci)
{
    return {{QStringLiteral("rsrp"), rsrp}, {QStringLiteral("rsrq"), rsrq}, {QStringLiteral("rssnr"), snr},
            {QStringLiteral("earfcn"), earfcn}, {QStringLiteral("ci"), ci}, {QStringLiteral("pci"), 1}};
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    app.setOrganizationName(QStringLiteral("test"));
    app.setApplicationName(QStringLiteral("netzmesser"));
    qDBusRegisterMetaType<FakeOfono::Modem>();
    qDBusRegisterMetaType<QList<FakeOfono::Modem>>();
    qDBusRegisterMetaType<QList<QDBusObjectPath>>();

    // Conversion
    using namespace Signal;
    Cell c = fromOfono(QStringLiteral("lte"), true, lte(112, 11, 150, 6300, 7));
    CHECK(c.dbm == -112 && c.rsrq == -11 && c.snr == 15.0 && c.band == QLatin1String("B20 (800 MHz)"));
    CHECK(strengthLevel(c) == 1 && qualityLevel(c) == 4 && verdict(c).startsWith(QLatin1String("Schwaches Signal, aber sauber")));
    CHECK(fromOfono(QStringLiteral("lte"), true, lte(-112, -11, 0, 0, 7)).dbm == -112);
    c = fromOfono(QStringLiteral("lte"), true, lte(80, 19, -30, 1300, 7));
    CHECK(strengthLevel(c) == 4 && qualityLevel(c) == 1 && verdict(c).contains(QStringLiteral("gestört")));
    c = fromOfono(QStringLiteral("lte"), true, lte(INT_MAX, INT_MAX, INT_MAX, INT_MAX, 7));
    CHECK(c.dbm == kNone && c.rsrq == kNone && c.snr == kNone && c.band.isEmpty() && strengthLevel(c) == -1 && qualityLevel(c) == -1);
    CHECK(fromOfono(QStringLiteral("gsm"), true, {{QStringLiteral("signalStrength"), 10}}).dbm == -93);
    CHECK(fromOfono(QStringLiteral("wcdma"), true, {{QStringLiteral("signalStrength"), 99}}).dbm == kNone);
    CHECK(nrBand(636666) == QLatin1String("n78 (3500 MHz)") && nrBand(152600) == QLatin1String("n28 (700 MHz)") && nrBand(kNone).isEmpty());
    CHECK(lteBand(9209).isEmpty() && lteBand(9210) == QLatin1String("B28 (700 MHz)") && lteBand(kNone).isEmpty());

    // Against the bus
    FakeOfono fake;
    QDBusConnection server = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("server"));
    QDBusConnection client = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("client"));
    Meter m(client);
    m.setTiming(40, 6);
    QTcpServer internet;
    CHECK(internet.listen(QHostAddress::LocalHost));
    m.setTarget(QStringLiteral("127.0.0.1"), internet.serverPort());
    fake.services = {{QStringLiteral("wifi"), QStringLiteral("idle"), 90, 2412}, {QStringLiteral("wifi"), QStringLiteral("online"), 60, 5180},
                     {QStringLiteral("cellular"), QStringLiteral("ready"), 40, 0}};
    m.setActive(true);
    CHECK(waitFor([&] { return m.problem().contains(QLatin1String("oFono")); }));

    fake.cells = {{QStringLiteral("lte"), false, lte(90, 12, 100, 1300, 8)}, {QStringLiteral("lte"), true, lte(110, 13, 60, 6300, 7)}};
    CHECK(server.registerVirtualObject(QStringLiteral("/"), &fake, QDBusConnection::SubPath) && server.registerService(QStringLiteral("org.ofono")) && server.registerService(QStringLiteral("net.connman")));
    CHECK(waitFor([&] { return m.now().value(QStringLiteral("dbm")).toInt() == -110; }));
    CHECK(m.problem().isEmpty() && m.sims() == QStringList{QStringLiteral("SIM 1: Testnetz")});
    CHECK(m.now().value(QStringLiteral("percent")).toInt() == 17 && m.now().value(QStringLiteral("tech")).toString() == QLatin1String("4G"));
    CHECK(m.neighbours().size() == 1 && m.neighbours().first().toMap().value(QStringLiteral("dbm")).toInt() == -90);

    // A run, with a change of cell in the middle; the app going to the background must not end it
    m.startRun(QStringLiteral(" Fenster 100% %1 "));
    m.setActive(false);
    CHECK(m.active() && m.measuring());
    waitFor([&] { return m.progress() >= 0.5; });
    fake.cells[1].props = lte(100, 13, 60, 1300, 9);
    CHECK(waitFor([&] { return !m.measuring(); }));
    const QVariantMap run = m.runs().value(0).toMap();
    CHECK(run.value(QStringLiteral("name")).toString() == QLatin1String("Fenster 100% %1") && run.value(QStringLiteral("samples")).toInt() == 6);
    CHECK(run.value(QStringLiteral("min")).toInt() == -110 && run.value(QStringLiteral("max")).toInt() == -100);
    CHECK(run.value(QStringLiteral("dbm")).toDouble() > -110 && run.value(QStringLiteral("dbm")).toDouble() < -100);
    CHECK(run.value(QStringLiteral("changes")).toInt() == 1 && run.value(QStringLiteral("gaps")).toInt() == 0);
    std::printf("%s\n", qPrintable(m.report()));
    CHECK(!m.report().contains(QLatin1String("Testnetz")) && m.report().contains(QLatin1String("Fenster 100% %1: 4G")));

    // Wi-Fi: the connected one counts, and the test went over it
    CHECK(m.link().value(QStringLiteral("via")).toString() == QLatin1String("wifi") && m.link().value(QStringLiteral("mobile")).toBool());
    CHECK(m.link().value(QStringLiteral("wifiDbm")).toInt() == -60 && m.link().value(QStringLiteral("wifiBand")).toString() == QLatin1String("5 GHz"));
    CHECK(run.value(QStringLiteral("via")).toString() == QLatin1String("WLAN") && run.value(QStringLiteral("wifiDbm")).toInt() == -60);
    CHECK(run.value(QStringLiteral("tried")).toInt() >= 5 && run.value(QStringLiteral("lost")).toInt() == 0 && run.contains(QStringLiteral("ping")));
    CHECK(run.value(QStringLiteral("internetLevel")).toInt() == 3 && !m.report().contains(QLatin1String("Heimnetz")));

    // Mobile only, and nothing answers
    fake.services = {{QStringLiteral("cellular"), QStringLiteral("ready"), 40, 0}};
    CHECK(waitFor([&] { return m.link().value(QStringLiteral("via")).toString() == QLatin1String("cellular"); }));
    internet.close();
    m.startRun(QStringLiteral("mobil"));
    CHECK(waitFor([&] { return !m.measuring(); }));
    const QVariantMap lost = m.runs().value(0).toMap();
    CHECK(lost.value(QStringLiteral("via")).toString() == QLatin1String("Mobilfunk") && !lost.contains(QStringLiteral("wifiDbm")) && !lost.contains(QStringLiteral("ping")));
    CHECK(lost.value(QStringLiteral("lost")).toInt() == lost.value(QStringLiteral("tried")).toInt() && lost.value(QStringLiteral("internetLevel")).toInt() == 0);

    // Speed: 3 downloads x 25 kB / 20 ms = 30 Mbit/s, ended by time
    {
        const int before = m.runs().size();
        FakeDownloads dl;
        CHECK(dl.listen(QHostAddress::LocalHost));
        m.speed().setTarget(QStringLiteral("http://127.0.0.1:%1/down?bytes=%2").arg(dl.serverPort()).arg(QStringLiteral("%1")));
        m.speed().setTiming(1500, 300);
        CHECK(m.downloadLimitMb() == 30 && m.uploadLimitMb() == 15);
        m.startSpeed(QStringLiteral("Balkon"), false);
        m.startRun(QStringLiteral("nicht gleichzeitig"));
        m.setActive(false);
        CHECK(m.speedRunning() && !m.measuring() && m.active());
        CHECK(waitFor([&] { return m.speedMbit() > 5 && m.speedProgress() > 0.3; }));
        CHECK(waitFor([&] { return !m.speedRunning(); }));
        const QVariantMap r = m.runs().value(0).toMap();
        const double mbit = r.value(QStringLiteral("mbit")).toDouble();
        std::printf("%.1f Mbit/s\n", mbit);
        CHECK(m.runs().size() == before + 1 && mbit > 18 && mbit < 36 && r.value(QStringLiteral("via")).toString() == QLatin1String("Mobilfunk"));
        CHECK(r.value(QStringLiteral("name")).toString() == QLatin1String("Balkon") && r.value(QStringLiteral("dbm")).toInt() == -100);
        CHECK(m.report().contains(QLatin1String("Balkon: Download ")) && m.report().section(QLatin1Char('\n'), 0, 0).endsWith(QLatin1String("Mobilfunk")));
        CHECK(!m.report().contains(QLatin1String("0000")) && !m.report().contains(QLatin1String("9999")));
        // Ended by the data limit, never more than that
        dl.chunk = 400000;
        m.speed().start(3000000);
        CHECK(waitFor([&] { return !m.speedRunning(); }));
        CHECK(m.speed().bytes() == 3000000 && m.speedMbit() > 0 && m.runs().size() == before + 2);
        // Refused: the error page is no measurement
        dl.status = "429 Too Many Requests";
        m.startSpeed(QString(), false);
        CHECK(waitFor([&] { return !m.speedRunning(); }));
        CHECK(!m.speedProblem().isEmpty() && m.runs().size() == before + 2);
        // Nothing arrives; cancelled; server gone
        dl.stall = true;
        m.startSpeed(QString(), false);
        CHECK(waitFor([&] { return !m.speedRunning(); }) && m.speedProblem().contains(QLatin1String("keine Daten")));
        m.startSpeed(QString(), false);
        m.cancelSpeed();
        CHECK(!m.speedRunning() && m.speedProblem().isEmpty());
        dl.close();
        m.startSpeed(QString(), false);
        CHECK(waitFor([&] { return !m.speedRunning(); }) && m.speedProblem().contains(QLatin1String("nicht erreichbar")));
        CHECK(m.runs().size() == before + 2);
        m.removeRun(0);
        m.removeRun(0);
    }

    // Upload: 3 x 25 kB / 20 ms = 30 Mbit/s, ended by time
    {
        const int before = m.runs().size();
        FakeUploads ul;
        CHECK(ul.listen(QHostAddress::LocalHost));
        m.speed().setUploadTarget(QStringLiteral("http://127.0.0.1:%1/up").arg(ul.serverPort()));
        m.speed().setTiming(3000, 500);
        m.startSpeed(QString(), true);
        CHECK(m.speedRunning() && m.speedUpload());
        CHECK(waitFor([&] { return !m.speedRunning(); }, 6000));
        const QVariantMap r = m.runs().value(0).toMap();
        const double mbit = r.value(QStringLiteral("mbit")).toDouble();
        std::printf("up %.1f Mbit/s\n", mbit);
        CHECK(m.runs().size() == before + 1 && mbit > 18 && mbit < 33 && r.value(QStringLiteral("name")).toString() == QLatin1String("Upload"));
        CHECK(m.report().contains(QLatin1String("Upload: Upload ")) && !m.report().contains(QLatin1String("Upload: Download")));
        // A weak network: 3 x 300 B / 20 ms = 0.36 Mbit/s. The send buffers must not count.
        ul.chunk = 300;
        m.speed().startUpload(15000000);
        CHECK(waitFor([&] { return !m.speedRunning(); }, 6000));
        std::printf("up weak %.2f Mbit/s\n", m.speedMbit());
        CHECK(m.speedMbit() > 0.2 && m.speedMbit() < 0.5);
        // Ended by the data limit, never more than that
        ul.chunk = 400000;
        waitFor([] { return false; }, 200); // what is left of the cancelled uploads
        ul.taken = 0;
        m.speed().startUpload(1000000);
        CHECK(waitFor([&] { return !m.speedRunning(); }, 6000));
        CHECK(m.speed().bytes() == 1000000 && m.speedMbit() > 0);
        std::printf("limit %lld %lld %.1f\n", (long long)m.speed().bytes(), (long long)ul.taken, m.speedMbit());
        CHECK(ul.taken == 1000000);
        // Refused, stalled, cancelled
        const int saved = m.runs().size();
        ul.status = "429 Too Many Requests";
        m.startSpeed(QString(), true);
        CHECK(waitFor([&] { return !m.speedRunning(); }) && m.speedProblem().contains(QLatin1String("keine weitere Messung")));
        ul.stall = true;
        m.speed().setTiming(500, 100);
        m.startSpeed(QString(), true);
        CHECK(waitFor([&] { return !m.speedRunning(); }) && m.speedProblem().contains(QStringLiteral("keine Daten bestätigt")));
        m.startSpeed(QString(), true);
        m.cancelSpeed();
        CHECK(!m.speedRunning() && m.speedProblem().isEmpty() && m.runs().size() == saved);
        while (m.runs().size() > before) m.removeRun(0);
    }

    // The name cannot be looked up, no connection at all
    fake.services.clear();
    m.setTarget(QStringLiteral("gibt-es-nicht.invalid"), 443);
    m.setTiming(40, 2);
    CHECK(waitFor([&] { return m.link().value(QStringLiteral("via")).toString().isEmpty(); }));
    m.startRun(QStringLiteral("offline"));
    CHECK(waitFor([&] { return !m.measuring(); }, 12000));
    CHECK(m.runs().value(0).toMap().value(QStringLiteral("internetText")).toString().contains(QLatin1String("nicht verbunden")));
    std::printf("%s\n", qPrintable(m.report()));
    m.removeRun(0);
    m.removeRun(0);
    m.setTarget(QStringLiteral("127.0.0.1"), 1);
    m.setTiming(40, 6);

    // 5G NSA: the phone says 5G, both cells are in use
    fake.tech = QStringLiteral("nr");
    fake.cells << FakeCell{QStringLiteral("nr"), true, {{QStringLiteral("ssRsrp"), 95}, {QStringLiteral("nrarfcn"), 636666}, {QStringLiteral("nci"), qlonglong(5)}}};
    CHECK(waitFor([&] { return m.now().value(QStringLiteral("tech")).toString() == QLatin1String("5G") && m.now().value(QStringLiteral("dbm")).toInt() == -95; }));

    // No network for a whole run, then flight mode
    fake.status = QStringLiteral("searching");
    fake.cells.clear();
    CHECK(waitFor([&] { return !m.now().value(QStringLiteral("network")).toBool(); }));
    m.startRun(QString());
    CHECK(waitFor([&] { return !m.measuring(); }));
    CHECK(m.runs().value(0).toMap().value(QStringLiteral("gaps")).toInt() == 6 && !m.runs().value(0).toMap().contains(QStringLiteral("dbm")));
    fake.online = false;
    CHECK(waitFor([&] { return m.problem().contains(QLatin1String("Flugmodus")); }));
    fake.online = true;
    CHECK(waitFor([&] { return m.problem().isEmpty(); }));

    // Runs survive a restart; stopping ends the modem's updates; nothing but questions was sent
    CHECK(Meter(client).runs().size() == 2);
    m.removeRun(0);
    CHECK(Meter(client).runs().size() == 1);
    m.setActive(false);
    CHECK(waitFor([&] { return fake.unsubscribed > 0; }));
    CHECK(fake.forbidden.isEmpty());

    std::printf(failed ? "%d FAILED\n" : "all good\n", failed);
    return failed ? 1 : 0;
}
