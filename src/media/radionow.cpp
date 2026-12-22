#include "radionow.h"

#include "../net/services.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTextCodec>
#include <QUrl>
#include <QUrlQuery>

namespace {
const int kPollMs = 30000;
const int kMaxRead = 96 * 1024; // give up when no title came in this many bytes

QString compactName(const QString &s)
{
    QString out;
    for (const QChar ch : s.toUpper())
        if ((ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) || ch.isDigit()) out += ch;
    return out;
}
} // namespace

RadioNow::RadioNow(QObject *parent) : QObject(parent), m_net(Services::newNet(this))
{
    m_poll.setInterval(kPollMs);
    connect(&m_poll, &QTimer::timeout, this, &RadioNow::poll);
}

qint64 RadioNow::songMs() const
{
    return m_songStartSeen && !m_title.isEmpty() ? m_songClock.elapsed() : -1;
}

void RadioNow::follow(const RadioArt::Station &station)
{
    const bool on = (!station.name.isEmpty() || !station.fullName.isEmpty()) && Services::allowOnline(Services::RadioNow);
    const QString key = on ? RadioArt::logoKey(station) : QString();
    if (key == m_key) {
        if (on) m_station = station; // a full name may have come
        return;
    }
    m_key = key;
    m_station = station;
    m_url.clear();
    m_polls = 0;
    m_poll.stop();
    if (m_reply) m_reply->abort();
    setSong(QString(), QString());
    m_songStartSeen = false;
    if (!on) return;
    if (!m_streams.contains(key) && m_offline.isValid() && m_offline.elapsed() < 5 * 60 * 1000) {
        m_key.clear(); // try again on a later follow()
        return;
    }
    if (m_streams.contains(key)) {
        m_url = m_streams.value(key);
        if (!m_url.isEmpty()) {
            poll();
            m_poll.start();
        }
        return;
    }
    findStream();
}

void RadioNow::findStream()
{
    const QStringList names = RadioArt::logoNames(m_station);
    const QString cc = RadioArt::country(m_station.pi);
    QStringList tries;
    for (const QString &n : names) tries << cc + QLatin1Char('|') + n;
    if (!cc.isEmpty() && !names.isEmpty()) tries << QLatin1Char('|') + names.first();
    findNext(tries);
}

void RadioNow::findNext(const QStringList &tries)
{
    const QString key = m_key;
    if (tries.isEmpty()) {
        m_streams.insert(key, QString());
        emit log(QStringLiteral("Autoradio: kein Internetstream zum Sender gefunden"));
        return;
    }
    QUrl u(Services::onlineUrl(Services::RadioNow, "SAILAUTO_RADIO_URL") + QStringLiteral("/json/stations/search"));
    QUrlQuery q;
    const QString cc = tries.first().section(QLatin1Char('|'), 0, 0);
    const QString name = tries.first().section(QLatin1Char('|'), 1);
    q.addQueryItem(QStringLiteral("name"), name);
    if (!cc.isEmpty()) q.addQueryItem(QStringLiteral("countrycode"), cc);
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("10"));
    q.addQueryItem(QStringLiteral("order"), QStringLiteral("clickcount"));
    q.addQueryItem(QStringLiteral("reverse"), QStringLiteral("true"));
    q.addQueryItem(QStringLiteral("hidebroken"), QStringLiteral("true"));
    u.setQuery(q);
    QNetworkRequest req(u);
    req.setRawHeader("User-Agent", "SailAuto (Sailfish OS car radio)");
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    QNetworkReply *r = m_net->get(req);
    connect(r, &QNetworkReply::finished, this, [this, r, key, tries, name]() {
        r->deleteLater();
        if (key != m_key) return; // station changed meanwhile
        if (r->error() != QNetworkReply::NoError && r->error() < QNetworkReply::ContentAccessDenied) {
            m_key.clear(); // no network: try again in 5 minutes
            m_offline.start();
            return;
        }
        // a plain stream (no HLS playlist), a name that starts like ours first
        const QString want = compactName(name);
        QString best, loose;
        for (const QJsonValue &v : QJsonDocument::fromJson(r->readAll()).array()) {
            const QJsonObject o = v.toObject();
            QString url = o.value(QStringLiteral("url_resolved")).toString();
            if (url.isEmpty()) url = o.value(QStringLiteral("url")).toString();
            if (!url.startsWith(QLatin1String("http")) || url.contains(QLatin1String(".m3u8")) || o.value(QStringLiteral("hls")).toInt() == 1)
                continue;
            const QString got = compactName(o.value(QStringLiteral("name")).toString());
            if (got.startsWith(want)) {
                best = url;
                break;
            }
            // only a related name: another station's songs must never show as ours
            if (loose.isEmpty() && want.size() >= 3 && got.size() >= 3 && (got.contains(want) || want.contains(got))) loose = url;
        }
        const bool related = best.isEmpty() && !loose.isEmpty();
        if (best.isEmpty()) best = loose;
        if (best.isEmpty()) {
            findNext(tries.mid(1));
            return;
        }
        m_streams.insert(key, best);
        if (related) m_loose.insert(key);
        m_url = best;
        emit log(QStringLiteral("Autoradio: Internetstream zum Sender gefunden"));
        poll();
        m_poll.start();
    });
}

// Open the stream with "Icy-MetaData: 1", read up to the first metadata block, close.
void RadioNow::poll()
{
    if (m_url.isEmpty() || m_reply) return;
    // the online song now wins over the radio text: never keep one the stream stopped confirming
    if (!m_title.isEmpty() && m_lastTitle.isValid() && m_lastTitle.elapsed() > 100000) setSong(QString(), QString());
    QNetworkRequest req{QUrl(m_url)};
    req.setRawHeader("Icy-MetaData", "1");
    req.setRawHeader("User-Agent", "SailAuto (Sailfish OS car radio)");
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    m_buf.clear();
    m_metaInt = 0;
    QNetworkReply *r = m_net->get(req);
    m_reply = r;
    const QString key = m_key;
    QTimer::singleShot(10000, r, [r]() { r->abort(); });
    connect(r, &QNetworkReply::metaDataChanged, this, [this, r]() {
        m_metaInt = r->rawHeader("icy-metaint").toInt();
        if (m_metaInt <= 0) r->abort(); // this stream sends no titles
    });
    connect(r, &QNetworkReply::readyRead, this, [this, r, key]() {
        if (key != m_key) {
            r->abort();
            return;
        }
        m_buf += r->readAll();
        if (m_metaInt <= 0) return;
        if (m_buf.size() > m_metaInt) {
            const int len = quint8(m_buf.at(m_metaInt)) * 16;
            if (len == 0) { // empty block: no title right now; wait for the next poll
                r->abort();
                return;
            }
            if (m_buf.size() >= m_metaInt + 1 + len) {
                parseMeta(m_buf.mid(m_metaInt + 1, len));
                r->abort();
                return;
            }
        }
        if (m_buf.size() > kMaxRead) r->abort();
    });
    connect(r, &QNetworkReply::finished, this, [this, r]() {
        r->deleteLater();
        if (m_reply == r) m_reply = nullptr;
        m_buf.clear();
    });
}

void RadioNow::parseMeta(const QByteArray &meta)
{
    static const QRegularExpression re(QStringLiteral("StreamTitle='(.*?)';"));
    // titles are UTF-8 mostly, Latin-1 on old servers
    QTextCodec::ConverterState st;
    QString text = QTextCodec::codecForName("UTF-8")->toUnicode(meta.constData(), meta.size(), &st);
    if (st.invalidChars > 0) text = QString::fromLatin1(meta);
    const QRegularExpressionMatch m = re.match(text);
    if (!m.hasMatch()) return;
    const QString t = m.captured(1).simplified();
    ++m_polls;
    const int dash = t.indexOf(QLatin1String(" - "));
    if (dash <= 0 || dash + 3 >= t.size()) { // station name, news, ads: no song
        setSong(QString(), QString());
        return;
    }
    const QString artist = t.left(dash).trimmed(), title = t.mid(dash + 3).trimmed();
    for (const QString &n : RadioArt::logoNames(m_station)) { // "HITRADIO OE3 - die beste Musik" is no song
        const QString c = compactName(n);
        if (c.size() >= 3 && (compactName(artist).startsWith(c) || compactName(title) == c)) {
            setSong(QString(), QString());
            return;
        }
    }
    m_lastTitle.start();
    setSong(artist, title);
}

void RadioNow::setSong(const QString &artist, const QString &title)
{
    if (artist == m_artist && title == m_title) return;
    // the start counts as seen when an earlier poll had something else
    m_songStartSeen = m_polls > 1 && !title.isEmpty();
    m_songClock.start();
    m_artist = artist;
    m_title = title;
    emit changed();
}
