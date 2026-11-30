// SailAuto's own player for the car: internet radio (Radio Browser station
// directory) and music files from the phone's music folder. Plays with
// GStreamer playbin (sound goes the normal way: PulseAudio -> car) and shows
// up as an MPRIS player "SailAuto", so the car's music page, steering wheel
// keys and progress bar work with it like with any other player.
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

typedef struct _GstElement GstElement;
class QNetworkAccessManager;

struct RadioStation {
    QString name, url, favicon, info; // info: country, tags, bitrate
};

// One song of a queue. uri: file path, http(s) URL, or "ytvid:<id>" (the
// stream URL is asked for with needUrl() when the song comes up).
struct QueueItem {
    QString uri, title, artist, cover; // cover: local file or URL
    int seconds = 0;
};

class OwnPlayer : public QObject
{
    Q_OBJECT
public:
    explicit OwnPlayer(QObject *parent = nullptr);
    ~OwnPlayer() override;

    // Radio
    void playStation(const RadioStation &s);
    // The list the station came from (SailWave, search, favorites): next / previous step through it
    void setStationList(const QVector<RadioStation> &list, const QString &source);
    QString stationSource() const { return m_isRadio ? m_stationSource : QString(); }
    int stationCount() const { return m_stationList.size(); }
    const QVector<RadioStation> &stationList() const { return m_stationList; }

    // Podcast episodes: where listening stopped, and which are done (kept in the settings)
    static qint64 savedPosition(const QString &url);
    static bool episodeDone(const QString &url);
    static void setEpisodeDone(const QString &url, bool done);
    void markCurrentDone() { if (playingEpisode()) setEpisodeDone(m_files.value(m_index), true); }
    bool playingEpisode() const { return m_episodes && !m_isRadio && m_index >= 0; }
    void searchStations(const QString &text);        // -> stationsFound
    void topStations(const QString &countryCode);    // -> stationsFound
    QVector<RadioStation> favorites() const;
    bool isFavorite(const QString &url) const;
    void toggleFavorite();                            // current station
    bool playingRadio() const { return m_isRadio && m_pipe; }
    QString currentStationUrl() const { return m_station.url; }

    // Music files
    static QStringList musicRoots();
    void playFiles(const QStringList &files, int index);
    // Podcast episodes (stream URLs, seekable), queue for next/previous
    void playEpisodes(const QStringList &urls, const QStringList &titles, int index,
                      const QString &podcast, const QString &imageUrl, const QList<int> &seconds = QList<int>(),
                      const QStringList &podcasts = QStringList(), const QStringList &images = QStringList());

    // Songs from another app's lists (TuneBridge), next/previous within them
    void playQueue(const QVector<QueueItem> &items, int index, const QString &album);
    void resolved(int index, const QString &url); // answer to needUrl; empty url = skip

    // Transport (also via MPRIS)
    void play();
    void pause();
    void playPause();
    void stop();
    void next();
    void previous();
    void seek(qint64 offsetMs);
    void setPosition(qint64 ms);

    // State for MPRIS
    QString status() const;            // Playing / Paused / Stopped
    QVariantMap metadata() const;
    qint64 positionMs() const;

signals:
    void stationsFound(const QVector<RadioStation> &stations, const QString &error);
    void changed();
    void log(const QString &line);
    void needUrl(int index, const QString &videoId);

private:
    void playIndex(int index);
    void startUri(const QString &uri);
    // Station address may be a playlist (.pls / .m3u / .asx, SailWave keeps
    // those): look inside and play the first stream; real streams play as is.
    void startStation(const QString &url, int depth);
    int m_stationGen = 0;
    void pollBus();
    void fetchIcon(const QString &url, int forIndex = -1);

    GstElement *m_pipe = nullptr;
    QTimer m_busTimer;
    QNetworkAccessManager *m_net = nullptr;
    bool m_isRadio = false;
    RadioStation m_station;
    QStringList m_files;         // local files or http URLs (episodes)
    QStringList m_titles;        // episode titles (empty for files)
    QString m_queueAlbum, m_queueImage;
    QList<int> m_queueSeconds;   // length from the feed, until GStreamer knows it
    QStringList m_queueArtists, m_queueCovers; // per song (playQueue only)
    int m_index = -1;
    QString m_title, m_artist, m_album, m_artFile;
    QString m_state = QStringLiteral("Stopped");
    qint64 m_durationMs = 0;
    QVector<RadioStation> m_stationList;
    QString m_stationSource;
    bool m_episodes = false;     // the queue is podcast episodes (resume, done marks)
    QStringList m_queueAlbums, m_queueImages; // per episode (list across podcasts)
    qint64 m_resumeMs = 0;       // jump there once the stream runs
    QElapsedTimer m_resumeClock; // jumped just now: an error then means the server cannot jump
    QElapsedTimer m_saveClock;
    void saveEpisodePosition();
};
