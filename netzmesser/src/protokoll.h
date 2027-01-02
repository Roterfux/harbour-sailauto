#pragma once

#include <QMap>
#include <QString>
#include <QVariantMap>
#include <QVector>

// The log of network outages: when it began, what happened meanwhile, what brought the network back.
// No D-Bus and no clock in here: the caller says what it sees and when (seconds since 1970).
class OutageLog
{
public:
    // State of one SIM slot: "netz", "suche", "gesperrt" (refused by the network), "flug", "modem"
    // (not ready), "sim" (no card), "pin" (locked), "dienst" (oFono gone or silent)
    struct Seen {
        QString state;
        QString tech, band, cell; // cell: see tag()
        int percent = -1;
    };
    struct Event { qint64 at; QString what; };
    struct Outage {
        QString slot;
        qint64 from = 0, to = 0; // to = 0: still going on
        QString start;           // the first state
        Seen last;               // the last cell in use before
        QVector<Event> events;
        int cells = -1;          // cells in reach during the outage; -1: not looked
        bool kept = false;       // lasted long enough to be written down

        bool has(const char *what) const;
        QString cause() const;   // the event that brought the network back; empty: by itself
        QString verdict() const;
        QVariantMap toMap() const;
        static Outage fromMap(const QVariantMap &m);
    };
    struct Times {
        int keepSearching = 20; // shorter gaps are normal
        int keepOther = 60;     // longer than a shutdown, which looks the same at first
        int graceBoot = 300;    // time to register after switching on
        int graceFlight = 120;
        QVector<int> resets = {180, 720, 2700, 7200}; // before the 1st, 2nd ... restart; the last one repeats
    };

    explicit OutageLog(const QString &file) : m_file(file) {}
    static QString defaultFile();
    void setTimes(const Times &t) { m_times = t; }

    void load();
    void save() const;
    void begin(const QString &bootId, qint64 now); // the service starts
    void see(const QMap<QString, Seen> &slots_, qint64 now);
    void note(const QString &slot, const QString &what, qint64 now);
    void notePercent(const QString &slot, int percent); // while there is network
    void noteCells(const QString &slot, int cells);
    QString tag(const QString &cell) const; // recognizes a cell again, says nothing about where it is

    const QVector<Outage> &outages() const { return m_outages; } // oldest first
    const Outage *open(const QString &slot) const;
    QStringList knownSlots() const { return m_expected.keys(); }
    QString state(const QString &slot) const { return m_state.value(slot); }
    qint64 resetDue(const QString &slot) const; // 0: none
    qint64 nextLook(qint64 now) const;          // when see() has to be called again without news; 0: no need
    QString version() const { return m_version; }

    static QString stateText(const QString &what);
    static QString duration(qint64 seconds);
    QString report(qint64 now) const;

private:
    Outage *openOutage(const QString &slot);

    QString m_file, m_boot, m_salt, m_version;
    Times m_times;
    QVector<Outage> m_outages;
    QMap<QString, bool> m_expected; // had network and should have it again
    QMap<QString, QString> m_state;
    QMap<QString, Seen> m_last;
    qint64 m_graceUntil = 0;
};
