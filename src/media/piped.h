// YouTube through Piped (https://github.com/TeamPiped/Piped): a front end
// with a plain JSON API, so the phone needs no YouTube code of its own.
// Endpoints (OpenAPI spec, TeamPiped/OpenAPI): /trending?region=,
// /search?q=&filter=videos, /streams/{videoId}. Public instances come and go:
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
};

struct VideoStream {
    QString id, title, uploader, url, quality;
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
    void stream(const QString &videoId);
    QImage thumbnail(const QString &url); // null until loaded (-> thumbnailReady)
    QString instance() const;

signals:
    void listReady(const QVector<VideoItem> &items, const QString &error);
    void streamReady(const VideoStream &s, const QString &error);
    void thumbnailReady();
    void log(const QString &line);

private:
    void get(const QString &path, int attempt, std::function<void(const QByteArray &, const QString &)> done);
    static QVector<VideoItem> parseItems(const QJsonArray &a);
    QNetworkAccessManager *m_net;
    int m_instance = 0;   // index into the fallback list (Automatisch)
    QHash<QString, QImage> m_thumbs;
    QSet<QString> m_thumbLoading;
};
