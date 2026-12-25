#pragma once

#include "signalwerte.h"
#include "tempo.h"
#include "verbindung.h"

#include <QDBusConnection>
#include <QDateTime>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <QVector>
#include <functional>

class QDBusMessage;

// Asks oFono for the cells in reach and ConnMan for the Wi-Fi, and records measurements.
// While a measurement runs it also tries to reach a server. No network setting is changed.
class Meter : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)      // empty: values are there
    Q_PROPERTY(QStringList sims READ sims NOTIFY simsChanged)    // operator names, in slot order
    Q_PROPERTY(int sim READ sim WRITE setSim NOTIFY simsChanged)
    Q_PROPERTY(QVariantMap now READ now NOTIFY changed)          // the cell in use
    Q_PROPERTY(QVariantList neighbours READ neighbours NOTIFY changed)
    Q_PROPERTY(QVariantList history READ history NOTIFY changed) // {dbm, tech}; dbm missing: no network
    Q_PROPERTY(QVariantMap link READ link NOTIFY changed)        // Wi-Fi and the way to the internet
    Q_PROPERTY(bool measuring READ measuring NOTIFY measuringChanged)
    Q_PROPERTY(double progress READ progress NOTIFY measuringChanged)
    Q_PROPERTY(bool speedRunning READ speedRunning NOTIFY speedChanged)
    Q_PROPERTY(double speedMbit READ speedMbit NOTIFY speedChanged)
    Q_PROPERTY(double speedProgress READ speedProgress NOTIFY speedChanged)
    Q_PROPERTY(QString speedProblem READ speedProblem NOTIFY speedChanged)
    Q_PROPERTY(bool speedUpload READ speedUpload NOTIFY speedChanged)      // direction of the running test
    Q_PROPERTY(int downloadLimitMb READ downloadLimitMb NOTIFY changed)    // most data one speed test uses
    Q_PROPERTY(int uploadLimitMb READ uploadLimitMb NOTIFY changed)
    Q_PROPERTY(QVariantList runs READ runs NOTIFY runsChanged)   // newest first
public:
    explicit Meter(const QDBusConnection &bus, QObject *parent = nullptr);

    bool active() const { return m_timer.isActive(); }
    void setActive(bool on);
    QString problem() const { return m_problem; }
    QStringList sims() const;
    int sim() const { return m_sim; }
    void setSim(int i);
    QVariantMap now() const;
    QVariantList neighbours() const;
    QVariantList history() const { return m_history; }
    QVariantMap link() const { return m_link.toMap(); }
    bool measuring() const { return m_measuring; }
    double progress() const { return m_wanted ? double(m_samples.size()) / m_wanted : 0; }
    bool speedRunning() const { return m_speed.running(); }
    double speedMbit() const { return m_speed.mbit(); }
    double speedProgress() const { return m_speed.progress(); }
    QString speedProblem() const { return m_speedProblem; }
    bool speedUpload() const { return m_speed.upload(); }
    int downloadLimitMb() const { return m_link.via == QLatin1String("wifi") ? 100 : 30; }
    int uploadLimitMb() const { return m_link.via == QLatin1String("wifi") ? 50 : 15; }
    SpeedTest &speed() { return m_speed; } // for the self-test
    QVariantList runs() const { return m_runs; }

    Q_INVOKABLE void startRun(const QString &name);
    Q_INVOKABLE void cancelRun();
    Q_INVOKABLE void startSpeed(const QString &name, bool upload);
    Q_INVOKABLE void cancelSpeed();
    Q_INVOKABLE void removeRun(int index);
    Q_INVOKABLE QString report() const; // text to share: no cell numbers, no operator, no Wi-Fi name

    void setTiming(int intervalMs, int samplesPerRun); // for the self-test
    void setTarget(const QString &host, quint16 port) { m_host = host; m_port = port; }

signals:
    void activeChanged();
    void changed();
    void simsChanged();
    void measuringChanged();
    void speedChanged();
    void runsChanged();

private:
    struct Sim {
        QString path, name, status, tech, preference;
        int percent = -1;
        QVector<Signal::Cell> cells;
        bool hasNetwork() const { return status == QLatin1String("registered") || status == QLatin1String("roaming"); }
        const Signal::Cell *main() const;
    };
    struct Sample { Signal::Cell cell; bool network = false; int percent = -1; QString preference; Link link; Probe probe; };

    void poll();
    void askSims(const QDBusMessage &modems);
    void finish(const QVector<Sim> &sims, const QString &problem);
    void addSample(const Sample &s);
    void endRun();
    void putConnection(QVariantMap &run) const;
    void speedDone(const QString &problem);
    void addRun(const QVariantMap &run);
    void saveRuns() const;

    QDBusConnection m_bus;
    QTimer m_timer;
    bool m_polling = false;
    QString m_problem;
    QVector<Sim> m_sims;
    Link m_link;
    QString m_host = QStringLiteral("one.one.one.one"); // Cloudflare: close by nearly everywhere
    quint16 m_port = 443;
    bool m_probing = false;
    Probe m_probe;                   // of the round under way
    std::function<void()> m_waiting; // the round is complete except for the probe
    int m_sim = 0;
    QVariantList m_history;
    bool m_measuring = false;
    int m_wanted = 12;
    QString m_runName;
    QDateTime m_runStart;
    QVector<Sample> m_samples;
    SpeedTest m_speed;
    QString m_speedName, m_speedVia, m_speedProblem;
    QVariantList m_runs;
};
