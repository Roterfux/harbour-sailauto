// Pictures for the car's radio (Autoradio app): the album cover for the song
// in the radio text (iTunes search, service "covers"), else the station logo
// (radio-browser favicon, service "radio"). Only artist/title or the station
// name leave the phone. Small memory cache, nothing is written to disk.
#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>

class QNetworkAccessManager;

class RadioArt : public QObject
{
    Q_OBJECT
public:
    explicit RadioArt(QObject *parent = nullptr);
    // Wanted picture: song cover if artist/title are set, else station logo.
    void want(const QString &station, const QString &artist, const QString &title);
    QImage image() const { return m_image; }
    QString kind() const { return m_kind; } // "cover", "logo" or ""

signals:
    void changed();
    void log(const QString &line);

private:
    void fetchCover(const QString &key, const QString &artist, const QString &title);
    void fetchLogo(const QString &key, const QString &station, int variant);
    void loadImage(const QString &key, const QString &url, const QString &kind);
    void show(const QString &key);

    QNetworkAccessManager *m_net;
    QString m_wantKey;                    // "c:artist|title" or "l:station"
    QHash<QString, QImage> m_cache;       // key -> picture (null: none found)
    QHash<QString, QString> m_cacheKind;
    QImage m_image;
    QString m_kind;
};
