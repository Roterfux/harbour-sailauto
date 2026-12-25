// Meter against a fake oFono on a private bus:  dbus-run-session ./netzmesser-selftest
#include "meter.h"
#include "ausfaelle.h"
#include "modemreset.h"
#include "waechter.h"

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
#include <QThread>
#include <QFile>
#include <QDBusVariant>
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
    bool flight = false, call = false, denied = false, healedByReset = false;
    QStringList switched;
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
                p.insert(QStringLiteral("CellId"), QVariant::fromValue(uint(4711)));
                p.insert(QStringLiteral("LocationAreaCode"), QVariant::fromValue(ushort(815)));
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
        if (key == QLatin1String("Manager.GetProperties")) return bus.send(m.createReply(QVariantMap{{QStringLiteral("OfflineMode"), flight}}));
        if (key == QLatin1String("SimManager.GetProperties"))
            return bus.send(m.createReply(QVariantMap{{QStringLiteral("Present"), !second}, {QStringLiteral("PinRequired"), QStringLiteral("none")}}));
        if (key == QLatin1String("VoiceCallManager.GetCalls")) return bus.send(m.createReply(QVariant::fromValue(call ? modems() : QList<Modem>())));
        if (key == QLatin1String("Modem.SetProperty")) {
            if (denied) return bus.send(m.createErrorReply(QStringLiteral("org.ofono.Error.AccessDenied"), QString()));
            const bool on = m.arguments().value(1).value<QDBusVariant>().variant().toBool();
            switched << (on ? QStringLiteral("an") : QStringLiteral("aus"));
            online = on;
            if (on && healedByReset) status = QStringLiteral("registered");
            return bus.send(m.createReply());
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

typedef QMap<QString, OutageLog::Seen> SeenMap;
static SeenMap seen(const char *state, const char *cell = "")
{
    OutageLog::Seen s;
    s.state = QLatin1String(state);
    s.cell = QLatin1String(cell);
    s.tech = QStringLiteral("4G");
    s.percent = 12;
    return {{QStringLiteral("/ril_0"), s}};
}

// The log alone, with a made-up clock
static void testLog(const QString &file)
{
    const QString slot = QStringLiteral("/ril_0");
    OutageLog l(file);
    qint64 t = 1000000;
    l.begin(QStringLiteral("boot1"), t);
    l.see(seen("suche"), t); // never had network: no outage
    l.see(seen("suche"), t += 1000);
    CHECK(l.outages().isEmpty());
    l.see(seen("netz", "ab12"), t += 10);
    l.see(seen("suche"), t += 10); // a short gap
    CHECK(l.nextLook(t) == t + 20 && l.resetDue(slot) == 0);
    l.see(seen("netz", "ab12"), t += 15);
    CHECK(l.outages().isEmpty() && l.nextLook(t) == 0);
    // Back by itself, nothing in reach
    const qint64 lost = t += 100;
    l.see(seen("suche"), lost);
    l.see(seen("suche"), t += 20);
    CHECK(l.outages().size() == 1 && l.outages()[0].kept && l.resetDue(slot) == lost + 180 && l.outages()[0].last.cell == QLatin1String("ab12"));
    l.noteCells(slot, 0);
    l.see(seen("netz"), t += 600);
    CHECK(l.outages()[0].to == t && l.outages()[0].cause().isEmpty() && l.outages()[0].verdict().contains(QLatin1String("Funkloch")));
    // Restarts: due at growing distances; the second one helps
    l.see(seen("suche"), t += 100);
    l.see(seen("suche"), t += 20);
    l.noteCells(slot, 3);
    l.note(slot, QStringLiteral("reset"), t += 160);
    l.see(seen("modem"), t += 1);
    l.see(seen("suche"), t += 5);
    CHECK(l.resetDue(slot) == t - 6 + 720 && !l.outages()[1].has("modem"));
    l.note(slot, QStringLiteral("reset"), t += 714);
    CHECK(l.resetDue(slot) == t + 2700);
    l.see(seen("netz"), t += 15);
    CHECK(l.outages()[1].cause() == QLatin1String("reset") && l.outages()[1].verdict().contains(QLatin1String("Treiber")));
    // Flight mode by hand: no outage of its own, but the cure of one
    l.see(seen("flug"), t += 100);
    l.see(seen("modem"), t += 5000);
    l.see(seen("suche"), t += 30);
    CHECK(l.outages().size() == 2);
    l.see(seen("netz"), t += 30);
    l.see(seen("suche"), t += 200);
    l.see(seen("suche"), t += 300);
    l.see(seen("flug"), t += 10);
    CHECK(l.resetDue(slot) == 0);
    l.see(seen("suche"), t += 30);
    l.see(seen("netz"), t += 10);
    CHECK(l.outages().size() == 3 && l.outages()[2].cause() == QLatin1String("flugaus"));
    // Flight mode long ago is not what helped
    l.see(seen("suche"), t += 300);
    l.see(seen("flug"), t += 100);
    l.see(seen("suche"), t += 10);
    l.see(seen("netz"), t += 2000);
    CHECK(l.outages()[3].cause().isEmpty());
    // Only switching the phone off and on helps; the outage survives it
    l.see(seen("suche"), t += 300);
    l.see(seen("suche"), t += 60);
    {
        OutageLog again(file);
        again.begin(QStringLiteral("boot2"), t += 90);
        CHECK(again.outages().size() == 5 && again.open(slot));
        again.see(seen("modem"), t += 1);
        again.see(seen("netz"), t += 40);
        CHECK(again.outages()[4].cause() == QLatin1String("neustart") && !again.open(slot));
        // Shutting down looks like a dead service: nothing may be left of it
        again.see(seen("dienst"), t += 400);
        CHECK(again.open(slot) && !again.open(slot)->kept);
    }
    l.begin(QStringLiteral("boot3"), t += 60);
    CHECK(l.outages().size() == 5);
    // No network after a start: an outage, but only after the time registering may take
    l.see(seen("suche"), t += 1);
    CHECK(l.outages().size() == 5 && l.nextLook(t) == t + 299);
    l.see(seen("suche"), t += 300);
    l.see(seen("suche"), t += 20);
    CHECK(l.outages().size() == 6);
    l.see(seen("netz"), t += 10);
    // The service crashes and is back at once: kept, however short
    l.see(seen("dienst"), t += 400);
    l.see(seen("netz"), t += 3);
    CHECK(l.outages().size() == 7 && l.outages()[6].cause() == QLatin1String("dienstda"));
    // The log itself was interrupted
    l.see(seen("suche"), t += 400);
    l.see(seen("suche"), t += 30);
    l.begin(QStringLiteral("boot3"), t += 10);
    l.see(seen("netz"), t += 10);
    CHECK(l.outages()[7].verdict().contains(QLatin1String("lief zwischendurch nicht")));
    CHECK(l.tag(QStringLiteral("815/4711")).size() == 4 && l.tag(QString()).isEmpty());
    for (int i = 0; i < 120; ++i) { l.see(seen("suche"), t += 300); l.see(seen("suche"), t += 30); l.see(seen("netz"), t += 10); }
    CHECK(l.outages().size() == 100);
    std::printf("%s\n", qPrintable(l.report(t).section(QLatin1Char('\n'), 0, 0)));
}

// The service against the bus, and the restart of the modem
static void testWatcher(FakeOfono &fake, QDBusConnection &server, const QDBusConnection &client, const QString &file)
{
    const QString slot = QStringLiteral("/ril_0");
    const auto tell = [&server, slot](const char *iface, const char *name, const QVariant &v) {
        QDBusMessage s = QDBusMessage::createSignal(slot, QLatin1String(iface), QStringLiteral("PropertyChanged"));
        s << QLatin1String(name) << QVariant::fromValue(QDBusVariant(v));
        server.send(s);
    };
    const auto setStatus = [&](const char *s) { fake.status = QLatin1String(s); tell("org.ofono.NetworkRegistration", "Status", fake.status); };
    const auto restart = [&](int pause) { // in its own thread, as it blocks
        struct T : QThread {
            int result = -1, pause;
            void run() override
            {
                QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("helfer"));
                result = ModemReset::run(bus, QStringLiteral("/ril_0"), pause);
            }
        } t;
        t.pause = pause;
        t.start();
        waitFor([&] { return t.isFinished(); }, 5000);
        t.wait();
        QDBusConnection::disconnectFromBus(QStringLiteral("helfer"));
        return t.result;
    };

    fake.status = QStringLiteral("registered");
    fake.switched.clear();
    CHECK(restart(5) == ModemReset::NotNeeded);
    fake.status = QStringLiteral("searching");
    fake.call = true;
    CHECK(restart(5) == ModemReset::Call);
    fake.call = false;
    fake.flight = true;
    CHECK(restart(5) == ModemReset::NotNeeded);
    fake.flight = false;
    fake.denied = true;
    CHECK(restart(5) == ModemReset::Denied && fake.switched.isEmpty() && fake.online);
    fake.denied = false;
    CHECK(restart(5) == ModemReset::Done && fake.switched == (QStringList{QStringLiteral("aus"), QStringLiteral("an")}) && fake.online);
    fake.switched.clear();

    fake.status = QStringLiteral("registered");
    const int before = fake.unsubscribed;
    Watcher w(client, file);
    OutageLog::Times times;
    times.keepSearching = 1;
    times.resets = {2, 100};
    w.log().setTimes(times);
    w.setCellWait(50);
    bool allowed = false;
    int asked = 0, wake = -2;
    w.setResetAllowed([&] { return allowed; });
    w.setResetter([&](const QString &path, const std::function<void(int)> &done) {
        ++asked;
        CHECK(path == QLatin1String("/ril_0"));
        const int r = restart(5);
        QTimer::singleShot(0, &w, [done, r] { done(r); });
    });
    QObject::connect(&w, &Watcher::wake, [&](int s) { wake = s; });
    w.start(QStringLiteral("boot1"));
    CHECK(waitFor([&] { return fake.unsubscribed > before && wake == -1; })); // the new cell was looked at, then sleep
    CHECK(w.log().state(slot) == QLatin1String("netz") && w.log().knownSlots() == QStringList{slot});

    // Lost, and back by itself
    tell("org.ofono.NetworkRegistration", "Strength", QVariant::fromValue(uchar(5)));
    setStatus("searching");
    CHECK(waitFor([&] { return w.log().open(slot) && w.log().open(slot)->cells > 0; }, 5000));
    CHECK(w.log().open(slot)->last.band == QLatin1String("B3 (1800 MHz)") && w.log().open(slot)->last.cell.size() == 4 && w.log().open(slot)->last.percent == 5);
    CHECK(waitFor([&] { return wake == -1; }) && asked == 0); // restarts are not allowed: nothing to wake up for
    // Allowed now: the restart brings it back
    allowed = fake.healedByReset = true;
    w.look();
    CHECK(waitFor([&] { return !w.log().open(slot); }, 6000));
    CHECK(asked == 1 && w.log().outages().size() == 1 && w.log().outages()[0].cause() == QLatin1String("reset"));
    CHECK(fake.switched == (QStringList{QStringLiteral("aus"), QStringLiteral("an")}) && waitFor([&] { return wake == -1; }));

    // oFono dies and comes back
    server.unregisterService(QStringLiteral("org.ofono"));
    CHECK(waitFor([&] { return w.log().state(slot) == QLatin1String("dienst"); }));
    server.registerService(QStringLiteral("org.ofono"));
    CHECK(waitFor([&] { return w.log().outages().size() == 2 && !w.log().open(slot); }) && w.log().outages()[1].cause() == QLatin1String("dienstda"));

    // What the app shows
    Outages o(file);
    CHECK(o.items().size() == 2 && o.items()[1].toMap().value(QStringLiteral("details")).toString().contains(QLatin1String("automatisch neu gestartet")));
    std::printf("%s\n", qPrintable(o.report()));
    CHECK(!o.report().contains(QLatin1String("4711")) && !o.report().contains(QLatin1String("Testnetz")));
    QFile f(file);
    CHECK(f.open(QIODevice::ReadOnly) && !f.readAll().contains("4711"));
    o.setProgram(QStringLiteral("false"));
    o.setEnabled(true);
    CHECK(waitFor([&] { return !o.busy(); }) && !o.enabled() && !o.problem().isEmpty());
    o.setProgram(QStringLiteral("true"));
    o.setEnabled(true);
    CHECK(waitFor([&] { return !o.busy(); }) && o.enabled() && o.problem().isEmpty());
    o.setAutoReset(true);
    CHECK(o.autoReset());
    o.clear();
    CHECK(waitFor([&] { return !o.busy(); }) && o.items().isEmpty() && !QFile::exists(file));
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
    CHECK(fake.forbidden.isEmpty() && fake.switched.isEmpty());

    testLog(dir.path() + QStringLiteral("/log/a.json"));
    fake.tech = QStringLiteral("lte");
    fake.cells = {{QStringLiteral("lte"), false, lte(90, 12, 100, 6300, 8)}, {QStringLiteral("lte"), true, lte(100, 13, 60, 1300, 9)}};
    testWatcher(fake, server, client, dir.path() + QStringLiteral("/log/b.json"));
    CHECK(fake.forbidden.isEmpty());

    std::printf(failed ? "%d FAILED\n" : "all good\n", failed);
    return failed ? 1 : 0;
}
