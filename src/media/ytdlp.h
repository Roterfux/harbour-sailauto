// yt-dlp on the phone as a second way to YouTube when Piped does not answer.
// Only used if the program is there (~/.local/bin/yt-dlp, PATH or
// SAILAUTO_YTDLP). It asks YouTube directly; newer versions want a JavaScript
// runtime (deno) for YouTube, also looked for in ~/.local/bin.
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
    QString version();          // "" if not installed (cached)
    bool available() { return !program().isEmpty(); }
    void stream(const VideoItem &v);     // -> streamReady
    void search(const QString &text);    // -> listReady
    void playlist(const QString &id);    // -> listReady

signals:
    void streamReady(const VideoStream &s, const QString &error);
    void listReady(const QVector<VideoItem> &items, const QString &error);
    void log(const QString &line);

private:
    QProcess *start(const QStringList &args, int timeoutMs);
    static QVector<VideoItem> parseFlat(const QByteArray &json);
    static QString lastError(const QByteArray &err);
    QString m_version;
    bool m_versionRead = false;
};
