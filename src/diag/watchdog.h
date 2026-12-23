#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QStringList>
#include <QTimer>

class QThread;

// Makes hangs and crashes visible in the log.
//  - Hang: during a car session a second thread watches whether the main loop still turns. The car
//    gets no answer while it stands still, so everything from half a second on is reported.
//  - Crash: the file "letzter-lauf.txt" exists while the app runs. A crash writes its signal and
//    call chain into it, a clean end removes it. The next start reports what it finds there.
class Watchdog : public QObject
{
    Q_OBJECT
public:
    // One per process, made before everything else. file: where the trace of this run goes.
    explicit Watchdog(const QString &file, QObject *parent = nullptr);
    ~Watchdog();
    static Watchdog *instance();
    static QString defaultFile();

    // What the last run left behind (empty: it ended cleanly)
    QStringList lastRun() const { return m_lastRun; }

    void start(); // a car session begins: counters to zero, watch on
    void stop();
    // "Hänger 2, längster 1240 ms (Player abfragen); Speicher 84 -> 97 MB"
    QString summary() const;

    // Names what the main thread is about to do, for as long as the object lives. Text literals only.
    class Task
    {
    public:
        explicit Task(const char *name);
        ~Task();
    private:
        Q_DISABLE_COPY(Task)
        const char *m_before;
        bool m_main;
    };

signals:
    void log(const QString &line);

private:
    void beat();

    const QString m_file;
    QStringList m_lastRun;
    QTimer m_beat;
    QThread *m_thread = nullptr;
    int m_hangs = 0;
    qint64 m_longest = 0;
    QString m_longestTask;
    int m_startMb = 0;
};
