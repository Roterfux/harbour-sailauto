#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QTimer>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;

// Measures the download speed: several downloads at once, the content is thrown away.
// Ends after a fixed time or a fixed amount of data, whichever comes first.
class SpeedTest : public QObject
{
    Q_OBJECT
public:
    explicit SpeedTest(QObject *parent = nullptr);

    // "%1" in the address: number of bytes per download
    void setTarget(const QString &url) { m_url = url; }
    void setTiming(int maxMs, int warmUpMs) { m_maxMs = maxMs; m_warmUpMs = warmUpMs; }

    bool running() const { return m_net; }
    double mbit() const { return m_mbit; }  // so far; at the end the result
    qint64 bytes() const { return m_bytes; }
    double progress() const;                // 0..1, time or data
    void start(qint64 maxBytes);
    void cancel() { stop(); }

signals:
    void progressed();
    void finished(const QString &problem); // empty: mbit() is the result

private:
    void read(QNetworkReply *r);
    void replyDone(QNetworkReply *r);
    void tick();
    void end();
    void stop();
    void calculate();

    QString m_url = QStringLiteral("https://speed.cloudflare.com/__down?bytes=%1");
    int m_maxMs = 10000, m_warmUpMs = 1000;
    QNetworkAccessManager *m_net = nullptr;
    QList<QNetworkReply *> m_open;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_maxBytes = 0, m_bytes = 0;
    struct Point { qint64 ms, bytes; };
    QVector<Point> m_points; // from the first data on
    double m_mbit = 0;
    QString m_problem;
};
