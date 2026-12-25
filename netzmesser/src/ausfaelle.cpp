#include "ausfaelle.h"

#include <QDateTime>
#include <QFile>
#include <QProcess>
#include <QSettings>

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

namespace {
const QString kUnit = QStringLiteral("harbour-netzmesser-protokoll.service");
const QString kAutoReset = QStringLiteral("autoReset");
} // namespace

Outages::Outages(const QString &file, QObject *parent) : QObject(parent), m_file(file), m_log(file) { m_log.load(); }

void Outages::run(const QStringList &args, const std::function<void(bool)> &done)
{
    auto *p = new QProcess(this);
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [p, done](int code, QProcess::ExitStatus s) {
        p->deleteLater();
        done(s == QProcess::NormalExit && code == 0);
    });
    connect(p, &QProcess::errorOccurred, this, [p, done](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return; // otherwise finished() follows
        p->deleteLater();
        done(false);
    });
    p->start(m_program, QStringList{QStringLiteral("--user")} + args);
}

void Outages::check()
{
    run({QStringLiteral("is-enabled"), QStringLiteral("--quiet"), kUnit}, [this](bool ok) {
        m_enabled = ok;
        m_log.load();
        emit changed();
        if (ok && m_log.version() != QLatin1String(APP_VERSION))
            run({QStringLiteral("daemon-reload")}, [this](bool) { run({QStringLiteral("restart"), kUnit}, [](bool) {}); });
    });
}

void Outages::setEnabled(bool on)
{
    if (m_busy) return;
    m_busy = true;
    m_problem.clear();
    emit changed();
    run({QStringLiteral("daemon-reload")}, [this, on](bool) {
        run({on ? QStringLiteral("enable") : QStringLiteral("disable"), QStringLiteral("--now"), kUnit}, [this, on](bool ok) {
            m_busy = false;
            if (ok) m_enabled = on;
            else m_problem = QStringLiteral("Der Hintergrunddienst ließ sich nicht umschalten.");
            refresh();
        });
    });
}

bool Outages::autoReset() const { return QSettings().value(kAutoReset, false).toBool(); }

void Outages::setAutoReset(bool on)
{
    QSettings s;
    s.setValue(kAutoReset, on);
    s.sync(); // the service reads it
    // An outage may be going on: the service has to plan anew
    if (m_enabled) run({QStringLiteral("kill"), QStringLiteral("--signal=HUP"), kUnit}, [](bool) {});
    emit changed();
}

void Outages::refresh()
{
    m_log.load();
    emit changed();
}

void Outages::clear()
{
    if (m_busy) return;
    m_busy = true;
    const bool on = m_enabled;
    const auto done = [this](bool) { m_busy = false; refresh(); };
    // The service keeps the log in memory
    run({QStringLiteral("stop"), kUnit}, [this, on, done](bool ok) {
        if (ok || !on) QFile::remove(m_file);
        else m_problem = QStringLiteral("Das Protokoll ließ sich nicht löschen.");
        if (on) run({QStringLiteral("start"), kUnit}, done);
        else done(true);
    });
}

QVariantList Outages::items() const
{
    QVariantList l;
    const qint64 now = QDateTime::currentMSecsSinceEpoch() / 1000;
    const QVector<OutageLog::Outage> &all = m_log.outages();
    for (int i = all.size() - 1; i >= 0; --i) {
        const OutageLog::Outage &o = all[i];
        const QDateTime from = QDateTime::fromMSecsSinceEpoch(o.from * 1000);
        QStringList details, before;
        if (!o.last.tech.isEmpty()) before << o.last.tech + (o.last.band.isEmpty() ? QString() : QLatin1Char(' ') + o.last.band);
        if (!o.last.cell.isEmpty()) before << QStringLiteral("Zelle ") + o.last.cell;
        if (o.last.percent >= 0) before << QStringLiteral("Anzeige %1 %").arg(o.last.percent);
        if (!before.isEmpty()) details << QStringLiteral("Vorher: ") + before.join(QStringLiteral(" · "));
        if (o.cells >= 0) details << QStringLiteral("Funkzellen in Reichweite: %1").arg(o.cells);
        details << from.toString(QStringLiteral("HH:mm ")) + OutageLog::stateText(o.start);
        for (const OutageLog::Event &e : o.events)
            details << QDateTime::fromMSecsSinceEpoch(e.at * 1000).toString(QStringLiteral("HH:mm ")) + OutageLog::stateText(e.what);
        if (o.to) details << QDateTime::fromMSecsSinceEpoch(o.to * 1000).toString(QStringLiteral("HH:mm ")) + QStringLiteral("wieder im Netz");
        l << QVariantMap{{QStringLiteral("title"), from.toString(QStringLiteral("dd.MM.yyyy HH:mm")) + QStringLiteral(" · SIM %1").arg(o.slot.section(QLatin1Char('_'), -1).toInt() + 1)},
                         {QStringLiteral("duration"), OutageLog::duration((o.to ? o.to : now) - o.from)},
                         {QStringLiteral("open"), o.to == 0},
                         {QStringLiteral("verdict"), o.verdict()},
                         {QStringLiteral("details"), details.join(QLatin1Char('\n'))}};
    }
    return l;
}

QString Outages::report() const { return m_log.report(QDateTime::currentMSecsSinceEpoch() / 1000); }
