// Controller: video app - sources, playback, quality
#include "controller.h"
#include "net/services.h"

#include <QDateTime>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1Char>
#include <QSettings>
#include <QString>
#include <QUrl>
#include <QVector>

static QJsonObject videoToJson(const VideoItem &v)
{
    QJsonObject o;
    o.insert(QStringLiteral("id"), v.id);
    o.insert(QStringLiteral("title"), v.title);
    o.insert(QStringLiteral("uploader"), v.uploader);
    o.insert(QStringLiteral("thumbnail"), v.thumbnail);
    o.insert(QStringLiteral("seconds"), v.seconds);
    return o;
}

static QVector<VideoItem> videosFromJson(const QJsonArray &a)
{
    QVector<VideoItem> out;
    for (const QJsonValue &x : a) {
        const QJsonObject o = x.toObject();
        VideoItem v;
        v.id = o.value(QStringLiteral("id")).toString();
        if (v.id.isEmpty()) continue;
        v.title = o.value(QStringLiteral("title")).toString();
        v.uploader = o.value(QStringLiteral("uploader")).toString();
        v.thumbnail = o.value(QStringLiteral("thumbnail")).toString();
        v.seconds = o.value(QStringLiteral("seconds")).toInt();
        out.append(v);
    }
    return out;
}

// A call or a traffic announcement: the video waits and goes on by itself afterwards.
// ▶ during the wait plays on at once.
void Controller::updateVideoHold()
{
    const bool traffic = m_exlap.carRadio().traffic;
    if (m_videoTraffic && !traffic) m_videoCarBreak = false; // the car took the sound just for this
    m_videoTraffic = traffic;
    if (!m_video.active()) {
        m_videoHeld = false;
        m_videoCarBreak = false;
        m_videoHoldWhy.clear();
        return;
    }
    const QString why = callBlocksAudio() || m_routerPausedForCall ? QStringLiteral("Anruf")
                        : traffic ? QStringLiteral("Verkehrsfunk")
                        : m_videoCarBreak ? QStringLiteral("Auto braucht den Ton") : QString();
    if (why == m_videoHoldWhy) return;
    const bool begins = m_videoHoldWhy.isEmpty();
    m_videoHoldWhy = why;
    if (begins && m_video.playing()) {
        m_video.pause();
        m_videoHeld = true;
        appendLog(QStringLiteral("Video: pausiert (%1)").arg(why));
    } else if (why.isEmpty() && m_videoHeld) {
        m_videoHeld = false;
        if (standing() && !m_video.playing()) {
            m_video.resume();
            appendLog(QStringLiteral("Video: läuft weiter"));
        }
    }
    pushVideoState();
}

void Controller::pushVideoState()
{
    CarScreen::VideoState v;
    v.active = m_video.active();
    v.playing = m_video.playing();
    v.buffering = m_video.buffering();
    v.posMs = m_video.positionMs();
    v.durMs = m_video.durationMs();
    v.title = v.active ? m_video.title() : m_videoCurrent.title;
    // What the picture is waiting for, so that a slow network does not look like a crash
    if (m_videoAsk.isValid()) {
        v.wait = m_videoTriedOther || m_videoTriedSingle ? QStringLiteral("Anderer Weg …") : QStringLiteral("Suche Video …");
        const int s = int(m_videoAsk.elapsed() / 1000);
        if (s >= 3) v.wait += QStringLiteral(" %1 s").arg(s);
    } else if (m_videoSwitching && (videoWaits() || m_video.frame().isNull())) {
        v.wait = QStringLiteral("Zu langsam, hole %1p …").arg(m_videoWant);
    } else if (v.buffering) {
        v.wait = QStringLiteral("Puffert …");
        v.waitPercent = m_video.bufferPercent();
    } else if (v.active && m_video.frame().isNull()) {
        v.wait = QStringLiteral("Lädt Video …");
    } else if (videoWaits()) {
        v.wait = QStringLiteral("Lädt nach …");
    }
    v.delayMs = m_video.delayMs();
    v.fill = m_video.fill();
    if (m_videoHeld) v.hold = m_videoHoldWhy;
    for (const VideoItem &f : m_videoFavs)
        if (f.id == m_videoCurrent.id) v.fav = true;
    for (const auto &l : m_videoLists) {
        v.lists.append(l.first);
        for (const VideoItem &it : l.second)
            if (it.id == m_videoCurrent.id) {
                v.inLists.append(l.first);
                break;
            }
    }
    v.hasNext = v.active && m_videoQueuePos >= 0 && m_videoQueuePos + 1 < m_videoQueue.size();
    m_screen.setVideoState(v);
}

void Controller::pushVideoThumbs()
{
    for (const VideoItem &v : m_videoItems) {
        const QImage img = m_piped.thumbnail(v.thumbnail);
        if (!img.isNull()) m_screen.setVideoThumb(v.thumbnail, img);
    }
}

void Controller::loadVideoLibrary()
{
    QSettings s;
    m_videoFavs = videosFromJson(QJsonDocument::fromJson(s.value(QStringLiteral("video/favorites")).toByteArray()).array());
    m_videoLists.clear();
    for (const QJsonValue &x : QJsonDocument::fromJson(s.value(QStringLiteral("video/lists")).toByteArray()).array()) {
        const QJsonObject o = x.toObject();
        const QString name = o.value(QStringLiteral("name")).toString();
        const QVector<VideoItem> items = videosFromJson(o.value(QStringLiteral("items")).toArray());
        if (!name.isEmpty() && !items.isEmpty()) m_videoLists.append(qMakePair(name, items));
    }
}

void Controller::saveVideoLibrary()
{
    QJsonArray favs;
    for (const VideoItem &v : m_videoFavs) favs.append(videoToJson(v));
    QJsonArray lists;
    for (const auto &l : m_videoLists) {
        QJsonArray items;
        for (const VideoItem &v : l.second) items.append(videoToJson(v));
        QJsonObject o;
        o.insert(QStringLiteral("name"), l.first);
        o.insert(QStringLiteral("items"), items);
        lists.append(o);
    }
    QSettings s;
    s.setValue(QStringLiteral("video/favorites"), QJsonDocument(favs).toJson(QJsonDocument::Compact));
    s.setValue(QStringLiteral("video/lists"), QJsonDocument(lists).toJson(QJsonDocument::Compact));
    pushVideoState();
}

// Favourites / own playlists into the car list (no network)
void Controller::showVideoSource()
{
    QVector<VideoItem> items;
    QString note;
    if (m_videoSource == 1) {
        items = m_videoFavs;
        note = QStringLiteral("Noch keine Favoriten.\nIm Player den Stern antippen.");
    } else if (m_videoSource == 2) {
        for (const auto &l : m_videoLists) {
            VideoItem v;
            v.id = l.first;
            v.title = l.first;
            v.kind = QStringLiteral("pl");
            v.count = l.second.size();
            v.thumbnail = l.second.first().thumbnail;
            items.append(v);
        }
        note = QStringLiteral("Noch keine eigenen Listen: im Player das Listen-Symbol antippen.\n"
                              "„Suchen“ findet hier YouTube-Playlists.");
    } else if (m_videoSource == 3) {
        for (const auto &l : m_videoLists)
            if (l.first == m_videoListName) items = l.second;
        note = QStringLiteral("Liste ist leer");
    }
    m_videoItems = items;
    m_screen.setVideoList(items, note, false);
    pushVideoThumbs();
}

void Controller::playVideoItem(const VideoItem &v)
{
    m_videoCurrent = v;
    m_videoTriedOther = false;
    m_videoTriedSingle = false;
    m_video.stop();
    m_screen.setVideoFrame(QImage());
    m_videoSwitching = m_videoSmallest = false;
    m_videoStall.invalidate();
    m_videoStalls.clear();
    m_videoWaited = m_videoStallMs = 0;
    m_videoPos = 0;
    m_videoHeight = 0;
    if (m_videoLimitClock.isValid() && m_videoLimitClock.elapsed() > 600000) m_videoLimit = 0; // try the full size again
    m_videoAsk.start();
    askVideoStream();
    pushVideoState();
}

void Controller::askVideoStream()
{
    if (ytDlpFirst()) m_ytdlp.stream(m_videoCurrent, false, m_videoLimit);
    else m_piped.stream(m_videoCurrent.id, m_videoLimit > 0 ? m_videoLimit : 720);
}

// Next smaller picture (360, 240, 144 lines); false: there is none
bool Controller::videoSmaller(const QString &why)
{
    if (m_videoSwitching || m_videoSmallest || m_videoCurrent.id.isEmpty()) return false;
    const int now = m_videoHeight > 0 ? m_videoHeight : 480;
    m_videoWant = now > 360 ? 360 : now > 240 ? 240 : now > 144 ? 144 : 0;
    if (m_videoWant == 0) {
        m_videoSmallest = true;
        return false;
    }
    appendLog(QStringLiteral("Video: %1, versuche %2p").arg(why).arg(m_videoWant));
    m_videoSwitching = true;
    m_videoLimit = m_videoWant;
    m_videoLimitClock.start();
    if (!m_video.active()) m_videoAsk.start();
    askVideoStream();
    return true;
}

// Should run but does not: the player fills up, or no new picture came for a second
bool Controller::videoWaits() const
{
    return m_video.buffering() || (m_video.playing() && m_videoMoved.isValid() && m_videoMoved.elapsed() > 1000);
}

// Waiting too long, or again and again: the network is too slow for this size
void Controller::watchVideoStall()
{
    if (m_video.positionMs() > 0) m_videoPos = m_video.positionMs();
    const bool noPicture = m_video.frame().isNull();
    if (!m_video.playing() || !m_videoMoved.isValid()) m_videoMoved.start();
    const qint64 dt = m_videoStall.isValid() ? qMin<qint64>(m_videoStall.elapsed(), 1000) : 0;
    m_videoStall.start();
    if (m_videoSwitching || m_videoSmallest || !m_video.playing()) return;
    if (!noPicture && !videoWaits()) { // runs: waiting is forgiven slowly
        m_videoWaited = qMax<qint64>(0, m_videoWaited - dt / 4);
        m_videoStallCounted = false;
        m_videoStallMs = 0;
        return;
    }
    m_videoWaited += dt;
    m_videoStallMs += dt;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!noPicture && !m_videoStallCounted && m_videoStallMs > 1500) { // short ones and jumps do not count
        m_videoStallCounted = true;
        m_videoStalls.append(now);
    }
    while (!m_videoStalls.isEmpty() && now - m_videoStalls.first() > 60000) m_videoStalls.removeFirst();
    if (m_videoWaited > 12000) videoSmaller(QStringLiteral("lädt zu langsam"));
    else if (m_videoStalls.size() >= 3) videoSmaller(QStringLiteral("stockt immer wieder"));
}

int Controller::videoWay() const
{
    return qBound(0, QSettings().value(QStringLiteral("video/source"), 0).toInt(), 2);
}

// Like FinTube: YouTube straight through yt-dlp when it is there ("automatic"),
// Piped only as the fallback (its public servers are mostly blocked by YouTube)
bool Controller::ytDlpFirst() const
{
    const int w = videoWay();
    return w == 2 || (w == 0 && !YtDlp::program().isEmpty());
}

QString Controller::ytDlpInfo()
{
    if (!m_ytdlp.available())
        return tr("yt-dlp nicht gefunden. Am einfachsten FinTube installieren und dort yt-dlp laden (SailAuto nutzt es mit), "
                  "oder yt-dlp nach ~/.local/bin (README, Abschnitt 0.46.0).");
    const QString v = m_ytdlp.version();
    return tr("yt-dlp gefunden: %1%2").arg(YtDlp::program(), v.isEmpty() ? QString() : QStringLiteral(" (") + v + QLatin1Char(')'));
}

void Controller::onVideoList(const QVector<VideoItem> &items, const QString &err, bool viaYtDlp)
{
    if (m_videoSource >= 1 && m_videoSource <= 3) return; // own lists are showing meanwhile
    // Piped failed: the same search / playlist once more through yt-dlp
    if (!err.isEmpty() && !viaYtDlp && videoWay() == 0 && m_ytdlp.available() && !m_videoListTriedPiped
        && (!m_videoLastSearch.isEmpty() || !m_videoLastPlaylist.isEmpty())) {
        appendLog(QStringLiteral("Video: Piped ohne Liste (%1), versuche yt-dlp").arg(err));
        if (!m_videoLastSearch.isEmpty()) m_ytdlp.search(m_videoLastSearch);
        else m_ytdlp.playlist(m_videoLastPlaylist);
        return;
    }
    // yt-dlp failed (automatic): once more through Piped
    if (!err.isEmpty() && viaYtDlp && videoWay() == 0 && !m_videoListTriedPiped
        && (!m_videoLastSearch.isEmpty() || !m_videoLastPlaylist.isEmpty())) {
        appendLog(QStringLiteral("Video: yt-dlp ohne Liste (%1), versuche Piped").arg(err));
        m_videoListTriedPiped = true;
        if (!m_videoLastSearch.isEmpty()) m_piped.search(m_videoLastSearch);
        else m_piped.playlist(m_videoLastPlaylist);
        return;
    }
    m_videoListTriedPiped = false;
    m_videoItems = items;
    // the log gets the count and the way, never the search words
    appendLog(err.isEmpty() ? QStringLiteral("Video: %1 Videos über %2").arg(items.size()).arg(viaYtDlp ? QStringLiteral("yt-dlp") : QUrl(m_piped.instance()).host())
                            : QStringLiteral("Video: Liste nicht geladen (%1)").arg(err));
    QString note;
    if (!err.isEmpty()) {
        note = QStringLiteral("Nicht geladen: ") + err;
        if (!viaYtDlp && m_videoLastSearch.isEmpty() && m_videoLastPlaylist.isEmpty() && m_ytdlp.available())
            note += QStringLiteral("\nSuchen geht auch über yt-dlp.");
    }
    m_screen.setVideoList(items, note, false);
    pushVideoThumbs();
}

void Controller::onVideoStream(const VideoStream &st, const QString &err, bool viaYtDlp)
{
    if (st.id != m_videoCurrent.id) return; // an older request
    if (!m_videoSwitching && !m_videoAsk.isValid()) return; // closed meanwhile
    if (m_videoSwitching && m_video.active()
        && (!err.isEmpty() || st.height <= 0 || (m_videoHeight > 0 && st.height >= m_videoHeight))) {
        appendLog(QStringLiteral("Video: nichts Kleineres bekommen (%1), bleibt wie es ist").arg(err.isEmpty() ? st.quality : err));
        m_videoSwitching = false;
        m_videoSmallest = true;
        return;
    }
    if (!err.isEmpty() && !viaYtDlp && videoWay() == 0 && m_ytdlp.available() && !m_videoTriedOther) {
        appendLog(QStringLiteral("Video: Piped ohne Stream (%1), versuche yt-dlp").arg(err));
        m_videoTriedOther = true;
        m_ytdlp.stream(m_videoCurrent, false, m_videoLimit);
        return;
    }
    if (!err.isEmpty() && viaYtDlp && videoWay() == 0 && !m_videoTriedOther) {
        appendLog(QStringLiteral("Video: yt-dlp ohne Stream (%1), versuche Piped").arg(err));
        m_videoTriedOther = true;
        m_piped.stream(m_videoCurrent.id, m_videoLimit > 0 ? m_videoLimit : 720);
        return;
    }
    m_videoAsk.invalidate();
    m_videoSwitching = false;
    if (!err.isEmpty()) {
        appendLog(QStringLiteral("Video: kein Stream (%1)").arg(err));
        m_screen.showNotification(QStringLiteral("Video"), QStringLiteral("Video lässt sich nicht abspielen"), err, QStringLiteral("none"));
        m_screen.setVideoState({});
        m_screen.closeVideoPlayer();
        return;
    }
    appendLog(QStringLiteral("Video: Stream %1%2").arg(st.quality, st.hls ? QStringLiteral(" (HLS)") : QString()));
    if (m_mpris.playing()) m_mpris.pause(); // the music stops while the video runs
    const bool byHand = m_video.active() && !m_video.playing() && !m_videoHeld; // paused by hand: stays so
    const qint64 from = m_videoPos;
    m_video.play(st.url, st.title.isEmpty() ? m_videoCurrent.title : st.title, st.audioUrl, st.headers);
    if (from > 2000) m_video.startAt(from);
    m_videoHeight = st.height;
    m_videoStalls.clear();
    m_videoWaited = m_videoStallMs = 0;
    if (byHand || !standing()) m_video.pause(); // starts when standing (tap ▶)
    m_videoHeld = false;
    m_videoCarBreak = false; // chosen by hand after the car took the sound
    m_videoHoldWhy.clear();  // a call or announcement is on already: wait for its end
    updateVideoHold();
    pushVideoState();
}
