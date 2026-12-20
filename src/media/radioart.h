// Pictures for the car's radio (Autoradio app): the album cover for the song
// in the radio text (iTunes search, service "covers"), else the station logo
// (radio-browser favicon, service "radio"). Only artist/title or the station
// name leave the phone. Covers stay in memory; station logos are kept in the
// cache folder (they rarely change, and the list has many stations).
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

class QNetworkAccessManager;

class RadioArt : public QObject
{
    Q_OBJECT
public:
    // a station as far as known: RDS name from the car's list, full name from
    // the radio text ("HITRADIO OE3"), frequency and PI code (country)
    struct Station { QString name, fullName; qint64 freq = 0; int pi = 0; };

    explicit RadioArt(QObject *parent = nullptr);
    // Wanted picture: song cover if artist/title are set, else station logo.
    void want(const Station &station, const QString &artist, const QString &title);
    QImage image() const { return m_image; }
    QString kind() const { return m_kind; } // "cover", "logo" or ""
    qint64 durationMs() const { return m_durationMs; } // length of the wanted song (iTunes), 0 unknown
    // Logo for the station list: cached picture or null (then fetched, logosChanged follows)
    QImage logo(const Station &station);
    // search helpers (also for RadioNow): names to try, country from the PI code
    static QStringList logoNames(const Station &s);
    static QString country(int pi);
    static QString logoKey(const Station &s);

signals:
    void changed();
    void logosChanged();

private:
    void fetchCover(const QString &key, const QString &artist, const QString &title);
    void loadImage(const QString &key, const QString &url, const QString &kind);
    void show(const QString &key);
    // logos: one search at a time, several name variants per station
    void queueLogo(const Station &s);
    void nextLogo();
    void logoSearch(const QString &key, const QStringList &tries); // "CC|name" each, CC may be empty
    void logoDone(const QString &key, const QImage &img);
    QString logoFile(const QString &key) const;

    QNetworkAccessManager *m_net;
    QString m_wantKey;                    // "c:artist|title" or a logo key
    QHash<QString, QImage> m_cache;       // key -> cover (null: none found)
    QHash<QString, QString> m_cacheKind;
    QHash<QString, qint64> m_duration;    // cover key -> song length
    QHash<QString, QImage> m_logos;       // logo key -> picture (null: none found)
    QList<QPair<QString, Station>> m_logoQueue;
    QSet<QString> m_logoAsked;
    bool m_logoBusy = false;
    QElapsedTimer m_logoOffline; // network failed: no logo searches for 5 minutes
    void logoFailed(const QString &key);
    QImage m_image;
    QString m_kind;
    qint64 m_durationMs = 0;
};
