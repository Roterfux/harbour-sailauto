#include "tempo.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace {
const int kStreams = 3; // one alone is held back by TCP on fast lines
const qint64 kSmallest = 16 * 1024, kLargest = 4 * 1024 * 1024; // one upload
const int kPieceMs = 500;     // uploads are sized to take about this long
const int kStalledMs = 3000;  // nothing confirmed for this long: the pause counts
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

void SpeedTest::begin(qint64 maxBytes, bool upload)
{
    stop();
    m_upload = upload;
    m_given = 0;
    m_pieces.clear();
    m_maxBytes = maxBytes;
    m_bytes = 0;
    m_mbit = 0;
    m_points.clear();
    m_problem.clear();
    // A new one each time: kept-open connections may belong to the network used before
    m_net = new QNetworkAccessManager(this);
    m_clock.start();
    m_timer.start();
}

void SpeedTest::startUpload(qint64 maxBytes)
{
    begin(maxBytes, true);
    for (int i = 0; i < kStreams; ++i) sendNext(i, kSmallest);
    emit progressed();
}

void SpeedTest::sendNext(int stream, qint64 size)
{
    static const QByteArray data(int(kLargest), 'x');
    size = qMin(qBound(kSmallest, size, kLargest), m_maxBytes - m_given);
    if (size <= 0) return;
    m_given += size;
    QNetworkRequest q{QUrl(m_uploadUrl)};
    q.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Netzmesser"));
    q.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
    const qint64 since = m_clock.elapsed();
    QNetworkReply *r = m_net->post(q, QByteArray::fromRawData(data.constData(), int(size)));
    m_open << r;
    connect(r, &QNetworkReply::finished, this, [=]() { sent(r, stream, size, since); });
}

void SpeedTest::sent(QNetworkReply *r, int stream, qint64 size, qint64 since)
{
    if (!m_open.removeOne(r)) return;
    r->deleteLater();
    if (r->error() == QNetworkReply::NoError && r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
        const qint64 now = m_clock.elapsed();
        m_bytes += size;
        m_pieces.append({stream, since, now, size});
        sendNext(stream, qMin(size * 4, size * kPieceMs / qMax<qint64>(1, now - since)));
    } else {
        noteProblem(r);
    }
    if (m_open.isEmpty()) end();
}

// Each piece spread evenly over the time it took; counted up to where all rows are confirmed
void SpeedTest::calculateUpload()
{
    if (m_pieces.isEmpty()) return;
    qint64 last[kStreams] = {}, to = m_clock.elapsed(), newest = 0;
    for (const Piece &p : m_pieces) last[p.stream] = p.to;
    for (qint64 t : last)
        if (t) { to = qMin(to, t); newest = qMax(newest, t); }
    if (m_given < m_maxBytes && !m_open.isEmpty() && m_clock.elapsed() - newest > kStalledMs) to = m_clock.elapsed();
    const qint64 from = to >= 2 * m_warmUpMs ? m_warmUpMs : m_pieces.first().from;
    if (to <= from) return;
    double sum = 0;
    for (const Piece &p : m_pieces) {
        const qint64 a = qMax(from, p.from), b = qMin(to, p.to);
        if (b > a) sum += double(p.bytes) * (b - a) / (p.to - p.from);
    }
    m_mbit = sum * 8.0 / 1000 / (to - from);
}

void SpeedTest::start(qint64 maxBytes)
{
    begin(maxBytes, false);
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
    noteProblem(r);
    if (m_open.isEmpty()) end();
}

void SpeedTest::noteProblem(QNetworkReply *r)
{
    const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 429) m_problem = QStringLiteral("Der Testserver lässt gerade keine weitere Messung zu. Später noch einmal versuchen.");
    else if (status && status != 200) m_problem = QStringLiteral("Der Testserver lehnt ab (HTTP %1).").arg(status);
    else if (r->error() == QNetworkReply::HostNotFoundError) m_problem = QStringLiteral("Keine Internetverbindung, oder die Namensauflösung scheitert.");
    else if (r->error() == QNetworkReply::SslHandshakeFailedError) m_problem = QStringLiteral("Keine sichere Verbindung zum Testserver.");
    else if (r->error() != QNetworkReply::NoError) m_problem = QStringLiteral("Der Testserver ist nicht erreichbar.");
}

// Speed between the end of the warm-up (TCP starts slowly) and the last data
void SpeedTest::calculate()
{
    if (m_upload) {
        calculateUpload();
        return;
    }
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
    if (m_mbit <= 0) problem = m_problem.isEmpty() ? m_upload ? QStringLiteral("Der Testserver hat keine Daten bestätigt.") : QStringLiteral("Es kamen keine Daten an.") : m_problem;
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
