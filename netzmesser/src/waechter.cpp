#include "waechter.h"
#include "dbusfragen.h"
#include "modemreset.h"
#include "signalwerte.h"

#include <QDBusArgument>
#include <QDBusObjectPath>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QDateTime>
#include <memory>

using namespace Bus;

namespace {
qint64 now() { return QDateTime::currentMSecsSinceEpoch() / 1000; }

QVariant plain(const QVariant &v) { return v.userType() == qMetaTypeId<QDBusVariant>() ? v.value<QDBusVariant>().variant() : v; }
} // namespace

Watcher::Watcher(const QDBusConnection &bus, const QString &file, QObject *parent) : QObject(parent), m_bus(bus), m_log(file)
{
    m_soon.setSingleShot(true);
    m_soon.setInterval(500); // changes come in groups
    connect(&m_soon, &QTimer::timeout, this, &Watcher::look);
    m_later.setSingleShot(true);
    connect(&m_later, &QTimer::timeout, this, &Watcher::look);
}

void Watcher::start(const QString &bootId)
{
    m_log.begin(bootId, now());
    const QString ofono = QStringLiteral("org.ofono"), changed = QStringLiteral("PropertyChanged");
    m_bus.connect(ofono, QString(), QStringLiteral("org.ofono.NetworkRegistration"), changed, this, SLOT(netChanged(QDBusMessage)));
    m_bus.connect(ofono, QString(), QStringLiteral("org.ofono.Modem"), changed, this, SLOT(propertyChanged(QDBusMessage)));
    m_bus.connect(ofono, QString(), QStringLiteral("org.ofono.SimManager"), changed, this, SLOT(propertyChanged(QDBusMessage)));
    m_bus.connect(QStringLiteral("net.connman"), QStringLiteral("/"), QStringLiteral("net.connman.Manager"), changed, this, SLOT(propertyChanged(QDBusMessage)));
    auto *w = new QDBusServiceWatcher(ofono, m_bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(w, &QDBusServiceWatcher::serviceOwnerChanged, this, [this]() { look(); }); // at once: oFono is back after 3 s
    look();
}

void Watcher::netChanged(const QDBusMessage &m)
{
    const QString name = m.arguments().value(0).toString();
    if (name == QLatin1String("Strength")) // often: remembered, nothing else
        m_log.notePercent(m.path(), plain(m.arguments().value(1)).toInt());
    else if (name == QLatin1String("Status") || name == QLatin1String("Technology") || name == QLatin1String("CellId"))
        m_soon.start();
}

void Watcher::propertyChanged(const QDBusMessage &m)
{
    static const QStringList wanted{QStringLiteral("Online"), QStringLiteral("Powered"), QStringLiteral("Interfaces"), QStringLiteral("Present"),
                                    QStringLiteral("PinRequired"), QStringLiteral("OfflineMode")};
    if (wanted.contains(m.arguments().value(0).toString())) m_soon.start();
}

void Watcher::look()
{
    if (!m_resetting.isEmpty()) return; // the modem going off is our own doing; the end of it calls look()
    if (m_looking) { m_again = true; return; }
    m_looking = true;
    emit wake(0);
    QDBusMessage connman = QDBusMessage::createMethodCall(QStringLiteral("net.connman"), QStringLiteral("/"),
                                                          QStringLiteral("net.connman.Manager"), QStringLiteral("GetProperties"));
    connman.setAutoStartService(false);
    askAll(m_bus, {question(QStringLiteral("/"), "org.ofono.Manager", "GetModems"), connman}, this, [this](const QVector<QDBusMessage> &r) {
        if (isReply(r[1], 1)) m_offline = mapOf(r[1].arguments().first()).value(QStringLiteral("OfflineMode")).toBool();
        auto seen = std::make_shared<QMap<QString, OutageLog::Seen>>();
        const bool alive = isReply(r[0], 1);
        for (const QString &slot : m_log.knownSlots())
            (*seen)[slot].state = m_offline ? QStringLiteral("flug") : alive ? QStringLiteral("modem") : QStringLiteral("dienst");
        QStringList online;
        QVector<QDBusMessage> q;
        if (alive && !m_offline)
            for (const Modem &m : modemsOf(r[0])) {
                if (!m.props.value(QStringLiteral("Online")).toBool()) continue;
                online << m.path;
                q << question(m.path, "org.ofono.NetworkRegistration", "GetProperties") << question(m.path, "org.ofono.SimManager", "GetProperties");
            }
        askAll(m_bus, q, this, [this, seen, online](const QVector<QDBusMessage> &r) {
            for (int i = 0; i < online.size(); ++i) {
                OutageLog::Seen s;
                if (isReply(r[2 * i], 1)) {
                    const QVariantMap p = mapOf(r[2 * i].arguments().first());
                    const QString status = p.value(QStringLiteral("Status")).toString();
                    s.state = status == QLatin1String("registered") || status == QLatin1String("roaming") ? QStringLiteral("netz")
                            : status == QLatin1String("denied") ? QStringLiteral("gesperrt") : QStringLiteral("suche");
                    s.tech = Signal::techName(p.value(QStringLiteral("Technology")).toString());
                    if (p.contains(QStringLiteral("CellId")))
                        s.cell = m_log.tag(p.value(QStringLiteral("LocationAreaCode")).toString() + QLatin1Char('/') + p.value(QStringLiteral("CellId")).toString());
                    s.band = m_bands.value(s.cell);
                    s.percent = p.value(QStringLiteral("Strength"), -1).toInt();
                } else {
                    const QVariantMap sim = isReply(r[2 * i + 1], 1) ? mapOf(r[2 * i + 1].arguments().first()) : QVariantMap();
                    const QString pin = sim.value(QStringLiteral("PinRequired"), QStringLiteral("none")).toString();
                    s.state = sim.contains(QStringLiteral("Present")) && !sim.value(QStringLiteral("Present")).toBool() ? QStringLiteral("sim")
                            : pin != QLatin1String("none") ? QStringLiteral("pin") : QStringLiteral("modem");
                }
                (*seen)[online[i]] = s;
            }
            take(*seen);
        });
    });
}

void Watcher::take(const QMap<QString, OutageLog::Seen> &seen)
{
    m_looking = false;
    const qint64 t = now();
    m_log.see(seen, t);
    m_seen = seen;
    for (auto it = seen.begin(); it != seen.end(); ++it) {
        const OutageLog::Outage *o = m_log.open(it.key());
        const bool newCell = it.value().state == QLatin1String("netz") && !it.value().cell.isEmpty() && !m_bands.contains(it.value().cell);
        const bool unseen = o && o->kept && o->cells < 0 && it.value().state == QLatin1String("suche");
        if (newCell || unseen) lookAtCells(it.key());
        const qint64 due = m_log.resetDue(it.key());
        if (due && due <= t && m_resetting.isEmpty() && m_cellsFor.isEmpty() && m_reset && m_allowed && m_allowed()) {
            const QString slot = m_resetting = it.key();
            m_reset(slot, [this, slot](int result) {
                m_resetting.clear();
                if (result != ModemReset::NotNeeded)
                    m_log.note(slot, result == ModemReset::Done ? QStringLiteral("reset")
                                   : result == ModemReset::Call ? QStringLiteral("resetspaeter")
                                   : result == ModemReset::Denied ? QStringLiteral("resetverboten") : QStringLiteral("resetfehler"), now());
                look();
            });
        }
    }
    if (m_again) { m_again = false; look(); return; }
    plan();
}

// GetCells makes oFono ask the modem every 5 s until Unsubscribe
void Watcher::lookAtCells(const QString &slot)
{
    if (!m_cellsFor.isEmpty() || !m_resetting.isEmpty()) return;
    m_cellsFor = slot;
    m_bus.asyncCall(question(slot, "org.nemomobile.ofono.CellInfo", "GetCells"), kTimeoutMs);
    QTimer::singleShot(m_cellWait, this, [this, slot]() {
        askAll(m_bus, {question(slot, "org.nemomobile.ofono.CellInfo", "GetCells")}, this,
               [this, slot](const QVector<QDBusMessage> &r) { takeCells(slot, r[0]); });
    });
}

void Watcher::takeCells(const QString &slot, const QDBusMessage &getCells)
{
    QVector<QDBusMessage> q;
    if (isReply(getCells, 1))
        for (const QDBusObjectPath &c : qdbus_cast<QList<QDBusObjectPath>>(getCells.arguments().first()))
            q << question(c.path(), "org.nemomobile.ofono.Cell", "GetAll");
    const bool answered = isReply(getCells, 1);
    askAll(m_bus, q, this, [this, slot, answered](const QVector<QDBusMessage> &r) {
        m_bus.asyncCall(question(slot, "org.nemomobile.ofono.CellInfo", "Unsubscribe"));
        m_cellsFor.clear();
        const OutageLog::Seen s = m_seen.value(slot);
        int cells = 0;
        QString band;
        for (const QDBusMessage &m : r) {
            if (!isReply(m, 4)) continue;
            const QVariantList a = m.arguments();
            const Signal::Cell c = Signal::fromOfono(a[1].toString(), a[2].toBool(), mapOf(a[3]));
            if (c.dbm != Signal::kNone) ++cells;
            if (c.registered && Signal::techName(c.type) == s.tech) band = c.band;
        }
        if (s.state == QLatin1String("netz")) {
            if (!s.cell.isEmpty()) m_bands[s.cell] = band;
            if (m_bands.size() > 500) m_bands.clear();
        } else {
            m_log.noteCells(slot, answered ? cells : 0);
        }
        look(); // with the band
    });
}

void Watcher::plan()
{
    m_later.stop();
    if (!m_cellsFor.isEmpty() || !m_resetting.isEmpty()) { emit wake(0); return; }
    const qint64 t = now();
    qint64 next = m_log.nextLook(t);
    if (m_allowed && m_allowed())
        for (const QString &slot : m_log.knownSlots()) {
            const qint64 due = m_log.resetDue(slot);
            if (due && (!next || due < next)) next = qMax(due, t + 1);
        }
    if (!next) { emit wake(-1); return; }
    m_later.start(int(qMin<qint64>(next - t, 86400) * 1000));
    emit wake(int(next - t));
}
