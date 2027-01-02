#pragma once

#include "protokoll.h"

#include <QObject>
#include <QVariantList>
#include <functional>

// The app's side of the outage log: switches the background service and shows what it has written
class Outages : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool autoReset READ autoReset WRITE setAutoReset NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
    Q_PROPERTY(QVariantList items READ items NOTIFY changed) // newest first
public:
    explicit Outages(const QString &file, QObject *parent = nullptr);

    bool enabled() const { return m_enabled; }
    bool busy() const { return m_busy; }
    bool autoReset() const;
    void setAutoReset(bool on);
    QString problem() const { return m_problem; }
    QVariantList items() const;
    void setProgram(const QString &p) { m_program = p; } // for the self-test, instead of systemctl

    Q_INVOKABLE void check(); // is the service switched on? Restarts it after an update
    Q_INVOKABLE void setEnabled(bool on);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void clear();
    Q_INVOKABLE QString report() const;

signals:
    void changed();

private:
    void run(const QStringList &args, const std::function<void(bool)> &done);

    QString m_file, m_program = QStringLiteral("systemctl"), m_problem;
    OutageLog m_log;
    bool m_enabled = false, m_busy = false;
};
