#include "ytdlp.h"

#include "../net/services.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTimer>

namespace {
QString localBin() { return QDir::homePath() + QStringLiteral("/.local/bin"); }
}

YtDlp::YtDlp(QObject *parent) : QObject(parent) {}

QString YtDlp::program()
{
    const QString env = QString::fromLocal8Bit(qgetenv("SAILAUTO_YTDLP"));
    if (!env.isEmpty()) return QFileInfo(env).isExecutable() ? env : QString();
    const QString local = localBin() + QStringLiteral("/yt-dlp");
    if (QFileInfo(local).isExecutable()) return local;
    return QStandardPaths::findExecutable(QStringLiteral("yt-dlp"));
}

QProcess *YtDlp::start(const QStringList &args, int timeoutMs)
{
    QProcess *p = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PATH"), localBin() + QLatin1Char(':') + env.value(QStringLiteral("PATH"))); // deno next to it
    p->setProcessEnvironment(env);
    p->start(program(), args);
    QTimer::singleShot(timeoutMs, p, [p]() { if (p->state() != QProcess::NotRunning) p->kill(); });
    return p;
}

QString YtDlp::version()
{
    if (m_versionRead) return m_version;
    m_versionRead = true;
    if (!available()) return QString();
    QProcess p;
    p.start(program(), {QStringLiteral("--version")});
    if (p.waitForFinished(8000)) m_version = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    return m_version;
}

QString YtDlp::lastError(const QByteArray &err)
{
    // the last "ERROR: ..." line, without the video address
    const QStringList lines = QString::fromUtf8(err).split(QLatin1Char('\n'), QString::SkipEmptyParts);
    for (int i = lines.size() - 1; i >= 0; --i)
        if (lines[i].startsWith(QStringLiteral("ERROR"))) return lines[i].mid(7).section(QStringLiteral(": "), -1).left(140);
    return lines.isEmpty() ? QStringLiteral("yt-dlp ohne Antwort") : lines.last().left(140);
}

void YtDlp::stream(const VideoItem &v)
{
    VideoStream s;
    s.id = v.id;
    s.title = v.title;
    s.uploader = v.uploader;
    s.seconds = v.seconds;
    if (!Services::allowOnline(Services::Video) || !available()) {
        emit streamReady(s, available() ? QStringLiteral("Video ist unter Dienste ausgeschaltet") : QStringLiteral("yt-dlp nicht installiert"));
        return;
    }
    emit log(QStringLiteral("Video: frage yt-dlp …"));
    // One file with picture and sound (GStreamer plays one address), up to 720p
    const QStringList args = {QStringLiteral("-g"), QStringLiteral("--no-playlist"), QStringLiteral("--no-warnings"),
                              QStringLiteral("-f"), QStringLiteral("best[height<=720][ext=mp4][vcodec!=none][acodec!=none]/18/best[height<=720][vcodec!=none][acodec!=none]/best[vcodec!=none][acodec!=none]"),
                              QStringLiteral("https://www.youtube.com/watch?v=") + v.id};
    QProcess *p = start(args, 45000);
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, p, s](int code, QProcess::ExitStatus) mutable {
        p->deleteLater();
        const QStringList out = QString::fromUtf8(p->readAllStandardOutput()).split(QLatin1Char('\n'), QString::SkipEmptyParts);
        if (code == 0 && out.size() == 1 && out.first().startsWith(QStringLiteral("http"))) {
            s.url = out.first().trimmed();
            s.quality = QStringLiteral("yt-dlp");
            emit streamReady(s, QString());
        } else {
            emit streamReady(s, code == 0 ? QStringLiteral("kein Stream mit Bild und Ton") : lastError(p->readAllStandardError()));
        }
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, s](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        p->deleteLater();
        emit streamReady(s, QStringLiteral("yt-dlp startet nicht"));
    });
}

QVector<VideoItem> YtDlp::parseFlat(const QByteArray &json)
{
    QVector<VideoItem> out;
    for (const QJsonValue &x : QJsonDocument::fromJson(json).object().value(QStringLiteral("entries")).toArray()) {
        const QJsonObject o = x.toObject();
        VideoItem v;
        v.id = o.value(QStringLiteral("id")).toString();
        v.seconds = int(o.value(QStringLiteral("duration")).toDouble());
        if (v.id.isEmpty() || v.seconds <= 0) continue; // channels, live
        v.title = o.value(QStringLiteral("title")).toString();
        v.uploader = o.value(QStringLiteral("channel")).toString();
        if (v.uploader.isEmpty()) v.uploader = o.value(QStringLiteral("uploader")).toString();
        v.views = qint64(o.value(QStringLiteral("view_count")).toDouble(-1));
        // smallest thumbnail that is still sharp enough for the list
        for (const QJsonValue &t : o.value(QStringLiteral("thumbnails")).toArray()) {
            const QJsonObject to = t.toObject();
            if (v.thumbnail.isEmpty() || to.value(QStringLiteral("width")).toInt() <= 360) v.thumbnail = to.value(QStringLiteral("url")).toString();
            if (to.value(QStringLiteral("width")).toInt() >= 240) break;
        }
        if (v.thumbnail.isEmpty()) v.thumbnail = QStringLiteral("https://i.ytimg.com/vi/%1/mqdefault.jpg").arg(v.id);
        out.append(v);
    }
    return out;
}

void YtDlp::search(const QString &text)
{
    if (!Services::allowOnline(Services::Video) || !available()) {
        emit listReady({}, available() ? QStringLiteral("Video ist unter Dienste ausgeschaltet") : QStringLiteral("yt-dlp nicht installiert"));
        return;
    }
    QProcess *p = start({QStringLiteral("--flat-playlist"), QStringLiteral("-J"), QStringLiteral("--no-warnings"),
                         QStringLiteral("ytsearch15:") + text}, 45000);
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, p](int code, QProcess::ExitStatus) {
        p->deleteLater();
        if (code != 0) emit listReady({}, lastError(p->readAllStandardError()));
        else emit listReady(parseFlat(p->readAllStandardOutput()), QString());
    });
}

void YtDlp::playlist(const QString &id)
{
    if (!Services::allowOnline(Services::Video) || !available()) {
        emit listReady({}, available() ? QStringLiteral("Video ist unter Dienste ausgeschaltet") : QStringLiteral("yt-dlp nicht installiert"));
        return;
    }
    QProcess *p = start({QStringLiteral("--flat-playlist"), QStringLiteral("-J"), QStringLiteral("--no-warnings"),
                         QStringLiteral("https://www.youtube.com/playlist?list=") + id}, 60000);
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, p](int code, QProcess::ExitStatus) {
        p->deleteLater();
        if (code != 0) emit listReady({}, lastError(p->readAllStandardError()));
        else emit listReady(parseFlat(p->readAllStandardOutput()), QString());
    });
}
