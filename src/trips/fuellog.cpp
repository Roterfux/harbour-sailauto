#include "fuellog.h"

#include <QDate>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSettings>

namespace {
const double kRise = 8.0; // % of the tank

QJsonArray load()
{
    return QJsonDocument::fromJson(QSettings().value(QStringLiteral("fuellog/entries")).toString().toUtf8()).array();
}

void store(const QJsonArray &a)
{
    QSettings().setValue(QStringLiteral("fuellog/entries"), QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact)));
}
} // namespace

FuelLog::FuelLog(QObject *parent) : QObject(parent) {}

void FuelLog::attach()
{
    QSettings st;
    m_base = st.value(QStringLiteral("fuellog/basePct"), -1).toDouble();
    m_odo = -1;
    m_seen = false;
}

void FuelLog::detach()
{
    saveBase();
}

void FuelLog::saveBase()
{
    if (m_base >= 0) QSettings().setValue(QStringLiteral("fuellog/basePct"), m_base);
}

void FuelLog::carData(double pct, double odoKm, double kmh)
{
    if (odoKm > 0) m_odo = odoKm;
    if (pct < 0) return;
    if (m_base < 0) {
        m_base = pct;
        m_seen = true;
        saveBase();
        return;
    }
    m_seen = true;
    if (kmh > 5) { // driving: the level only goes down
        if (qAbs(pct - m_base) >= 0.5) { m_base = pct; saveBase(); }
        return;
    }
    if (pct < m_base) { m_base = pct; saveBase(); return; }
    if (pct - m_base < kRise) return;
    const double tankL = QSettings().value(QStringLiteral("fuel/tankLiters"), 58).toDouble();
    const double litres = (pct - m_base) * tankL / 100.0;
    emit log(QStringLiteral("Tankbuch: Tank von %1 % auf %2 % – getankt ca. %3 l")
                 .arg(qRound(m_base)).arg(qRound(pct)).arg(QLocale(QLocale::German).toString(litres, 'f', 1)));
    m_base = pct;
    saveBase();
    emit refuelled(litres, m_odo);
}

void FuelLog::add(double litres, double odoKm, double pricePerL, const QString &station)
{
    QJsonArray a = load();
    const qint64 now = (QDateTime::currentMSecsSinceEpoch() / 1000);
    if (!a.isEmpty()) {
        QJsonObject last = a.last().toObject();
        const double lastOdo = last.value(QStringLiteral("odo")).toDouble(-1);
        // the gauge settles after filling: same stop, one entry
        if (now - qint64(last.value(QStringLiteral("t")).toDouble()) < 20 * 60
            && (odoKm < 0 || lastOdo < 0 || qAbs(odoKm - lastOdo) <= 1)) {
            const double l = last.value(QStringLiteral("l")).toDouble() + litres;
            const double p = last.value(QStringLiteral("p")).toDouble();
            last.insert(QStringLiteral("l"), l);
            last.insert(QStringLiteral("c"), l * p);
            a[a.size() - 1] = last;
            store(a);
            return;
        }
    }
    QJsonObject e;
    e.insert(QStringLiteral("t"), double(now));
    if (odoKm > 0) e.insert(QStringLiteral("odo"), odoKm);
    e.insert(QStringLiteral("l"), litres);
    e.insert(QStringLiteral("p"), pricePerL);
    e.insert(QStringLiteral("c"), litres * pricePerL);
    if (!station.isEmpty()) e.insert(QStringLiteral("s"), station);
    a.append(e);
    while (a.size() > 300) a.removeFirst();
    store(a);
}

QVariantList FuelLog::entries() const
{
    const QJsonArray a = load();
    QVariantList out;
    const QLocale de(QLocale::German);
    for (int i = a.size() - 1; i >= 0; --i) {
        const QJsonObject e = a[i].toObject();
        QVariantMap m;
        const qint64 t = qint64(e.value(QStringLiteral("t")).toDouble());
        m.insert(QStringLiteral("t"), t);
        m.insert(QStringLiteral("date"), de.toString(QDateTime::fromMSecsSinceEpoch(t * 1000), QStringLiteral("d. MMM yyyy, HH:mm")));
        m.insert(QStringLiteral("litres"), e.value(QStringLiteral("l")).toDouble());
        m.insert(QStringLiteral("price"), e.value(QStringLiteral("p")).toDouble());
        m.insert(QStringLiteral("cost"), e.value(QStringLiteral("c")).toDouble());
        m.insert(QStringLiteral("station"), e.value(QStringLiteral("s")).toString());
        // consumption since the previous refuel (full to full)
        if (i > 0) {
            const double odo = e.value(QStringLiteral("odo")).toDouble(-1), prev = a[i - 1].toObject().value(QStringLiteral("odo")).toDouble(-1);
            if (odo > 0 && prev > 0 && odo - prev > 50) {
                const double cons = e.value(QStringLiteral("l")).toDouble() * 100.0 / (odo - prev);
                if (cons > 2 && cons < 25) m.insert(QStringLiteral("cons"), cons);
            }
        }
        out.append(m);
    }
    return out;
}

QVariantMap FuelLog::summary() const
{
    const QJsonArray a = load();
    const QDate today = QDate::currentDate();
    double l = 0, c = 0, ly = 0, cy = 0;
    for (const QJsonValue &v : a) {
        const QJsonObject e = v.toObject();
        const QDate d = QDateTime::fromMSecsSinceEpoch(qint64(e.value(QStringLiteral("t")).toDouble()) * 1000).date();
        if (d.year() == today.year()) {
            ly += e.value(QStringLiteral("l")).toDouble();
            cy += e.value(QStringLiteral("c")).toDouble();
            if (d.month() == today.month()) {
                l += e.value(QStringLiteral("l")).toDouble();
                c += e.value(QStringLiteral("c")).toDouble();
            }
        }
    }
    QVariantMap m;
    m.insert(QStringLiteral("count"), a.size());
    m.insert(QStringLiteral("monthLitres"), l);
    m.insert(QStringLiteral("monthCost"), c);
    m.insert(QStringLiteral("yearLitres"), ly);
    m.insert(QStringLiteral("yearCost"), cy);
    return m;
}

bool FuelLog::remove(qint64 t)
{
    QJsonArray a = load();
    for (int i = 0; i < a.size(); ++i)
        if (qint64(a[i].toObject().value(QStringLiteral("t")).toDouble()) == t) {
            a.removeAt(i);
            store(a);
            return true;
        }
    return false;
}
