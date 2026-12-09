// TuneBridge (Spotify / YouTube Music app for Sailfish) has no lists over
// MPRIS, so SailAuto reads its files (read only, TuneBridge writes them):
//   ~/.local/share/harbour-tunebridge/
//     favourites.json, history.json           [track, ...]
//     library.json                            {"lists": [entry, ...], "liked": n}
//     links.json                              [entry, ...]
//     list-<kind>-<id>.json                   [track, ...] last loaded songs of a list
//     matches.json                            {spotifyId: {videoId, ...}}
//   ~/.cache/harbour-tunebridge/audio/<videoId>.m4a   songs kept on the phone
// track = {id, title, artists, album, cover, ms, videoId?}; entry = {kind, id, name, sub, cover, count}
// SailAuto only shows these lists; TuneBridge itself plays and searches,
// controlled through its car extension (docs/tunebridge-carlink.md).
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVector>

class TuneBridgeSource : public QObject
{
    Q_OBJECT
public:
    explicit TuneBridgeSource(QObject *parent = nullptr);

    struct Entry { QString kind, id, name, sub; int count = 0; };
    struct Track { QString id, title, artists, album, cover, videoId; int seconds = 0; };

    static bool installed();
    // Lists like TuneBridge's start page: on the phone, favourites, recent, playlists, albums
    QVector<Entry> lists() const;
    // Songs of a list; *note says why it is empty (not opened in TuneBridge yet, ...)
    QVector<Track> tracks(const QString &kind, const QString &id, QString *note = nullptr) const;
    // TuneBridge with car control (MPRIS OpenUri, scheme "tunebridge"): it writes
    // the result of an online search to car-search.json {query, tracks:[track]}
    bool readCarSearch(const QString &query, qint64 notBeforeMs, QVector<Track> *tracks) const;

private:
    QString videoIdOf(const Track &t) const;
    QString savedFile(const QString &videoId) const;
    static Track toTrack(const QJsonObject &o);
    QVector<Track> readTracks(const QString &file) const;
    QVector<Track> allKnown() const;

    QString m_data, m_cache;
    mutable QJsonObject m_matches;
    mutable qint64 m_matchesStamp = -1;
};
