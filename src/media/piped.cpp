#include "piped.h"

#include "../net/services.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace {
// German words for the car screen; Qt's own text is English and may hold the address
QString netText(QNetworkReply::NetworkError e)
{
    switch (e) {
    case QNetworkReply::OperationCanceledError:
    case QNetworkReply::TimeoutError: return QStringLiteral("Zeitüberschreitung");
    case QNetworkReply::HostNotFoundError: return QStringLiteral("Server nicht gefunden");
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::RemoteHostClosedError: return QStringLiteral("Server lehnt ab");
    case QNetworkReply::ProxyConnectionRefusedError:
    case QNetworkReply::ProxyConnectionClosedError:
    case QNetworkReply::ProxyNotFoundError:
    case QNetworkReply::ProxyTimeoutError:
    case QNetworkReply::ProxyAuthenticationRequiredError: return QStringLiteral("Proxy blockiert");
    case QNetworkReply::SslHandshakeFailedError: return QStringLiteral("Zertifikat abgelehnt");
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::UnknownNetworkError: return QStringLiteral("kein Netz");
    default: return QStringLiteral("Netzfehler %1").arg(int(e));
    }
}
}

namespace {
// Public API instances (docs: content/docs/public-instances); not checked by Piped itself
const char *kInstances[] = {"https://pipedapi.kavin.rocks", "https://pipedapi.leptons.xyz", "https://api.piped.private.coffee",
                            "https://pipedapi.adminforge.de", "https://api.piped.yt"};
const int kCount = int(sizeof(kInstances) / sizeof(kInstances[0]));
}

PipedClient::PipedClient(QObject *parent) : QObject(parent), m_net(Services::newNet(this)) {}

QString PipedClient::instance() const
{
    const QString env = QString::fromLocal8Bit(qgetenv("SAILAUTO_PIPED_URL"));
    if (!env.isEmpty()) return env;
    if (Services::mode(Services::Video) == Services::Custom) return Services::onlineUrl(Services::Video);
    return QString::fromLatin1(kInstances[m_instance % kCount]);
}

void PipedClient::get(const QString &path, int attempt, std::function<void(const QByteArray &, const QString &)> done)
{
    if (!Services::allowOnline(Services::Video)) {
        done(QByteArray(), QStringLiteral("Video ist unter Dienste ausgeschaltet"));
        return;
    }
    const QString base = instance();
    QNetworkRequest req(QUrl(base + path));
    req.setRawHeader("User-Agent", "SailAuto (Sailfish OS)");
    QNetworkReply *r = m_net->get(req);
    QTimer::singleShot(15000, r, [r]() { if (r->isRunning()) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r, path, attempt, done, base]() {
        r->deleteLater();
        const QByteArray body = r->readAll();
        QString err;
        if (r->error() != QNetworkReply::NoError) {
            // No address in the text: it may hold the search words (the log is shared)
            const int http = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            err = http > 0 ? QStringLiteral("HTTP %1").arg(http)
                           : netText(r->error());
        }
        else if (QJsonDocument::fromJson(body).isNull()) err = QStringLiteral("keine gültige Antwort");
        else if (QJsonDocument::fromJson(body).object().contains(QStringLiteral("error")))
            err = QJsonDocument::fromJson(body).object().value(QStringLiteral("error")).toString().left(120);
        if (err.isEmpty()) {
            done(body, QString());
            return;
        }
        emit log(QStringLiteral("Video: %1 antwortet nicht (%2)").arg(QUrl(base).host(), err));
        // Automatic: the next public instance
        const bool fixed = !qgetenv("SAILAUTO_PIPED_URL").isEmpty() || Services::mode(Services::Video) == Services::Custom;
        if (!fixed && attempt + 1 < kCount) {
            m_instance = (m_instance + 1) % kCount;
            get(path, attempt + 1, done);
            return;
        }
        done(QByteArray(), err);
    });
}

QVector<VideoItem> PipedClient::parseItems(const QJsonArray &a, bool playlists)
{
    QVector<VideoItem> out;
    for (const QJsonValue &v : a) {
        const QJsonObject o = v.toObject();
        const QString type = o.value(QStringLiteral("type")).toString();
        if (playlists) {
            if (type != QLatin1String("playlist")) continue;
            VideoItem it; // url "/playlist?list=<id>"
            it.id = QUrlQuery(QUrl(o.value(QStringLiteral("url")).toString()).query()).queryItemValue(QStringLiteral("list"));
            if (it.id.isEmpty()) continue;
            it.kind = QStringLiteral("yt");
            it.title = o.value(QStringLiteral("name")).toString();
            it.uploader = o.value(QStringLiteral("uploaderName")).toString();
            it.thumbnail = o.value(QStringLiteral("thumbnail")).toString();
            it.count = o.value(QStringLiteral("videos")).toInt(-1);
            out.append(it);
            continue;
        }
        if (!type.isEmpty() && type != QLatin1String("stream")) continue; // no channels / playlists
        if (o.value(QStringLiteral("isShort")).toBool()) continue;
        VideoItem it;
        const QString url = o.value(QStringLiteral("url")).toString(); // "/watch?v=<id>"
        it.id = QUrlQuery(QUrl(url).query()).queryItemValue(QStringLiteral("v"));
        if (it.id.isEmpty()) continue;
        it.title = o.value(QStringLiteral("title")).toString();
        it.uploader = o.value(QStringLiteral("uploaderName")).toString();
        it.thumbnail = o.value(QStringLiteral("thumbnail")).toString();
        it.seconds = o.value(QStringLiteral("duration")).toInt();
        it.views = qint64(o.value(QStringLiteral("views")).toDouble(-1));
        if (it.seconds <= 0) continue; // live streams: not for this test
        out.append(it);
    }
    return out;
}

void PipedClient::trending(const QString &region)
{
    get(QStringLiteral("/trending?region=") + region, 0, [this](const QByteArray &b, const QString &err) {
        emit listReady(err.isEmpty() ? parseItems(QJsonDocument::fromJson(b).array()) : QVector<VideoItem>(), err);
    });
}

void PipedClient::search(const QString &text)
{
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), text);
    q.addQueryItem(QStringLiteral("filter"), QStringLiteral("videos"));
    get(QStringLiteral("/search?") + q.toString(QUrl::FullyEncoded), 0, [this](const QByteArray &b, const QString &err) {
        emit listReady(err.isEmpty() ? parseItems(QJsonDocument::fromJson(b).object().value(QStringLiteral("items")).toArray())
                                     : QVector<VideoItem>(), err);
    });
}

void PipedClient::searchPlaylists(const QString &text)
{
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), text);
    q.addQueryItem(QStringLiteral("filter"), QStringLiteral("playlists"));
    get(QStringLiteral("/search?") + q.toString(QUrl::FullyEncoded), 0, [this](const QByteArray &b, const QString &err) {
        emit listReady(err.isEmpty() ? parseItems(QJsonDocument::fromJson(b).object().value(QStringLiteral("items")).toArray(), true)
                                     : QVector<VideoItem>(), err);
    });
}

void PipedClient::playlist(const QString &playlistId)
{
    get(QStringLiteral("/playlists/") + QString::fromLatin1(QUrl::toPercentEncoding(playlistId)), 0, [this](const QByteArray &b, const QString &err) {
        emit listReady(err.isEmpty() ? parseItems(QJsonDocument::fromJson(b).object().value(QStringLiteral("relatedStreams")).toArray())
                                     : QVector<VideoItem>(), err);
    });
}

void PipedClient::stream(const QString &videoId, int maxHeight)
{
    get(QStringLiteral("/streams/") + videoId, 0, [this, videoId, maxHeight](const QByteArray &b, const QString &err) {
        VideoStream s;
        s.id = videoId;
        if (!err.isEmpty()) {
            emit streamReady(s, err);
            return;
        }
        const QJsonObject o = QJsonDocument::fromJson(b).object();
        s.title = o.value(QStringLiteral("title")).toString();
        s.uploader = o.value(QStringLiteral("uploader")).toString();
        s.seconds = o.value(QStringLiteral("duration")).toInt();
        // Best: one file with picture and sound (MP4, normally up to 720p: the car shows 800x480 anyway)
        int bestH = -1;
        for (const QJsonValue &v : o.value(QStringLiteral("videoStreams")).toArray()) {
            const QJsonObject st = v.toObject();
            if (st.value(QStringLiteral("videoOnly")).toBool()) continue;
            const QString mime = st.value(QStringLiteral("mimeType")).toString();
            const QString fmt = st.value(QStringLiteral("format")).toString();
            if (!mime.contains(QStringLiteral("mp4")) && fmt != QLatin1String("MPEG_4") && fmt != QLatin1String("MP4")) continue;
            const int h = st.value(QStringLiteral("height")).toInt(st.value(QStringLiteral("quality")).toString().toInt());
            if (h > maxHeight) continue;
            if (h > bestH) {
                bestH = s.height = h;
                s.url = st.value(QStringLiteral("url")).toString();
                s.quality = st.value(QStringLiteral("quality")).toString();
            }
        }
        if (s.url.isEmpty()) { // else HLS (adaptive; GStreamer picks the quality)
            s.url = o.value(QStringLiteral("hls")).toString();
            s.hls = !s.url.isEmpty();
            s.quality = QStringLiteral("HLS");
        }
        emit streamReady(s, s.url.isEmpty() ? QStringLiteral("kein abspielbarer Stream") : QString());
    });
}

QImage PipedClient::thumbnail(const QString &url)
{
    if (url.isEmpty()) return QImage();
    if (m_thumbs.contains(url)) return m_thumbs.value(url);
    if (m_thumbLoading.contains(url) || m_thumbLoading.size() > 8) return QImage();
    m_thumbLoading.insert(url);
    QNetworkRequest req{QUrl(url)};
    req.setRawHeader("User-Agent", "SailAuto (Sailfish OS)");
    QNetworkReply *r = m_net->get(req);
    connect(r, &QNetworkReply::finished, this, [this, r, url]() {
        r->deleteLater();
        m_thumbLoading.remove(url);
        QImage img;
        img.loadFromData(r->readAll());
        if (m_thumbs.size() > 80) m_thumbs.clear();
        m_thumbs.insert(url, img.isNull() ? QImage(1, 1, QImage::Format_RGB32) : img.scaled(240, 135, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        emit thumbnailReady();
    });
    return QImage();
}
