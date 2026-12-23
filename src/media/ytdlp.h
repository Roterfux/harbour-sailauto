// yt-dlp on the phone: the main way to YouTube (as in FinTube), Piped is the
// fallback. Found in SailAuto's own bin folder, in FinTube's (its yt-dlp and
// deno are kept up to date there; SailAuto only runs them), ~/.local/bin, PATH
// or SAILAUTO_YTDLP. Newer versions want deno for YouTube's challenges.
#pragma once

#include "piped.h"

#include <QObject>
#include <QString>

class QProcess;

class YtDlp : public QObject
{
    Q_OBJECT
public:
    explicit YtDlp(QObject *parent = nullptr);
    static QString program();   // empty: not installed
    static QString deno();      // JavaScript runtime yt-dlp uses for YouTube (empty: none)
    QString version();          // "" at first: asked in the background, versionKnown() follows
    bool available() { return !program().isEmpty(); }
    // -> streamReady; single: one file with picture and sound (360p), when the split streams fail
    void setMaxHeight(int h) { m_maxHeight = qMax(480, h); } // lines of the car screen
    void stream(const VideoItem &v, bool single = false, int limit = 0); // limit: at most so many lines (slow network)
    void search(const QString &text);    // -> listReady
    void playlist(const QString &id);    // -> listReady

signals:
    void versionKnown();
    void streamReady(const VideoStream &s, const QString &error);
    void listReady(const QVector<VideoItem> &items, const QString &error);
    void log(const QString &line);

private:
    QProcess *start(const QStringList &args, int timeoutMs);
    static QVector<VideoItem> parseFlat(const QByteArray &json);
    static QString lastError(const QByteArray &err);
    QString m_version;
    int m_maxHeight = 480;
    bool m_versionRead = false;
};
