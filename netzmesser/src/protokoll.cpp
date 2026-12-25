#include "protokoll.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringList>
#include <QUuid>

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

namespace {
const int kMaxOutages = 100, kMaxEvents = 40;
const int kBootWindow = 600, kWindow = 180; // back within this time after something: that was it

QString clock(qint64 t, const char *format) { return QDateTime::fromMSecsSinceEpoch(t * 1000).toString(QLatin1String(format)); }
} // namespace

QString OutageLog::defaultFile()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/ausfaelle.json");
}

bool OutageLog::Outage::has(const char *what) const
{
    for (const Event &e : events)
        if (e.what == QLatin1String(what)) return true;
    return false;
}

QString OutageLog::Outage::cause() const
{
    if (!to) return QString();
    QString best;
    for (const Event &e : events) {
        if (e.what == QLatin1String("neustart") && to - e.at <= kBootWindow) return e.what; // everything else follows from it
        if (to - e.at > kWindow) continue;
        for (const char *k : {"reset", "flugaus", "dienstda", "sim", "pin"})
            if (e.what == QLatin1String(k)) best = e.what;
    }
    if (best.isEmpty() && (start == QLatin1String("sim") || start == QLatin1String("pin"))) best = start;
    return best;
}

QString OutageLog::Outage::verdict() const
{
    if (!to) return cells > 0 ? QStringLiteral("Noch kein Netz, obwohl Funkzellen in Reichweite sind.") : QStringLiteral("Noch kein Netz.");
    const QString c = cause();
    QString s;
    bool hung = false;
    if (c == QLatin1String("neustart")) { s = QStringLiteral("Kam erst nach dem Neustart des Telefons zurück."); hung = true; }
    else if (c == QLatin1String("reset")) { s = QStringLiteral("Kam nach dem automatischen Neustart des Mobilfunks zurück."); hung = true; }
    else if (c == QLatin1String("flugaus")) { s = QStringLiteral("Kam nach dem Flugmodus zurück."); hung = true; }
    else if (c == QLatin1String("dienstda")) s = QStringLiteral("Der Mobilfunkdienst (oFono) war ausgefallen oder wurde neu gestartet.");
    else if (c == QLatin1String("sim") || c == QLatin1String("pin")) s = QStringLiteral("Die SIM-Karte war nicht lesbar oder gesperrt.");
    else if (cells == 0) s = QStringLiteral("Kam von selbst zurück. Keine Funkzelle in Reichweite, wohl ein Funkloch.");
    else s = QStringLiteral("Kam von selbst zurück.");
    if (hung && cells > 0) s += QStringLiteral(" Funkzellen waren in Reichweite: Das spricht für ein Hängen von Modem oder Treiber.");
    if (hung && cells == 0) s += QStringLiteral(" Vorher war keine Funkzelle zu sehen: Funkloch oder Modem.");
    if (has("pause")) s += QStringLiteral(" Das Protokoll lief zwischendurch nicht.");
    return s;
}

QVariantMap OutageLog::Outage::toMap() const
{
    QVariantList l;
    for (const Event &e : events) l << QVariantMap{{QStringLiteral("at"), e.at}, {QStringLiteral("what"), e.what}};
    return {{QStringLiteral("slot"), slot}, {QStringLiteral("from"), from}, {QStringLiteral("to"), to}, {QStringLiteral("start"), start},
            {QStringLiteral("tech"), last.tech}, {QStringLiteral("band"), last.band}, {QStringLiteral("cell"), last.cell},
            {QStringLiteral("percent"), last.percent}, {QStringLiteral("cells"), cells}, {QStringLiteral("events"), l}};
}

OutageLog::Outage OutageLog::Outage::fromMap(const QVariantMap &m)
{
    Outage o;
    o.slot = m.value(QStringLiteral("slot")).toString();
    o.from = m.value(QStringLiteral("from")).toLongLong();
    o.to = m.value(QStringLiteral("to")).toLongLong();
    o.start = m.value(QStringLiteral("start")).toString();
    o.last.tech = m.value(QStringLiteral("tech")).toString();
    o.last.band = m.value(QStringLiteral("band")).toString();
    o.last.cell = m.value(QStringLiteral("cell")).toString();
    o.last.percent = m.value(QStringLiteral("percent"), -1).toInt();
    o.cells = m.value(QStringLiteral("cells"), -1).toInt();
    for (const QVariant &v : m.value(QStringLiteral("events")).toList())
        o.events.append({v.toMap().value(QStringLiteral("at")).toLongLong(), v.toMap().value(QStringLiteral("what")).toString()});
    o.kept = true;
    return o;
}

void OutageLog::load()
{
    QFile f(m_file);
    QVariantMap m;
    if (f.open(QIODevice::ReadOnly)) m = QJsonDocument::fromJson(f.readAll()).toVariant().toMap();
    m_boot = m.value(QStringLiteral("boot")).toString();
    m_salt = m.value(QStringLiteral("salt")).toString();
    m_version = m.value(QStringLiteral("version")).toString();
    m_expected.clear();
    for (const QVariant &v : m.value(QStringLiteral("expected")).toList()) m_expected[v.toString()] = true;
    m_outages.clear();
    for (const QVariant &v : m.value(QStringLiteral("outages")).toList()) m_outages << Outage::fromMap(v.toMap());
}

void OutageLog::save() const
{
    QVariantList l, expected;
    for (const Outage &o : m_outages)
        if (o.kept) l << o.toMap();
    for (const QString &s : m_expected.keys()) expected << s;
    QDir().mkpath(QFileInfo(m_file).path());
    QSaveFile f(m_file); // the app reads it at any time
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("boot"), m_boot}, {QStringLiteral("salt"), m_salt}, {QStringLiteral("version"), m_version},
                                                  {QStringLiteral("expected"), expected}, {QStringLiteral("outages"), l}}).toJson(QJsonDocument::Compact));
    f.commit();
}

void OutageLog::begin(const QString &bootId, qint64 now)
{
    load();
    const bool booted = !m_boot.isEmpty() && m_boot != bootId;
    for (Outage &o : m_outages)
        if (!o.to) o.events.append({now, booted ? QStringLiteral("neustart") : QStringLiteral("pause")});
    if (booted) m_graceUntil = now + m_times.graceBoot;
    m_boot = bootId;
    m_version = QStringLiteral(APP_VERSION);
    if (m_salt.isEmpty()) m_salt = QUuid::createUuid().toString();
    save();
}

QString OutageLog::tag(const QString &cell) const
{
    return cell.isEmpty() ? QString()
                          : QString::fromLatin1(QCryptographicHash::hash((m_salt + cell).toUtf8(), QCryptographicHash::Sha256).toHex().left(4));
}

OutageLog::Outage *OutageLog::openOutage(const QString &slot)
{
    for (Outage &o : m_outages)
        if (!o.to && o.slot == slot) return &o;
    return nullptr;
}

const OutageLog::Outage *OutageLog::open(const QString &slot) const { return const_cast<OutageLog *>(this)->openOutage(slot); }

void OutageLog::see(const QMap<QString, Seen> &seen, qint64 now)
{
    bool changed = false;
    for (auto it = seen.begin(); it != seen.end(); ++it) // a flight mode just switched off: registering takes a while
        if (it.value().state != QLatin1String("flug") && m_state.value(it.key()) == QLatin1String("flug")) m_graceUntil = qMax(m_graceUntil, now + m_times.graceFlight);

    for (auto it = seen.begin(); it != seen.end(); ++it) {
        const QString &slot = it.key(), &state = it.value().state;
        const QString before = m_state.value(slot);
        m_state[slot] = state;
        Outage *o = openOutage(slot);
        const auto add = [&](const QString &what) {
            if (o->events.size() < kMaxEvents) o->events.append({now, what});
            changed = changed || o->kept;
        };
        if (o && state != before) {
            if (before == QLatin1String("flug")) add(QStringLiteral("flugaus"));
            if (before == QLatin1String("dienst")) add(QStringLiteral("dienstda"));
            // Our own restart switches the modem off: no news
            const bool ours = state == QLatin1String("modem") && !o->events.isEmpty() && o->events.last().what == QLatin1String("reset");
            if (state != QLatin1String("netz") && !before.isEmpty() && !ours) add(state);
        }
        if (state == QLatin1String("netz")) {
            if (!m_expected.contains(slot)) { m_expected[slot] = true; changed = true; }
            m_last[slot] = it.value();
            if (!o) continue;
            // A short gap is normal, unless the service had died
            if (!o->kept && !o->has("dienstda")) { m_outages.remove(int(o - m_outages.data())); continue; }
            o->to = qMax(now, o->from);
            o->kept = changed = true;
            continue;
        }
        if (!o) {
            // Locked by PIN after switching on, or switched off by the user: no outage
            if (!m_expected.contains(slot) || state == QLatin1String("flug") || state == QLatin1String("pin") || now < m_graceUntil) continue;
            Outage n;
            n.slot = slot;
            n.from = now;
            n.start = state;
            n.last = m_last.value(slot);
            m_outages << n;
            while (m_outages.size() > kMaxOutages) m_outages.removeFirst();
            o = &m_outages.last();
        }
        const int keep = state == QLatin1String("suche") || state == QLatin1String("gesperrt") ? m_times.keepSearching : m_times.keepOther;
        if (!o->kept && now - o->from >= keep) o->kept = changed = true;
    }
    if (changed) save();
}

void OutageLog::note(const QString &slot, const QString &what, qint64 now)
{
    if (Outage *o = openOutage(slot)) {
        // The number of restarts decides when the next one is due: these are never left out
        o->events.append({now, what});
        while (o->events.size() > 2 * kMaxEvents) o->events.remove(1);
        save();
    }
}

void OutageLog::notePercent(const QString &slot, int percent)
{
    if (state(slot) == QLatin1String("netz")) m_last[slot].percent = percent;
}

void OutageLog::noteCells(const QString &slot, int cells)
{
    if (Outage *o = openOutage(slot)) {
        o->cells = qMax(o->cells, cells);
        save();
    }
}

qint64 OutageLog::resetDue(const QString &slot) const
{
    const Outage *o = open(slot);
    const QString s = state(slot);
    if (!o || !o->kept || (s != QLatin1String("suche") && s != QLatin1String("modem"))) return 0;
    int n = 0;
    qint64 last = o->from;
    for (const Event &e : o->events)
        if (e.what.startsWith(QLatin1String("reset"))) { ++n; last = e.at; }
    return last + m_times.resets.value(qMin(n, m_times.resets.size() - 1));
}

qint64 OutageLog::nextLook(qint64 now) const
{
    qint64 next = 0;
    const auto at = [&next](qint64 t) { if (!next || t < next) next = t; };
    for (const Outage &o : m_outages) {
        if (o.to || o.kept) continue;
        const QString s = state(o.slot);
        at(o.from + (s == QLatin1String("suche") || s == QLatin1String("gesperrt") ? m_times.keepSearching : m_times.keepOther));
    }
    if (now < m_graceUntil)
        for (const QString &slot : m_expected.keys())
            if (state(slot) != QLatin1String("netz") && !open(slot)) at(m_graceUntil);
    return next ? qMax(next, now + 1) : 0;
}

QString OutageLog::stateText(const QString &w)
{
    static const QMap<QString, QString> texts{
        {QStringLiteral("suche"), QStringLiteral("sucht ein Netz")},
        {QStringLiteral("gesperrt"), QStringLiteral("vom Netz abgelehnt")},
        {QStringLiteral("flug"), QStringLiteral("Flugmodus an")},
        {QStringLiteral("flugaus"), QStringLiteral("Flugmodus aus")},
        {QStringLiteral("modem"), QStringLiteral("Modem nicht bereit")},
        {QStringLiteral("sim"), QStringLiteral("keine SIM-Karte erkannt")},
        {QStringLiteral("pin"), QStringLiteral("SIM-Karte gesperrt (PIN)")},
        {QStringLiteral("dienst"), QStringLiteral("Mobilfunkdienst antwortet nicht")},
        {QStringLiteral("dienstda"), QStringLiteral("Mobilfunkdienst wieder da")},
        {QStringLiteral("neustart"), QStringLiteral("Telefon neu gestartet")},
        {QStringLiteral("pause"), QStringLiteral("Protokoll neu gestartet")},
        {QStringLiteral("reset"), QStringLiteral("Mobilfunk automatisch neu gestartet")},
        {QStringLiteral("resetfehler"), QStringLiteral("automatischer Neustart des Mobilfunks misslungen")},
        {QStringLiteral("resetverboten"), QStringLiteral("automatischer Neustart des Mobilfunks nicht erlaubt")},
        {QStringLiteral("resetspaeter"), QStringLiteral("automatischer Neustart verschoben (Gespräch)")}};
    return texts.value(w, w);
}

QString OutageLog::duration(qint64 s)
{
    s = qMax<qint64>(0, s);
    if (s < 60) return QStringLiteral("%1 s").arg(s);
    if (s < 3600) return QStringLiteral("%1 min").arg(s / 60);
    return QStringLiteral("%1 h %2 min").arg(s / 3600).arg(s % 3600 / 60);
}

QString OutageLog::report(qint64 now) const
{
    QStringList out;
    for (int i = m_outages.size() - 1; i >= 0; --i) {
        const Outage &o = m_outages[i];
        QStringList l{stateText(o.start)};
        QStringList last;
        if (!o.last.tech.isEmpty()) last << o.last.tech + (o.last.band.isEmpty() ? QString() : QLatin1Char(' ') + o.last.band);
        if (!o.last.cell.isEmpty()) last << QStringLiteral("Zelle ") + o.last.cell;
        if (o.last.percent >= 0) last << QStringLiteral("Anzeige %1 %").arg(o.last.percent);
        if (!last.isEmpty()) l << QStringLiteral("vorher ") + last.join(QStringLiteral(", "));
        if (o.cells >= 0) l << QStringLiteral("Funkzellen in Reichweite: %1").arg(o.cells);
        for (const Event &e : o.events) l << clock(e.at, "HH:mm ") + stateText(e.what);
        out << clock(o.from, "dd.MM.yyyy HH:mm") + QStringLiteral(" bis ") + (o.to ? clock(o.to, "dd.MM. HH:mm") : QStringLiteral("jetzt")) + QStringLiteral(" (")
                + duration((o.to ? o.to : now) - o.from) + QStringLiteral(") SIM %1: ").arg(o.slot.section(QLatin1Char('_'), -1).toInt() + 1)
                + l.join(QStringLiteral("; ")) + QStringLiteral(" => ") + o.verdict();
    }
    return out.join(QLatin1Char('\n'));
}
