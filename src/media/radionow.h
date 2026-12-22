// What the car's radio station plays, when its radio text does not say:
// most stations also stream on the internet and put "Artist - Title" into
// the stream (ICY StreamTitle). SailAuto finds the stream via radio-browser
// (service "radionow"), opens it every 30 s just until the first title comes
// (a few KB, the sound is thrown away) and closes it again.
// The internet stream runs some seconds behind the FM broadcast.
#pragma once

#include "radioart.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>

class QNetworkAccessManager;
class QNetworkReply;

class RadioNow : public QObject
{
    Q_OBJECT
public:
    explicit RadioNow(QObject *parent = nullptr);
    // the station to follow; empty name: stop
    void follow(const RadioArt::Station &station);
    QString artist() const { return m_artist; }
    QString title() const { return m_title; }
    // false: the stream was found by a related name only, it may be a sister station
    bool exact() const { return !m_loose.contains(m_key); }
    qint64 songMs() const; // since the title changed while we watched, -1 unknown

signals:
    void changed();
    void log(const QString &line);

private:
    void findStream();
    void findNext(const QStringList &tries);
    void poll();
    void parseMeta(const QByteArray &meta);
    void setSong(const QString &artist, const QString &title);

    QNetworkAccessManager *m_net;
    RadioArt::Station m_station;
    QString m_key;                       // station being followed
    QHash<QString, QString> m_streams;   // station key -> stream url ("" none)
    QSet<QString> m_loose;               // station keys whose stream name only resembles ours
    QElapsedTimer m_lastTitle;           // last time the stream sent a title
    QString m_url;
    QTimer m_poll;
    QPointer<QNetworkReply> m_reply;
    QByteArray m_buf;
    int m_metaInt = 0;
    int m_polls = 0;
    QString m_artist, m_title;
    QElapsedTimer m_songClock;
    bool m_songStartSeen = false;
    QElapsedTimer m_offline; // network failed: no new search for 5 minutes
};
