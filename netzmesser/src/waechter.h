#pragma once

#include "protokoll.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QObject>
#include <QTimer>
#include <functional>

// The background service: waits for news from oFono and ConnMan and keeps the outage log.
// Asks the modem for cells only for a few seconds, when the cell is a new one or an outage has begun.
class Watcher : public QObject
{
    Q_OBJECT
public:
    // Restarts one modem and tells how it went (ModemReset::Result)
    typedef std::function<void(const QString &path, const std::function<void(int)> &done)> Resetter;

    Watcher(const QDBusConnection &bus, const QString &file, QObject *parent = nullptr);
    void start(const QString &bootId);
    void setResetter(const Resetter &r) { m_reset = r; }
    void setResetAllowed(const std::function<bool()> &allowed) { m_allowed = allowed; }
    void setCellWait(int ms) { m_cellWait = ms; }
    OutageLog &log() { return m_log; }

public slots:
    void look();

signals:
    void wake(int seconds); // 0: stay awake, work under way; -1: sleep until there is news

private slots:
    void netChanged(const QDBusMessage &m);
    void propertyChanged(const QDBusMessage &m);

private:
    void take(const QMap<QString, OutageLog::Seen> &seen);
    void lookAtCells(const QString &slot);
    void takeCells(const QString &slot, const QDBusMessage &getCells);
    void plan();

    QDBusConnection m_bus;
    OutageLog m_log;
    QTimer m_soon, m_later;
    bool m_looking = false, m_again = false;
    bool m_offline = false;
    QString m_cellsFor;   // slot being asked for its cells
    QString m_resetting;  // slot being restarted
    QMap<QString, OutageLog::Seen> m_seen;
    QMap<QString, QString> m_bands; // by cell tag
    int m_cellWait = 6000;          // oFono asks the modem every 5 s
    Resetter m_reset;
    std::function<bool()> m_allowed;
};
