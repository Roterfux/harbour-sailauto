// The self-test on the "Dienste" page: asks every switched-on service the way the app would and
// checks that the answer is what the app can read (not only that somebody answers).
#pragma once

#include "services.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QStringList>

class SelfTest : public QObject
{
    Q_OBJECT
public:
    explicit SelfTest(QObject *parent = nullptr);
    void run(Services::Kind k); // one service, -> result
    void runAll();              // all, -> result each, then done
    // Why this answer is no good for the app, empty: fine
    static QString check(Services::Kind k, int http, const QByteArray &body);

signals:
    void result(const QString &key, bool ok, const QString &text);
    void done(const QString &summary);

private:
    void ask(const QString &first, const QStringList &urls);
    void finishOne(Services::Kind k, bool ok, const QString &text, bool skipped = false);

    QNetworkAccessManager *m_net;
    QHash<QString, QList<int>> m_waiting; // address -> services waiting for its answer
    QList<int> m_open;                    // of a full run
    int m_ok = 0, m_skipped = 0;
    QStringList m_bad;
};
