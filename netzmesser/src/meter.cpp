#include "meter.h"

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QJsonDocument>
#include <QMap>
#include <QSettings>
#include <algorithm>
#include <functional>
#include <memory>

using Signal::Cell;

namespace {
const int kTimeoutMs = 4000;
const int kHistory = 60; // 5 minutes
const int kMaxRuns = 50;

QDBusMessage question(const QString &path, const char *iface, const char *method)
{
    QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.ofono"), path, QLatin1String(iface), QLatin1String(method));
    m.setAutoStartService(false);
    return m;
}

// All at once, without blocking; done() gets the answers in the order of the questions
void askAll(const QDBusConnection &bus, const QVector<QDBusMessage> &questions, QObject *context,
            const std::function<void(const QVector<QDBusMessage> &)> &done)
{
    if (questions.isEmpty()) {
        done(questions);
        return;
    }
    struct Round { QVector<QDBusMessage> answers; int open; };
    auto round = std::make_shared<Round>();
    round->answers.resize(questions.size());
    round->open = questions.size();
    for (int i = 0; i < questions.size(); ++i) {
        auto *w = new QDBusPendingCallWatcher(bus.asyncCall(questions[i], kTimeoutMs), context);
        QObject::connect(w, &QDBusPendingCallWatcher::finished, context, [round, i, done](QDBusPendingCallWatcher *w) {
            w->deleteLater();
            round->answers[i] = w->reply();
            if (--round->open == 0) done(round->answers);
        });
    }
}

bool isReply(const QDBusMessage &m, int arguments)
{
    return m.type() == QDBusMessage::ReplyMessage && m.arguments().size() >= arguments;
}

QVariantMap mapOf(const QVariant &v)
{
    return v.userType() == qMetaTypeId<QDBusArgument>() ? qdbus_cast<QVariantMap>(v.value<QDBusArgument>()) : v.toMap();
}

QVariantMap cellMap(const Cell &c)
{
    QVariantMap m;
    m.insert(QStringLiteral("tech"), Signal::techName(c.type));
    m.insert(QStringLiteral("band"), c.band);
    m.insert(QStringLiteral("registered"), c.registered);
    if (c.dbm != Signal::kNone) m.insert(QStringLiteral("dbm"), c.dbm);
    if (c.rsrq != Signal::kNone) m.insert(QStringLiteral("rsrq"), c.rsrq);
    if (c.snr != Signal::kNone) m.insert(QStringLiteral("snr"), c.snr);
    m.insert(QStringLiteral("strength"), Signal::strengthLevel(c));
    m.insert(QStringLiteral("strengthText"), Signal::levelText(Signal::strengthLevel(c)));
    m.insert(QStringLiteral("quality"), Signal::qualityLevel(c));
    m.insert(QStringLiteral("qualityText"), Signal::levelText(Signal::qualityLevel(c)));
    return m;
}

QString mostOften(const QMap<QString, int> &counts)
{
    QString best;
    int n = 0;
    for (auto it = counts.begin(); it != counts.end(); ++it)
        if (it.value() > n) { best = it.key(); n = it.value(); }
    return best;
}

struct Mean {
    double sum = 0;
    int n = 0;
    void add(double v) { sum += v; ++n; }
    void put(QVariantMap &m, const char *key) const { if (n) m.insert(QLatin1String(key), qRound(sum / n * 10) / 10.0); }
};
} // namespace

const Cell *Meter::Sim::main() const
{
    // With 5G NSA a 4G and a 5G cell can be in use together: take the one the phone names
    const Cell *best = nullptr;
    for (const Cell &c : cells) {
        if (!c.registered) continue;
        if (!best) best = &c;
        const bool named = Signal::techName(c.type) == Signal::techName(tech);
        const bool bestNamed = Signal::techName(best->type) == Signal::techName(tech);
        if (named && !bestNamed) best = &c;
    }
    return best;
}

Meter::Meter(const QDBusConnection &bus, QObject *parent) : QObject(parent), m_bus(bus)
{
    m_problem = QStringLiteral("Warte auf die ersten Werte …");
    m_timer.setInterval(5000); // oFono asks the modem every 5 s, more often brings nothing
    connect(&m_timer, &QTimer::timeout, this, &Meter::poll);
    connect(&m_speed, &SpeedTest::progressed, this, &Meter::speedChanged);
    connect(&m_speed, &SpeedTest::finished, this, &Meter::speedDone);
    m_runs = QJsonDocument::fromJson(QSettings().value(QStringLiteral("runs")).toByteArray()).toVariant().toList();
}

void Meter::setTiming(int intervalMs, int samplesPerRun)
{
    m_timer.setInterval(intervalMs);
    m_wanted = samplesPerRun;
}

void Meter::setActive(bool on)
{
    if (on == active() || (!on && (m_measuring || speedRunning()))) return;
    if (on) {
        m_timer.start();
        poll();
    } else {
        m_timer.stop();
        // Otherwise oFono keeps asking the modem every 5 s, which costs battery
        for (const Sim &s : m_sims) m_bus.asyncCall(question(s.path, "org.nemomobile.ofono.CellInfo", "Unsubscribe"));
    }
    emit activeChanged();
}

QStringList Meter::sims() const
{
    QStringList l;
    for (int i = 0; i < m_sims.size(); ++i)
        l << QStringLiteral("SIM %1").arg(i + 1) + (m_sims[i].name.isEmpty() ? QString() : QStringLiteral(": ") + m_sims[i].name);
    return l;
}

void Meter::setSim(int i)
{
    if (i == m_sim || i < 0 || i >= m_sims.size() || m_measuring || speedRunning()) return;
    m_sim = i;
    m_history.clear();
    emit simsChanged();
    emit changed();
}

void Meter::poll()
{
    if (m_polling) return;
    if (!m_bus.isConnected()) { // calls would never be answered
        finish({}, QStringLiteral("Keine Verbindung zum Systemdienst (D-Bus)."));
        return;
    }
    m_polling = true;
    m_probe = Probe();
    if (m_measuring) {
        m_probing = true;
        Probe::start(m_host, m_port, kTimeoutMs, this, [this](const Probe &p) {
            m_probe = p;
            m_probing = false;
            const std::function<void()> next = m_waiting;
            m_waiting = nullptr;
            if (next) next();
        });
    }
    QDBusMessage services = QDBusMessage::createMethodCall(QStringLiteral("net.connman"), QStringLiteral("/"),
                                                           QStringLiteral("net.connman.Manager"), QStringLiteral("GetServices"));
    services.setAutoStartService(false);
    askAll(m_bus, {question(QStringLiteral("/"), "org.ofono.Manager", "GetModems"), services}, this,
           [this](const QVector<QDBusMessage> &r) {
               m_link = Link::fromConnman(r[1]);
               askSims(r[0]);
           });
}

void Meter::askSims(const QDBusMessage &modems)
{
    if (!isReply(modems, 1)) {
        finish({}, QStringLiteral("Der Mobilfunkdienst (oFono) antwortet nicht."));
        return;
    }
    auto sims = std::make_shared<QVector<Sim>>();
    QVector<QDBusMessage> q;
    const QDBusArgument arg = modems.arguments().first().value<QDBusArgument>();
    arg.beginArray();
    while (!arg.atEnd()) {
        QDBusObjectPath path;
        QVariantMap props;
        arg.beginStructure();
        arg >> path >> props;
        arg.endStructure();
        if (!props.value(QStringLiteral("Online")).toBool()) continue;
        Sim s;
        s.path = path.path();
        sims->append(s);
        q << question(s.path, "org.ofono.NetworkRegistration", "GetProperties")
          << question(s.path, "org.ofono.RadioSettings", "GetProperties")
          << question(s.path, "org.nemomobile.ofono.CellInfo", "GetCells");
    }
    arg.endArray();
    if (sims->isEmpty()) {
        finish({}, QStringLiteral("Mobilfunk ist aus (Flugmodus?) oder es steckt keine SIM-Karte."));
        return;
    }
    askAll(m_bus, q, this, [this, sims](const QVector<QDBusMessage> &r) {
        QVector<QDBusMessage> cellQuestions;
        QVector<int> owner;
        QVector<Sim> found;
        for (int i = 0; i < sims->size(); ++i) {
            const QDBusMessage &reg = r[3 * i], &radio = r[3 * i + 1], &cells = r[3 * i + 2];
            if (!isReply(reg, 1)) continue; // slot without a SIM card
            Sim s = sims->at(i);
            const QVariantMap p = mapOf(reg.arguments().first());
            s.name = p.value(QStringLiteral("Name")).toString();
            s.status = p.value(QStringLiteral("Status")).toString();
            s.tech = p.value(QStringLiteral("Technology")).toString();
            if (p.contains(QStringLiteral("Strength"))) s.percent = p.value(QStringLiteral("Strength")).toInt();
            if (isReply(radio, 1)) s.preference = mapOf(radio.arguments().first()).value(QStringLiteral("TechnologyPreference")).toString();
            if (isReply(cells, 1))
                for (const QDBusObjectPath &c : qdbus_cast<QList<QDBusObjectPath>>(cells.arguments().first())) {
                    cellQuestions << question(c.path(), "org.nemomobile.ofono.Cell", "GetAll");
                    owner << found.size();
                }
            found << s;
        }
        *sims = found;
        askAll(m_bus, cellQuestions, this, [this, sims, owner](const QVector<QDBusMessage> &r) {
            for (int i = 0; i < r.size(); ++i)
                if (isReply(r[i], 4)) { // an error: the cell went out of reach meanwhile
                    const QVariantList a = r[i].arguments();
                    (*sims)[owner[i]].cells << Signal::fromOfono(a[1].toString(), a[2].toBool(), mapOf(a[3]));
                }
            finish(*sims, sims->isEmpty() ? QStringLiteral("Keine SIM-Karte gefunden.") : QString());
        });
    });
}

void Meter::finish(const QVector<Sim> &sims, const QString &problem)
{
    if (m_probing) {
        m_waiting = [this, sims, problem]() { finish(sims, problem); };
        return;
    }
    m_polling = false;
    const QStringList before = this->sims();
    const QString path = m_sim < m_sims.size() ? m_sims[m_sim].path : QString();
    m_sims = sims;
    m_problem = problem;
    // Stay with the chosen SIM even when the other one appears or goes away
    int index = 0;
    for (int i = 0; i < sims.size(); ++i)
        if (sims[i].path == path) index = i;
    const bool moved = index != m_sim;
    m_sim = index;
    if (moved || before != this->sims()) emit simsChanged();

    // Stopped while the answers were under way: GetCells has subscribed again
    if (!active()) {
        for (const Sim &s : m_sims) m_bus.asyncCall(question(s.path, "org.nemomobile.ofono.CellInfo", "Unsubscribe"));
        return;
    }
    Sample s;
    s.link = m_link;
    s.probe = m_probe;
    if (m_sim < m_sims.size()) {
        const Sim &sim = m_sims[m_sim];
        s.network = sim.hasNetwork();
        s.percent = sim.percent;
        s.preference = sim.preference;
        if (const Cell *c = sim.main()) s.cell = *c;
        if (s.cell.type.isEmpty()) s.cell.type = sim.tech; // no cell details: at least the technology
        if (s.network && s.cell.dbm == Signal::kNone && m_problem.isEmpty() && sim.cells.isEmpty())
            m_problem = QStringLiteral("Das Modem nennt keine Funkzellen. Nur der Prozentwert von Sailfish ist da.");
    }
    addSample(s);
    emit changed();
}

void Meter::addSample(const Sample &s)
{
    QVariantMap h;
    h.insert(QStringLiteral("tech"), Signal::techName(s.cell.type));
    if (s.network && s.cell.dbm != Signal::kNone) h.insert(QStringLiteral("dbm"), s.cell.dbm);
    m_history << h;
    while (m_history.size() > kHistory) m_history.removeFirst();

    if (!m_measuring) return;
    m_samples << s;
    if (m_samples.size() >= m_wanted) endRun();
    else emit measuringChanged();
}

QVariantMap Meter::now() const
{
    if (m_sim >= m_sims.size()) return QVariantMap();
    const Sim &s = m_sims[m_sim];
    const Cell *c = s.main();
    QVariantMap m = cellMap(c ? *c : Cell());
    if (!c) m.insert(QStringLiteral("tech"), Signal::techName(s.tech));
    m.insert(QStringLiteral("network"), s.hasNetwork());
    m.insert(QStringLiteral("operator"), s.name);
    m.insert(QStringLiteral("roaming"), s.status == QLatin1String("roaming"));
    m.insert(QStringLiteral("preference"), s.preference == QLatin1String("any") ? QStringLiteral("automatisch") : Signal::techName(s.preference));
    if (s.percent >= 0) m.insert(QStringLiteral("percent"), s.percent);
    m.insert(QStringLiteral("verdict"), !s.hasNetwork() ? QStringLiteral("Das Telefon ist in keinem Netz angemeldet.")
                                                        : Signal::verdict(c ? *c : Cell()));
    return m;
}

QVariantList Meter::neighbours() const
{
    QVariantList l;
    if (m_sim >= m_sims.size()) return l;
    const Sim &s = m_sims[m_sim];
    const Cell *mainCell = s.main();
    QVector<const Cell *> cells;
    for (const Cell &c : s.cells)
        if (&c != mainCell && c.dbm != Signal::kNone) cells << &c;
    std::sort(cells.begin(), cells.end(), [](const Cell *a, const Cell *b) { return a->dbm > b->dbm; });
    for (const Cell *c : cells) l << cellMap(*c);
    return l;
}

void Meter::startRun(const QString &name)
{
    if (m_measuring || speedRunning()) return; // a download would spoil the answer times
    m_samples.clear();
    m_runName = name.trimmed();
    m_runStart = QDateTime::currentDateTime();
    m_measuring = true;
    emit measuringChanged();
    setActive(true);
}

void Meter::cancelRun()
{
    if (!m_measuring) return;
    m_measuring = false;
    m_samples.clear();
    emit measuringChanged();
}

void Meter::endRun()
{
    // dBm of 4G and 3G are different quantities: the averages only cover the technology used most
    QMap<QString, int> techs, bands, prefs;
    int gaps = 0, changes = 0;
    QString lastId;
    for (const Sample &s : m_samples) {
        ++prefs[s.preference];
        if (!s.network) { ++gaps; continue; }
        ++techs[Signal::techName(s.cell.type)];
        if (s.cell.id.isEmpty()) continue;
        if (!lastId.isEmpty() && lastId != s.cell.id) ++changes;
        lastId = s.cell.id;
    }
    const QString tech = mostOften(techs), pref = mostOften(prefs);
    Mean dbm, rsrq, snr, percent;
    int lo = 0, hi = -999;
    for (const Sample &s : m_samples) {
        if (!s.network || Signal::techName(s.cell.type) != tech) continue;
        if (s.percent >= 0) percent.add(s.percent);
        if (!s.cell.band.isEmpty()) ++bands[s.cell.band];
        if (s.cell.rsrq != Signal::kNone) rsrq.add(s.cell.rsrq);
        if (s.cell.snr != Signal::kNone) snr.add(s.cell.snr);
        if (s.cell.dbm == Signal::kNone) continue;
        dbm.add(s.cell.dbm);
        lo = qMin(lo, s.cell.dbm);
        hi = qMax(hi, s.cell.dbm);
    }
    QStringList shares;
    for (auto it = techs.begin(); it != techs.end(); ++it)
        shares << QStringLiteral("%1 %2 %").arg(it.key()).arg(qRound(100.0 * it.value() / m_samples.size()));

    QVariantMap run;
    run.insert(QStringLiteral("name"), m_runName.isEmpty() ? QStringLiteral("Messung") : m_runName);
    run.insert(QStringLiteral("time"), m_runStart.toString(QStringLiteral("dd.MM.yyyy HH:mm")));
    run.insert(QStringLiteral("samples"), m_samples.size());
    run.insert(QStringLiteral("tech"), tech);
    if (techs.size() > 1) run.insert(QStringLiteral("shares"), shares.join(QStringLiteral(", ")));
    run.insert(QStringLiteral("band"), mostOften(bands));
    run.insert(QStringLiteral("preference"), pref == QLatin1String("any") ? QStringLiteral("automatisch") : Signal::techName(pref));
    run.insert(QStringLiteral("gaps"), gaps);
    run.insert(QStringLiteral("changes"), changes);
    dbm.put(run, "dbm");
    rsrq.put(run, "rsrq");
    snr.put(run, "snr");
    percent.put(run, "percent");
    Cell mean;
    for (const Sample &s : m_samples)
        if (s.network && Signal::techName(s.cell.type) == tech) { mean.type = s.cell.type; break; }
    if (dbm.n) {
        run.insert(QStringLiteral("min"), lo);
        run.insert(QStringLiteral("max"), hi);
        mean.dbm = qRound(dbm.sum / dbm.n);
    }
    if (rsrq.n) mean.rsrq = qRound(rsrq.sum / rsrq.n);
    if (snr.n) mean.snr = snr.sum / snr.n;
    run.insert(QStringLiteral("strength"), Signal::strengthLevel(mean));
    run.insert(QStringLiteral("strengthText"), Signal::levelText(Signal::strengthLevel(mean)));
    run.insert(QStringLiteral("verdict"), techs.isEmpty() ? QStringLiteral("Während der ganzen Messung kein Netz.") : Signal::verdict(mean));

    putConnection(run);

    m_measuring = false;
    m_samples.clear();
    addRun(run);
    emit measuringChanged();
}

void Meter::addRun(const QVariantMap &run)
{
    m_runs.prepend(run);
    while (m_runs.size() > kMaxRuns) m_runs.removeLast();
    saveRuns();
    emit runsChanged();
}

void Meter::startSpeed(const QString &name, bool upload)
{
    if (m_measuring || speedRunning()) return;
    m_speedName = name.trimmed();
    m_speedVia = m_link.via;
    m_speedProblem.clear();
    if (upload) m_speed.startUpload(qint64(uploadLimitMb()) * 1000 * 1000);
    else m_speed.start(qint64(downloadLimitMb()) * 1000 * 1000);
    setActive(true);
}

void Meter::cancelSpeed()
{
    m_speed.cancel();
    emit speedChanged();
}

void Meter::speedDone(const QString &problem)
{
    m_speedProblem = problem;
    if (problem.isEmpty()) {
        const double mbit = m_speed.mbit();
        const bool up = m_speed.upload();
        const int level = up ? (mbit >= 20 ? 4 : mbit >= 8 ? 3 : mbit >= 3 ? 2 : mbit >= 1 ? 1 : 0)
                             : (mbit >= 50 ? 4 : mbit >= 16 ? 3 : mbit >= 5 ? 2 : mbit >= 1 ? 1 : 0);
        static const char *const kTexts[] = {"Sehr langsam: reicht nur für Nachrichten.", "Langsam: reicht für Musik und Karten.",
                                             "Mittel: reicht für ein HD-Video.", "Schnell: reicht für mehrere HD-Videos.", "Sehr schnell."};
        static const char *const kUpTexts[] = {"Sehr langsam: reicht nur für Nachrichten.", "Langsam: reicht für Sprachanrufe, Fotos dauern.",
                                               "Mittel: reicht für einen Videoanruf.", "Schnell: reicht für Videoanrufe und große Dateien.", "Sehr schnell."};
        QVariantMap run;
        run.insert(QStringLiteral("name"), m_speedName.isEmpty() ? (up ? QStringLiteral("Upload") : QStringLiteral("Download")) : m_speedName);
        run.insert(QStringLiteral("time"), QDateTime::currentDateTime().toString(QStringLiteral("dd.MM.yyyy HH:mm")));
        run.insert(QStringLiteral("mbit"), qRound(mbit * 10) / 10.0);
        if (up) run.insert(QStringLiteral("upload"), true);
        run.insert(QStringLiteral("megabytes"), qRound(m_speed.bytes() / 100000.0) / 10.0);
        run.insert(QStringLiteral("via"), Link::viaText(m_speedVia));
        if (m_link.via != m_speedVia) run.insert(QStringLiteral("viaChanged"), true);
        run.insert(QStringLiteral("strength"), level);
        run.insert(QStringLiteral("verdict"), QString::fromUtf8((up ? kUpTexts : kTexts)[level]));
        // The signal it was measured with, of the way it took
        if (m_speedVia == QLatin1String("wifi")) {
            if (m_link.wifiDbm != Signal::kNone) {
                run.insert(QStringLiteral("wifiDbm"), m_link.wifiDbm);
                run.insert(QStringLiteral("wifiText"), Signal::levelText(Link::wifiLevel(m_link.wifiDbm)));
                run.insert(QStringLiteral("wifiBand"), Link::wifiBand(m_link.wifiMhz));
            }
        } else {
            const QVariantMap n = now();
            for (const char *k : {"tech", "band", "dbm"})
                if (n.contains(QLatin1String(k))) run.insert(QLatin1String(k), n.value(QLatin1String(k)));
        }
        addRun(run);
    }
    emit speedChanged();
}

// The way to the internet and how well it worked. Only for the way used most: Wi-Fi and mobile
// in one average would say nothing.
void Meter::putConnection(QVariantMap &run) const
{
    QMap<QString, int> ways, wifiBands;
    Mean wifi;
    int probes = 0;
    for (const Sample &s : m_samples) {
        if (s.link.wifiDbm != Signal::kNone) {
            wifi.add(s.link.wifiDbm);
            ++wifiBands[Link::wifiBand(s.link.wifiMhz)];
        }
        if (s.probe.result != Probe::NotDone) { ++ways[s.link.via]; ++probes; }
    }
    if (wifi.n) {
        wifi.put(run, "wifiDbm");
        run.insert(QStringLiteral("wifiBand"), mostOften(wifiBands));
        run.insert(QStringLiteral("wifiText"), Signal::levelText(Link::wifiLevel(qRound(wifi.sum / wifi.n))));
    }
    if (!probes) return;
    const QString via = mostOften(ways);
    QVector<int> times;
    int tried = 0, noName = 0;
    for (const Sample &s : m_samples) {
        if (s.probe.result == Probe::NotDone || s.link.via != via) continue;
        ++tried;
        if (s.probe.result == Probe::Ok) times << s.probe.ms;
        if (s.probe.result == Probe::NoName) ++noName;
    }
    std::sort(times.begin(), times.end());
    const int lost = tried - times.size();
    run.insert(QStringLiteral("via"), Link::viaText(via)); // empty: offline
    run.insert(QStringLiteral("tried"), tried);
    run.insert(QStringLiteral("lost"), lost);
    if (ways.size() > 1) run.insert(QStringLiteral("viaChanged"), true);
    if (!times.isEmpty()) {
        run.insert(QStringLiteral("ping"), times[times.size() / 2]); // median: one late answer must not count
        run.insert(QStringLiteral("pingMax"), times.last());
    }
    int level = 3;
    QString text = QStringLiteral("Internet: gute Verbindung.");
    if (times.isEmpty()) {
        level = 0;
        text = via.isEmpty() ? QStringLiteral("Internet: nicht verbunden (mobile Daten und WLAN aus?).")
             : noName == tried ? QStringLiteral("Internet: verbunden, aber die Namensauflösung (DNS) scheitert.")
                               : QStringLiteral("Internet: verbunden, aber der Testserver antwortet nicht.");
    } else if (lost > 1 && lost * 10 >= tried) {
        level = 1;
        text = QStringLiteral("Internet: Verbindung mit Aussetzern.");
    } else if (times[times.size() / 2] > 150) {
        level = 2;
        text = QStringLiteral("Internet: Verbindung reagiert langsam.");
    }
    run.insert(QStringLiteral("internetLevel"), level);
    run.insert(QStringLiteral("internetText"), text);
}

void Meter::removeRun(int index)
{
    if (index < 0 || index >= m_runs.size()) return;
    m_runs.removeAt(index);
    saveRuns();
    emit runsChanged();
}

void Meter::saveRuns() const
{
    QSettings().setValue(QStringLiteral("runs"), QJsonDocument::fromVariant(m_runs).toJson(QJsonDocument::Compact));
}

QString Meter::report() const
{
    QStringList out;
    for (const QVariant &v : m_runs) {
        const QVariantMap r = v.toMap();
        const auto text = [&r](const char *k) {
            const QVariant v = r.value(QLatin1String(k));
            // Qt 5.6 writes 30.1 as 30.100000000000001
            return v.type() == QVariant::Double ? QString::number(v.toDouble(), 'g', 6) : v.toString();
        };
        const auto has = [&r](const char *k) { return r.contains(QLatin1String(k)); };
        QStringList l;
        if (has("mbit")) l << (has("upload") ? QStringLiteral("Upload ") : QStringLiteral("Download ")) + text("mbit") + QStringLiteral(" Mbit/s (") + text("megabytes") + QStringLiteral(" MB)");
        if (has("tech")) l << text("tech") + (text("band").isEmpty() ? QString() : QLatin1Char(' ') + text("band"));
        if (has("dbm") && !has("min")) l << text("dbm") + QStringLiteral(" dBm");
        if (has("min")) l << text("dbm") + QStringLiteral(" dBm (") + text("min") + QStringLiteral(" bis ") + text("max") + QLatin1Char(')');
        if (has("rsrq")) l << QStringLiteral("RSRQ ") + text("rsrq") + QStringLiteral(" dB");
        if (has("snr")) l << QStringLiteral("SNR ") + text("snr") + QStringLiteral(" dB");
        if (has("percent")) l << QStringLiteral("Sailfish-Anzeige ") + text("percent") + QStringLiteral(" %");
        if (has("shares")) l << text("shares");
        if (has("samples")) l << QStringLiteral("Zellwechsel ") + text("changes") << QStringLiteral("ohne Netz ") + text("gaps") + QLatin1Char('/') + text("samples");
        if (!text("preference").isEmpty()) l << QStringLiteral("Netzmodus ") + text("preference");
        if (has("wifiDbm")) l << QStringLiteral("WLAN ") + text("wifiDbm") + QStringLiteral(" dBm ") + text("wifiBand");
        if (has("via")) {
            QString way = text("via").isEmpty() ? QStringLiteral("kein Internet") : QStringLiteral("Internet über ") + text("via");
            if (has("ping")) way += QStringLiteral(": Antwortzeit ") + text("ping") + QStringLiteral(" ms (max. ") + text("pingMax") + QLatin1Char(')');
            l << way;
            if (has("tried")) l << QStringLiteral("fehlgeschlagen ") + text("lost") + QLatin1Char('/') + text("tried");
            if (has("viaChanged")) l << QStringLiteral("Weg gewechselt");
        }
        out << text("time") + QLatin1Char(' ') + text("name") + QStringLiteral(": ") + l.join(QStringLiteral(", "));
    }
    return out.join(QLatin1Char('\n'));
}
