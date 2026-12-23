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

// Folders that may hold yt-dlp (and deno, its JavaScript runtime for YouTube's
// challenges): SailAuto's own, then the ones FinTube/FinTune keep up to date
// (only run from there, never written), then ~/.local/bin and ~/.deno/bin.
QStringList toolDirs()
{
    const QString share = QDir::homePath() + QStringLiteral("/.local/share/");
    return {share + QStringLiteral("org.roterfux/harbour-sailauto/bin"), share + QStringLiteral("harbour-fintube/bin"),
            share + QStringLiteral("harbour-fintune/bin"), share + QStringLiteral("harbour-youfish/bin"), localBin(),
            QDir::homePath() + QStringLiteral("/.deno/bin")};
}
} // namespace

YtDlp::YtDlp(QObject *parent) : QObject(parent) {}

QString YtDlp::program()
{
    const QString env = QString::fromLocal8Bit(qgetenv("SAILAUTO_YTDLP"));
    if (!env.isEmpty()) return QFileInfo(env).isExecutable() ? env : QString();
    for (const QString &d : toolDirs()) {
        const QString f = d + QStringLiteral("/yt-dlp");
        if (QFileInfo(f).isExecutable()) return f;
    }
    return QStandardPaths::findExecutable(QStringLiteral("yt-dlp"));
}

QString YtDlp::deno()
{
    for (const QString &d : toolDirs()) {
        const QString f = d + QStringLiteral("/deno");
        if (QFileInfo(f).isExecutable()) return f;
    }
    return QStandardPaths::findExecutable(QStringLiteral("deno"));
}

QProcess *YtDlp::start(const QStringList &args, int timeoutMs)
{
    QProcess *p = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    QString path = env.value(QStringLiteral("PATH"));
    const QString d = deno();
    if (!d.isEmpty()) path = QFileInfo(d).absolutePath() + QLatin1Char(':') + path; // yt-dlp finds deno on PATH
    env.insert(QStringLiteral("PATH"), localBin() + QLatin1Char(':') + path);
    p->setProcessEnvironment(env);
    p->start(program(), args);
    QTimer::singleShot(timeoutMs, p, [p]() { if (p->state() != QProcess::NotRunning) p->kill(); });
    return p;
}

QString YtDlp::version()
{
    if (m_versionRead || !available()) return m_version;
    m_versionRead = true;
    QProcess *p = new QProcess(this);
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, p](int, QProcess::ExitStatus) {
        p->deleteLater();
        m_version = QString::fromUtf8(p->readAllStandardOutput()).trimmed();
        if (!m_version.isEmpty()) emit versionKnown();
    });
    QTimer::singleShot(15000, p, [p]() { p->kill(); });
    p->start(program(), {QStringLiteral("--version")});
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

void YtDlp::stream(const VideoItem &v, bool single, int limit)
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
    emit log(QStringLiteral("Video: frage yt-dlp%1 …").arg(deno().isEmpty() ? QString() : QStringLiteral(" (mit Deno)")));
    // As FinTube: picture and sound as separate streams (YouTube hardly offers
    // both in one file any more), the player runs both. The car screen is
    // mostly 800x480, so up to 480p, H.264 first (hardware decoder), then VP9; the old
    // combined formats only as the last way. A sharper car screen gets more lines.
    QString fmt = single ? QStringLiteral("18/b[height<=480][vcodec!=none][acodec!=none]/b")
                               : QStringLiteral("bv*[height<=480][vcodec^=avc1]+ba[ext=m4a]/bv*[height<=480][vcodec^=avc1]+ba"
                                                "/bv*[height<=480][vcodec^=vp9]+ba/b[height<=480][vcodec!=none][acodec!=none]/18/b");
    fmt.replace(QStringLiteral("<=480"), QStringLiteral("<=%1").arg(limit > 0 ? qMin(limit, m_maxHeight) : m_maxHeight));
    const QStringList args = {QStringLiteral("-J"), QStringLiteral("--no-playlist"), QStringLiteral("--no-warnings"),
                              QStringLiteral("-f"), fmt, QStringLiteral("https://www.youtube.com/watch?v=") + v.id};
    QProcess *p = start(args, 60000);
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, p, s](int code, QProcess::ExitStatus status) mutable {
        p->deleteLater();
        if (status != QProcess::NormalExit) { // killed after the timeout: exit code reads 0
            emit streamReady(s, QStringLiteral("Zeitüberschreitung"));
            return;
        }
        if (code != 0) {
            emit streamReady(s, lastError(p->readAllStandardError()));
            return;
        }
        const QJsonObject o = QJsonDocument::fromJson(p->readAllStandardOutput()).object();
        auto headersOf = [](const QJsonObject &f) {
            QList<QPair<QByteArray, QByteArray>> h;
            const QJsonObject hh = f.value(QStringLiteral("http_headers")).toObject();
            for (auto it = hh.constBegin(); it != hh.constEnd(); ++it)
                h.append(qMakePair(it.key().toUtf8(), it.value().toString().toUtf8()));
            return h;
        };
        auto describe = [](const QJsonObject &f) {
            const QString codec = f.value(QStringLiteral("vcodec")).toString().section(QLatin1Char('.'), 0, 0);
            const int h = f.value(QStringLiteral("height")).toInt();
            return h > 0 ? QStringLiteral("%1p %2").arg(h).arg(codec) : codec;
        };
        const QJsonArray parts = o.value(QStringLiteral("requested_formats")).toArray();
        if (parts.size() == 2) { // picture + sound
            for (const QJsonValue &pv : parts) {
                const QJsonObject f = pv.toObject();
                const bool video = f.value(QStringLiteral("vcodec")).toString() != QLatin1String("none");
                if (video) {
                    s.url = f.value(QStringLiteral("url")).toString();
                    s.headers = headersOf(f);
                    s.height = f.value(QStringLiteral("height")).toInt();
                    s.quality = QStringLiteral("yt-dlp, %1 + Ton getrennt").arg(describe(f));
                } else {
                    s.audioUrl = f.value(QStringLiteral("url")).toString();
                }
            }
        } else {
            s.url = o.value(QStringLiteral("url")).toString();
            s.headers = headersOf(o);
            s.height = o.value(QStringLiteral("height")).toInt();
            s.quality = QStringLiteral("yt-dlp, %1").arg(describe(o));
        }
        if (!s.url.startsWith(QStringLiteral("http")) || (parts.size() == 2 && !s.audioUrl.startsWith(QStringLiteral("http")))) {
            emit streamReady(s, QStringLiteral("yt-dlp gab keine Stream-Adresse"));
            return;
        }
        emit streamReady(s, QString());
    });
    // Qt 5.6: no errorOccurred
    connect(p, static_cast<void (QProcess::*)(QProcess::ProcessError)>(&QProcess::error), this, [this, p, s](QProcess::ProcessError e) {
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
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, p](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        if (status != QProcess::NormalExit) emit listReady({}, QStringLiteral("Zeitüberschreitung"));
        else if (code != 0) emit listReady({}, lastError(p->readAllStandardError()));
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
    connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, p](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        if (status != QProcess::NormalExit) emit listReady({}, QStringLiteral("Zeitüberschreitung"));
        else if (code != 0) emit listReady({}, lastError(p->readAllStandardError()));
        else emit listReady(parseFlat(p->readAllStandardOutput()), QString());
    });
}
