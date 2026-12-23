// YouTube through Piped (https://github.com/TeamPiped/Piped): a front end
// with a plain JSON API, so the phone needs no YouTube code of its own.
// Endpoints (OpenAPI spec, TeamPiped/OpenAPI): /trending?region=,
// /search?q=&filter=videos|playlists, /streams/{videoId}, /playlists/{id}
// (the last one is not in the spec, the Piped web app uses it). Public instances come and go:
// with "Automatisch" the next known instance is tried when one fails.
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <functional>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

class QNetworkAccessManager;

struct VideoItem {
    QString id, title, uploader, thumbnail;
    int seconds = 0;
    qint64 views = -1;
    QString kind;   // "" video, "yt" YouTube playlist, "pl" own list
    int count = -1; // playlists: number of videos
};

struct VideoStream {
    QString id, title, uploader, url, quality;
    QString audioUrl;                 // separate sound track (yt-dlp: video-only + audio-only, as FinTube)
    QList<QPair<QByteArray, QByteArray>> headers; // HTTP headers the stream wants (yt-dlp's User-Agent …)
    int height = 0;                   // lines of the picture, 0 = not known
    bool hls = false;
    int seconds = 0;
};

class PipedClient : public QObject
{
    Q_OBJECT
public:
    explicit PipedClient(QObject *parent = nullptr);
    void trending(const QString &region);
    void search(const QString &text);
    void searchPlaylists(const QString &text);
    void playlist(const QString &playlistId); // -> listReady with its videos
    void stream(const QString &videoId, int maxHeight = 720); // smaller: for a slow network
    QImage thumbnail(const QString &url); // null until loaded (-> thumbnailReady)
    QString instance() const;

signals:
    void listReady(const QVector<VideoItem> &items, const QString &error);
    void streamReady(const VideoStream &s, const QString &error);
    void thumbnailReady();
    void log(const QString &line);

private:
    void get(const QString &path, int attempt, std::function<void(const QByteArray &, const QString &)> done);
    static QVector<VideoItem> parseItems(const QJsonArray &a, bool playlists = false);
    QNetworkAccessManager *m_net;
    int m_instance = 0;   // index into the fallback list (Automatisch)
    QHash<QString, QImage> m_thumbs;
    QSet<QString> m_thumbLoading;
};
