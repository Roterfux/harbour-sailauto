#include "tempo.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace {
const int kStreams = 3; // one alone is held back by TCP on fast lines
}

SpeedTest::SpeedTest(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(200);
    connect(&m_timer, &QTimer::timeout, this, &SpeedTest::tick);
}

double SpeedTest::progress() const
{
    if (!running() || !m_maxBytes) return 0;
    return qMin(1.0, qMax(double(m_clock.elapsed()) / m_maxMs, double(m_bytes) / m_maxBytes));
}

void SpeedTest::start(qint64 maxBytes)
{
    stop();
    m_maxBytes = maxBytes;
    m_bytes = 0;
    m_mbit = 0;
    m_points.clear();
    m_problem.clear();
    // A new one each time: kept-open connections may belong to the network used before
    m_net = new QNetworkAccessManager(this);
    m_clock.start();
    m_timer.start();
    for (int i = 0; i < kStreams; ++i) {
        QNetworkRequest q(QUrl(m_url.arg(maxBytes / kStreams)));
        q.setRawHeader("Accept-Encoding", "identity");
        q.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Netzmesser"));
        q.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        q.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
        QNetworkReply *r = m_net->get(q);
        r->setReadBufferSize(1 << 20);
        m_open << r;
        connect(r, &QNetworkReply::readyRead, this, [this, r]() { read(r); });
        connect(r, &QNetworkReply::finished, this, [this, r]() { replyDone(r); });
    }
    emit progressed();
}

void SpeedTest::read(QNetworkReply *r)
{
    const qint64 n = r->readAll().size();
    // An error page is not a measurement
    if (!n || r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return;
    m_bytes += n;
    m_points.append({m_clock.elapsed(), m_bytes});
    if (m_bytes >= m_maxBytes) end();
}

void SpeedTest::replyDone(QNetworkReply *r)
{
    if (!m_open.contains(r)) return;
    read(r);
    if (!m_open.removeOne(r)) return; // that was the last data needed
    const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 429) m_problem = QStringLiteral("Der Testserver lässt gerade keine weitere Messung zu. Später noch einmal versuchen.");
    else if (status && status != 200) m_problem = QStringLiteral("Der Testserver lehnt ab (HTTP %1).").arg(status);
    else if (r->error() == QNetworkReply::HostNotFoundError) m_problem = QStringLiteral("Keine Internetverbindung, oder die Namensauflösung scheitert.");
    else if (r->error() == QNetworkReply::SslHandshakeFailedError) m_problem = QStringLiteral("Keine sichere Verbindung zum Testserver.");
    else if (r->error() != QNetworkReply::NoError) m_problem = QStringLiteral("Der Testserver ist nicht erreichbar.");
    if (m_open.isEmpty()) end();
}

// Speed between the end of the warm-up (TCP starts slowly) and the last data
void SpeedTest::calculate()
{
    if (m_points.size() < 2) return;
    const Point last = m_points.last();
    Point from = m_points.first();
    if (last.ms - from.ms >= 2 * m_warmUpMs) {
        const qint64 warm = from.ms + m_warmUpMs;
        for (const Point &p : m_points)
            if (p.ms >= warm) { from = p; break; }
    }
    // While it runs and nothing arrives any more, the pause counts too
    const qint64 ms = (running() && m_bytes < m_maxBytes && !m_open.isEmpty() ? m_clock.elapsed() : last.ms) - from.ms;
    if (ms > 0) m_mbit = (last.bytes - from.bytes) * 8.0 / 1000 / ms;
}

void SpeedTest::tick()
{
    if (m_clock.elapsed() >= m_maxMs) {
        end();
        return;
    }
    calculate();
    emit progressed();
}

void SpeedTest::end()
{
    calculate();
    QString problem;
    if (m_mbit <= 0) problem = m_problem.isEmpty() ? QStringLiteral("Es kamen keine Daten an.") : m_problem;
    stop();
    emit finished(problem);
}

void SpeedTest::stop()
{
    m_timer.stop();
    if (!m_net) return;
    const QList<QNetworkReply *> open = m_open;
    m_open.clear(); // abort() sends finished() at once
    for (QNetworkReply *r : open) {
        r->disconnect(this);
        r->abort();
    }
    m_net->deleteLater();
    m_net = nullptr;
}
