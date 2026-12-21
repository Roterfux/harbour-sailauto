#include "ownplayer.h"

#include "../net/services.h"

#include <QCryptographicHash>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>
#include <gst/gst.h>

// ---------------------------------------------------------------- MPRIS

namespace {
const char kBusName[] = "org.mpris.MediaPlayer2.harbour-sailauto";

class MprisRoot : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")
    Q_PROPERTY(bool CanQuit READ canQuit)
    Q_PROPERTY(bool CanRaise READ canRaise)
    Q_PROPERTY(bool HasTrackList READ hasTrackList)
    Q_PROPERTY(QString Identity READ identity)
    Q_PROPERTY(QString DesktopEntry READ desktopEntry)
    Q_PROPERTY(QStringList SupportedUriSchemes READ schemes)
    Q_PROPERTY(QStringList SupportedMimeTypes READ mimes)
public:
    explicit MprisRoot(QObject *p) : QDBusAbstractAdaptor(p) {}
    bool canQuit() const { return true; }
    bool canRaise() const { return false; }
    bool hasTrackList() const { return false; }
    QString identity() const { return QStringLiteral("SailAuto Radio & Musik"); }
    QString desktopEntry() const { return QStringLiteral("harbour-sailauto"); }
    QStringList schemes() const { return {QStringLiteral("http"), QStringLiteral("https"), QStringLiteral("file")}; }
    QStringList mimes() const { return {QStringLiteral("audio/mpeg"), QStringLiteral("audio/ogg"), QStringLiteral("audio/flac")}; }
public slots:
    void Raise() {}
    void Quit() { static_cast<OwnPlayer *>(parent())->stop(); }
};

class MprisPlayer : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")
    Q_PROPERTY(QString PlaybackStatus READ status)
    Q_PROPERTY(QVariantMap Metadata READ metadata)
    Q_PROPERTY(qlonglong Position READ position)
    Q_PROPERTY(double Rate READ rate)
    Q_PROPERTY(double Volume READ volume)
    Q_PROPERTY(bool CanGoNext READ yes)
    Q_PROPERTY(bool CanGoPrevious READ yes)
    Q_PROPERTY(bool CanPlay READ yes)
    Q_PROPERTY(bool CanPause READ yes)
    Q_PROPERTY(bool CanSeek READ yes)
    Q_PROPERTY(bool CanControl READ yes)
public:
    explicit MprisPlayer(OwnPlayer *p) : QDBusAbstractAdaptor(p), m_p(p) {}
    QString status() const { return m_p->status(); }
    QVariantMap metadata() const { return m_p->metadata(); }
    qlonglong position() const { return m_p->positionMs() * 1000; }
    double rate() const { return 1.0; }
    double volume() const { return 1.0; }
    bool yes() const { return true; }
public slots:
    void Play() { m_p->play(); }
    void Pause() { m_p->pause(); }
    void PlayPause() { m_p->playPause(); }
    void Stop() { m_p->stop(); }
    void Next() { m_p->next(); }
    void Previous() { m_p->previous(); }
    void Seek(qlonglong us) { m_p->seek(us / 1000); }
    void SetPosition(const QDBusObjectPath &, qlonglong us) { m_p->setPosition(us / 1000); }
    void OpenUri(const QString &uri) { m_p->playStation({uri, uri, QString(), QString()}); }
private:
    OwnPlayer *m_p;
};

QString radioApi()
{
    // all.api.radio-browser.info resolves to the mirrors
    return Services::onlineUrl(Services::Radio, "SAILAUTO_RADIO_URL");
}
} // namespace

// ---------------------------------------------------------------- player

OwnPlayer::OwnPlayer(QObject *parent) : QObject(parent), m_net(new QNetworkAccessManager(this))
{
    if (!gst_is_initialized()) gst_init(nullptr, nullptr);
    new MprisRoot(this);
    new MprisPlayer(this);
    m_busTimer.setInterval(200);
    connect(&m_busTimer, &QTimer::timeout, this, &OwnPlayer::pollBus);
}

OwnPlayer::~OwnPlayer()
{
    stop();
}

void OwnPlayer::startUri(const QString &uri)
{
    if (!m_pipe) {
        m_pipe = gst_element_factory_make("playbin", "sailauto-player");
        if (!m_pipe) {
            emit log(QStringLiteral("Player: GStreamer playbin fehlt"));
            return;
        }
        // Register on D-Bus only while we have something to play.
        QDBusConnection bus = QDBusConnection::sessionBus();
        bus.registerObject(QStringLiteral("/org/mpris/MediaPlayer2"), this);
        bus.registerService(QLatin1String(kBusName));
    }
    gst_element_set_state(m_pipe, GST_STATE_NULL);
    g_object_set(G_OBJECT(m_pipe), "uri", uri.toUtf8().constData(), nullptr);
    gst_element_set_state(m_pipe, GST_STATE_PLAYING);
    m_state = QStringLiteral("Playing");
    m_durationMs = 0;
    m_busTimer.start();
    emit changed();
}

namespace {
QString episodeKey(const QString &url)
{
    return QString::fromLatin1(QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Md5).toHex().left(16));
}
} // namespace

qint64 OwnPlayer::savedPosition(const QString &url)
{
    return QSettings().value(QStringLiteral("podcastPos/") + episodeKey(url), 0).toLongLong();
}

bool OwnPlayer::episodeDone(const QString &url)
{
    return QSettings().value(QStringLiteral("podcastDone/") + episodeKey(url), false).toBool();
}

void OwnPlayer::setEpisodeDone(const QString &url, bool done)
{
    QSettings st;
    if (done) {
        st.setValue(QStringLiteral("podcastDone/") + episodeKey(url), true);
        st.remove(QStringLiteral("podcastPos/") + episodeKey(url));
    } else {
        st.remove(QStringLiteral("podcastDone/") + episodeKey(url));
    }
}

void OwnPlayer::saveEpisodePosition()
{
    if (!playingEpisode() || !m_pipe || m_resumeMs > 0) return;
    const QString url = m_files.value(m_index);
    const qint64 pos = positionMs();
    if (url.isEmpty() || pos < 5000) return;
    qint64 len = m_durationMs > 0 ? m_durationMs : qint64(m_queueSeconds.value(m_index, 0)) * 1000;
    if (len > 0 && (pos > len * 97 / 100 || (len > 600000 && len - pos < 30000))) { // the end: counts as heard
        if (!episodeDone(url)) emit log(QStringLiteral("Podcast: Folge gehört"));
        setEpisodeDone(url, true);
        return;
    }
    QSettings().setValue(QStringLiteral("podcastPos/") + episodeKey(url), pos);
}

void OwnPlayer::setStationList(const QVector<RadioStation> &list, const QString &source)
{
    m_stationList = list;
    m_stationSource = source;
}

void OwnPlayer::playStation(const RadioStation &s)
{
    saveEpisodePosition();
    m_isRadio = true;
    m_station = s;
    m_files.clear();
    m_index = -1;
    m_title = s.name;
    m_artist = s.info;
    m_album.clear();
    m_artFile.clear();
    if (!s.favicon.isEmpty()) fetchIcon(s.favicon);
    emit log(QStringLiteral("Player: Radio-Sender gewählt")); // no station name in the shared log
    startStation(s.url, 0);
}

void OwnPlayer::startStation(const QString &url, int depth)
{
    const int gen = ++m_stationGen;
    if (!url.startsWith(QLatin1String("http")) || depth > 2) {
        startUri(url);
        return;
    }
    QNetworkRequest req{QUrl(url)};
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    req.setRawHeader("Icy-MetaData", "0");
    QNetworkReply *r = m_net->get(req);
    auto decide = [this, r, url, depth, gen]() {
        if (r->property("done").toBool()) return;
        r->setProperty("done", true);
        const QString type = r->header(QNetworkRequest::ContentTypeHeader).toString().toLower();
        const QByteArray head = r->peek(16384);
        r->abort();
        r->deleteLater();
        if (gen != m_stationGen) return; // another station was picked meanwhile
        const QString text = QString::fromUtf8(head).trimmed();
        const bool pls = type.contains(QLatin1String("scpls")) || text.startsWith(QLatin1String("[playlist]"), Qt::CaseInsensitive);
        const bool hls = text.contains(QLatin1String("#EXT-X-"));
        const bool m3u = !hls && (type.contains(QLatin1String("mpegurl")) || text.startsWith(QLatin1String("#EXTM3U"))
                                  || url.endsWith(QLatin1String(".m3u"), Qt::CaseInsensitive));
        const bool asx = type.contains(QLatin1String("x-ms-asf")) || text.startsWith(QLatin1String("<asx"), Qt::CaseInsensitive);
        QString next;
        if (pls || m3u || asx) {
            QRegExp rx(pls ? QStringLiteral("File\\d+\\s*=\\s*(\\S+)") : asx ? QStringLiteral("href\\s*=\\s*\"([^\"]+)\"")
                                                                  : QStringLiteral("^(https?://\\S+)"));
            rx.setCaseSensitivity(Qt::CaseInsensitive);
            for (const QString &line : text.split(QLatin1Char('\n'))) {
                const QString l = line.trimmed();
                if (l.startsWith(QLatin1Char('#'))) continue;
                if (rx.indexIn(l) >= 0) { next = rx.cap(1).trimmed(); break; }
            }
        }
        if (!next.isEmpty()) {
            emit log(QStringLiteral("Player: Senderliste (%1), spiele den Stream darin").arg(pls ? QStringLiteral("PLS") : asx ? QStringLiteral("ASX") : QStringLiteral("M3U")));
            startStation(next, depth + 1);
        } else {
            startUri(url);
        }
    };
    // Enough to decide: the headers plus a few bytes, or the end of a small file
    connect(r, &QNetworkReply::readyRead, this, [r, decide]() { if (r->bytesAvailable() >= 512) decide(); });
    connect(r, &QNetworkReply::finished, this, decide);
    QTimer::singleShot(5000, r, decide);
}

void OwnPlayer::playFiles(const QStringList &files, int index)
{
    m_titles.clear();
    m_queueAlbum.clear();
    m_queueImage.clear();
    playEpisodes(files, QStringList(), index, QString(), QString(), QList<int>());
}

void OwnPlayer::playEpisodes(const QStringList &urls, const QStringList &titles, int index,
                             const QString &podcast, const QString &imageUrl, const QList<int> &seconds,
                             const QStringList &podcasts, const QStringList &images)
{
    if (index < 0 || index >= urls.size()) return;
    saveEpisodePosition();
    m_episodes = !titles.isEmpty() && urls.value(index).startsWith(QLatin1String("http"));
    m_queueAlbums = podcasts;
    m_queueImages = images;
    m_queueSeconds = seconds;
    m_files = urls;
    m_titles = titles;
    m_queueArtists.clear();
    m_queueCovers.clear();
    m_queueAlbum = podcast;
    m_queueImage = imageUrl;
    playIndex(index);
}

void OwnPlayer::playQueue(const QVector<QueueItem> &items, int index, const QString &album)
{
    if (index < 0 || index >= items.size()) return;
    saveEpisodePosition();
    m_episodes = false;
    m_queueAlbums.clear();
    m_queueImages.clear();
    m_files.clear();
    m_titles.clear();
    m_queueArtists.clear();
    m_queueCovers.clear();
    m_queueSeconds.clear();
    for (const QueueItem &it : items) {
        m_files << it.uri;
        m_titles << it.title;
        m_queueArtists << (it.artist.isEmpty() ? QStringLiteral(" ") : it.artist); // non-empty marks a queue
        m_queueCovers << it.cover;
        m_queueSeconds << it.seconds;
    }
    m_queueAlbum = album;
    m_queueImage.clear();
    playIndex(index);
}

void OwnPlayer::resolved(int index, const QString &url)
{
    if (index != m_index || index < 0 || index >= m_files.size()) return;
    if (url.isEmpty()) {
        emit log(QStringLiteral("Player: Song %1 nicht abspielbar, nächster").arg(index + 1));
        if (index + 1 < m_files.size()) playIndex(index + 1);
        else { m_state = QStringLiteral("Stopped"); emit changed(); }
        return;
    }
    m_files[index] = url;
    startUri(url);
}

void OwnPlayer::playIndex(int index)
{
    if (index < 0 || index >= m_files.size()) return;
    if (index != m_index) saveEpisodePosition();
    ++m_stationGen; // drop a station's playlist check still on the way
    m_isRadio = false;
    m_index = index;
    m_resumeMs = 0;
    const QString item = m_files[index];
    const bool remote = item.startsWith(QLatin1String("http")) || item.startsWith(QLatin1String("ytvid:"));
    m_artist = m_queueArtists.value(index).trimmed();
    m_artFile.clear();
    if (!m_queueArtists.isEmpty()) {
        const QFileInfo fi(item);
        m_title = m_titles.value(index, remote ? QString() : fi.completeBaseName());
        m_album = m_queueAlbum;
        const QString cover = m_queueCovers.value(index);
        if (cover.startsWith(QLatin1String("http"))) fetchIcon(cover, index);
        else if (!cover.isEmpty() && QFile::exists(cover)) m_artFile = cover;
    } else if (remote) {
        m_title = m_titles.value(index, QUrl(item).fileName());
        m_album = m_queueAlbums.value(index, m_queueAlbum);
        const QString img = m_queueImages.value(index, m_queueImage);
        if (!img.isEmpty()) fetchIcon(img);
        if (m_episodes && !episodeDone(item)) {
            m_resumeMs = savedPosition(item);
            if (m_resumeMs > 0)
                emit log(QStringLiteral("Podcast: weiter bei %1:%2").arg(m_resumeMs / 60000).arg((m_resumeMs / 1000) % 60, 2, 10, QLatin1Char('0')));
        }
    } else {
        const QFileInfo fi(item);
        m_title = fi.completeBaseName();
        m_album = fi.dir().dirName();
        for (const QString &c : {QStringLiteral("cover.jpg"), QStringLiteral("folder.jpg"), QStringLiteral("cover.png"), QStringLiteral("Cover.jpg")})
            if (QFile::exists(fi.dir().filePath(c))) { m_artFile = fi.dir().filePath(c); break; }
    }
    emit log(QStringLiteral("Player: %1 %2 von %3").arg(m_queueArtists.isEmpty() ? (remote ? QStringLiteral("Folge") : QStringLiteral("Datei"))
                                                                                 : QStringLiteral("Song"))
                 .arg(index + 1).arg(m_files.size()));
    if (item.startsWith(QLatin1String("ytvid:"))) {
        // stream address comes later (resolved); show the song meanwhile
        if (m_pipe) gst_element_set_state(m_pipe, GST_STATE_NULL);
        m_state = QStringLiteral("Playing");
        m_durationMs = 0;
        emit changed();
        emit needUrl(index, item.mid(6));
        return;
    }
    startUri(remote ? item : QUrl::fromLocalFile(item).toString());
}

void OwnPlayer::play()
{
    if (!m_pipe) return;
    gst_element_set_state(m_pipe, GST_STATE_PLAYING);
    m_state = QStringLiteral("Playing");
    emit changed();
}

void OwnPlayer::pause()
{
    if (!m_pipe) return;
    saveEpisodePosition();
    gst_element_set_state(m_pipe, GST_STATE_PAUSED);
    m_state = QStringLiteral("Paused");
    emit changed();
}

void OwnPlayer::playPause()
{
    if (m_state == QLatin1String("Playing")) pause(); else play();
}

void OwnPlayer::stop()
{
    ++m_stationGen; // a playlist check still on the way must not start the radio again
    saveEpisodePosition();
    m_busTimer.stop();
    if (m_pipe) {
        gst_element_set_state(m_pipe, GST_STATE_NULL);
        gst_object_unref(m_pipe);
        m_pipe = nullptr;
        QDBusConnection::sessionBus().unregisterService(QLatin1String(kBusName));
        QDBusConnection::sessionBus().unregisterObject(QStringLiteral("/org/mpris/MediaPlayer2"));
    }
    m_state = QStringLiteral("Stopped");
    emit changed();
}

void OwnPlayer::next()
{
    if (!m_isRadio && m_index + 1 < m_files.size()) playIndex(m_index + 1);
    else if (m_isRadio && m_stationList.size() > 1) { // next in the list it came from
        for (int i = 0; i < m_stationList.size(); ++i)
            if (m_stationList[i].url == m_station.url) { playStation(m_stationList[(i + 1) % m_stationList.size()]); return; }
        playStation(m_stationList.first());
    } else if (m_isRadio) { // next favorite
        const QVector<RadioStation> fav = favorites();
        if (fav.size() < 2 || !isFavorite(m_station.url))
            emit log(QStringLiteral("Player: kein anderer Sender zum Weiterschalten (Liste %1: %2 Sender, %3 Favoriten)")
                         .arg(m_stationSource.isEmpty() ? QStringLiteral("–") : m_stationSource).arg(m_stationList.size()).arg(fav.size()));
        for (int i = 0; i < fav.size(); ++i)
            if (fav[i].url == m_station.url) { playStation(fav[(i + 1) % fav.size()]); return; }
        if (!fav.isEmpty()) playStation(fav.first());
    }
}

void OwnPlayer::previous()
{
    if (!m_isRadio) {
        if (positionMs() > 3000 || m_index == 0) setPosition(0);
        else playIndex(m_index - 1);
    } else if (m_stationList.size() > 1) {
        const int n = m_stationList.size();
        for (int i = 0; i < n; ++i)
            if (m_stationList[i].url == m_station.url) { playStation(m_stationList[(i + n - 1) % n]); return; }
        playStation(m_stationList.last());
    } else {
        const QVector<RadioStation> fav = favorites();
        for (int i = 0; i < fav.size(); ++i)
            if (fav[i].url == m_station.url) { playStation(fav[(i + fav.size() - 1) % fav.size()]); return; }
    }
}

void OwnPlayer::seek(qint64 offsetMs)
{
    setPosition(qMax<qint64>(0, positionMs() + offsetMs));
}

void OwnPlayer::setPosition(qint64 ms)
{
    if (!m_pipe || m_isRadio) return;
    gst_element_seek_simple(m_pipe, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT),
                            ms * GST_MSECOND);
}

qint64 OwnPlayer::positionMs() const
{
    gint64 pos = 0;
    if (m_pipe && gst_element_query_position(m_pipe, GST_FORMAT_TIME, &pos)) return pos / GST_MSECOND;
    return 0;
}

QString OwnPlayer::status() const
{
    return m_state;
}

QVariantMap OwnPlayer::metadata() const
{
    QVariantMap m;
    m.insert(QStringLiteral("mpris:trackid"), QVariant::fromValue(QDBusObjectPath(
        QStringLiteral("/org/sailauto/track/%1").arg(m_isRadio ? 0 : qMax(0, m_index)))));
    m.insert(QStringLiteral("xesam:title"), m_title);
    if (!m_artist.isEmpty()) m.insert(QStringLiteral("xesam:artist"), QStringList(m_artist));
    if (!m_album.isEmpty()) m.insert(QStringLiteral("xesam:album"), m_album);
    qint64 len = m_durationMs;
    if (len <= 0 && !m_isRadio) len = qint64(m_queueSeconds.value(m_index, 0)) * 1000; // from the feed
    if (len > 0 && !m_isRadio) m.insert(QStringLiteral("mpris:length"), len * 1000);
    if (!m_artFile.isEmpty()) m.insert(QStringLiteral("mpris:artUrl"), QUrl::fromLocalFile(m_artFile).toString());
    return m;
}

void OwnPlayer::pollBus()
{
    if (!m_pipe) return;
    if (playingEpisode() && m_state == QLatin1String("Playing")
        && (!m_saveClock.isValid() || m_saveClock.elapsed() > 10000)) {
        m_saveClock.start();
        saveEpisodePosition();
    }
    GstBus *bus = gst_element_get_bus(m_pipe);
    while (GstMessage *msg = gst_bus_pop(bus)) {
        switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_EOS: {
            if (playingEpisode()) {
                setEpisodeDone(m_files.value(m_index), true);
                emit log(QStringLiteral("Podcast: Folge zu Ende"));
            }
            int nx = m_index + 1;
            while (m_episodes && nx < m_files.size() && episodeDone(m_files[nx])) ++nx; // heard ones: skip
            if (!m_isRadio && nx < m_files.size())
                playIndex(nx);
            else { m_state = QStringLiteral("Stopped"); emit changed(); }
            break;
        }
        case GST_MESSAGE_ASYNC_DONE:
            if (m_resumeMs > 0 && !m_isRadio) { // stream ready: jump to where listening stopped
                const qint64 to = m_resumeMs;
                m_resumeMs = 0;
                gboolean seekable = FALSE;
                GstQuery *q = gst_query_new_seeking(GST_FORMAT_TIME);
                if (gst_element_query(m_pipe, q)) gst_query_parse_seeking(q, nullptr, &seekable, nullptr, nullptr);
                gst_query_unref(q);
                if (seekable) {
                    m_resumeClock.start();
                    setPosition(to);
                } else {
                    emit log(QStringLiteral("Podcast: Server kann nicht springen, Folge läuft von vorn"));
                }
            }
            break;
        case GST_MESSAGE_ERROR: {
            GError *err = nullptr;
            gst_message_parse_error(msg, &err, nullptr);
            emit log(QStringLiteral("Player: Fehler %1").arg(QString::fromUtf8(err ? err->message : "?")));
            if (err) g_error_free(err);
            if (m_resumeClock.isValid() && m_resumeClock.elapsed() < 5000 && !m_isRadio && m_index >= 0) {
                // the jump failed (server without ranges): play the episode from the start
                m_resumeClock.invalidate();
                gst_message_unref(msg);
                emit log(QStringLiteral("Podcast: Sprung ging nicht, Folge läuft von vorn"));
                startUri(m_files.value(m_index));
                gst_object_unref(bus);
                return;
            }
            m_state = QStringLiteral("Stopped");
            emit changed();
            break;
        }
        case GST_MESSAGE_TAG: {
            GstTagList *tags = nullptr;
            gst_message_parse_tag(msg, &tags);
            gchar *v = nullptr;
            bool c = false;
            if (gst_tag_list_get_string(tags, GST_TAG_TITLE, &v)) {
                // Radio: TITLE is "Artist - Song" (stream title); keep the station as album.
                const QString t = QString::fromUtf8(v);
                if (m_isRadio) {
                    m_album = m_station.name;
                    const int dash = t.indexOf(QStringLiteral(" - "));
                    if (dash > 0) { m_artist = t.left(dash); m_title = t.mid(dash + 3); }
                    else m_title = t.isEmpty() ? m_station.name : t;
                } else if (!t.isEmpty() && m_titles.isEmpty()) {
                    m_title = t;
                }
                g_free(v);
                c = true;
            }
            if (!m_isRadio && gst_tag_list_get_string(tags, GST_TAG_ARTIST, &v)) {
                m_artist = QString::fromUtf8(v);
                g_free(v);
                c = true;
            }
            if (!m_isRadio && gst_tag_list_get_string(tags, GST_TAG_ALBUM, &v)) {
                m_album = QString::fromUtf8(v);
                g_free(v);
                c = true;
            }
            gst_tag_list_unref(tags);
            if (c) emit changed();
            break;
        }
        default:
            break;
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
    gint64 dur = 0;
    if (!m_isRadio && m_durationMs <= 0 && gst_element_query_duration(m_pipe, GST_FORMAT_TIME, &dur) && dur > 0) {
        m_durationMs = dur / GST_MSECOND;
        emit changed();
    }
}

void OwnPlayer::fetchIcon(const QString &url, int forIndex)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/radio");
    QDir().mkpath(dir);
    const QString file = dir + QLatin1Char('/') + QString::fromLatin1(QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Md5).toHex());
    if (QFile::exists(file)) { m_artFile = file; return; }
    QNetworkReply *r = m_net->get(QNetworkRequest(QUrl(url)));
    const bool forRadio = m_isRadio;
    const QString station = m_station.url;
    connect(r, &QNetworkReply::finished, this, [this, r, file, forIndex, forRadio, station]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) return;
        QFile f(file);
        if (f.open(QIODevice::WriteOnly)) f.write(r->readAll());
        f.close();
        if (forIndex >= 0 && forIndex != m_index) return; // song changed meanwhile
        if (forRadio && (!m_isRadio || m_station.url != station)) return; // station changed meanwhile
        m_artFile = file;
        emit changed();
    });
}

// ---------------------------------------------------------------- radio directory

static QVector<RadioStation> parseStations(const QByteArray &json)
{
    QVector<RadioStation> out;
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array()) {
        const QJsonObject o = v.toObject();
        RadioStation s;
        s.name = o.value(QStringLiteral("name")).toString().trimmed();
        s.url = o.value(QStringLiteral("url_resolved")).toString();
        if (s.url.isEmpty()) s.url = o.value(QStringLiteral("url")).toString();
        s.favicon = o.value(QStringLiteral("favicon")).toString();
        QStringList info;
        if (!o.value(QStringLiteral("country")).toString().isEmpty()) info << o.value(QStringLiteral("country")).toString();
        const QString tags = o.value(QStringLiteral("tags")).toString().section(QLatin1Char(','), 0, 1);
        if (!tags.isEmpty()) info << tags;
        if (o.value(QStringLiteral("bitrate")).toInt() > 0) info << QStringLiteral("%1 kbit/s").arg(o.value(QStringLiteral("bitrate")).toInt());
        s.info = info.join(QStringLiteral(" · "));
        if (!s.name.isEmpty() && !s.url.isEmpty()) out.append(s);
    }
    return out;
}

void OwnPlayer::searchStations(const QString &text)
{
    if (!Services::enabled(Services::Radio)) {
        emit stationsFound({}, QStringLiteral("Radiosuche ist aus (Seite Dienste)"));
        return;
    }
    QUrl url(radioApi() + QStringLiteral("/json/stations/search"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("name"), text);
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("30"));
    q.addQueryItem(QStringLiteral("hidebroken"), QStringLiteral("true"));
    q.addQueryItem(QStringLiteral("order"), QStringLiteral("clickcount"));
    q.addQueryItem(QStringLiteral("reverse"), QStringLiteral("true"));
    url.setQuery(q);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/1 (Sailfish OS)");
    QNetworkReply *r = m_net->get(req);
    connect(r, &QNetworkReply::finished, this, [this, r]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) { emit stationsFound({}, r->errorString()); return; }
        emit stationsFound(parseStations(r->readAll()), QString());
    });
}

void OwnPlayer::topStations(const QString &countryCode)
{
    if (!Services::enabled(Services::Radio)) {
        emit stationsFound({}, QStringLiteral("Radiosuche ist aus (Seite Dienste)"));
        return;
    }
    QUrl url(radioApi() + QStringLiteral("/json/stations/search"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("countrycode"), countryCode);
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("30"));
    q.addQueryItem(QStringLiteral("hidebroken"), QStringLiteral("true"));
    q.addQueryItem(QStringLiteral("order"), QStringLiteral("clickcount"));
    q.addQueryItem(QStringLiteral("reverse"), QStringLiteral("true"));
    url.setQuery(q);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "SailAuto/1 (Sailfish OS)");
    QNetworkReply *r = m_net->get(req);
    connect(r, &QNetworkReply::finished, this, [this, r]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) { emit stationsFound({}, r->errorString()); return; }
        emit stationsFound(parseStations(r->readAll()), QString());
    });
}

QVector<RadioStation> OwnPlayer::favorites() const
{
    QVector<RadioStation> out;
    QSettings st;
    const int n = st.beginReadArray(QStringLiteral("radio"));
    for (int i = 0; i < n; ++i) {
        st.setArrayIndex(i);
        out.append({st.value(QStringLiteral("name")).toString(), st.value(QStringLiteral("url")).toString(),
                    st.value(QStringLiteral("favicon")).toString(), st.value(QStringLiteral("info")).toString()});
    }
    st.endArray();
    return out;
}

bool OwnPlayer::isFavorite(const QString &url) const
{
    for (const RadioStation &s : favorites())
        if (s.url == url) return true;
    return false;
}

void OwnPlayer::toggleFavorite()
{
    if (!m_isRadio || m_station.url.isEmpty()) return;
    QVector<RadioStation> fav = favorites();
    bool removed = false;
    for (int i = 0; i < fav.size(); ++i)
        if (fav[i].url == m_station.url) { fav.remove(i); removed = true; break; }
    if (!removed) fav.append(m_station);
    QSettings st;
    st.remove(QStringLiteral("radio"));
    st.beginWriteArray(QStringLiteral("radio"));
    for (int i = 0; i < fav.size(); ++i) {
        st.setArrayIndex(i);
        st.setValue(QStringLiteral("name"), fav[i].name);
        st.setValue(QStringLiteral("url"), fav[i].url);
        st.setValue(QStringLiteral("favicon"), fav[i].favicon);
        st.setValue(QStringLiteral("info"), fav[i].info);
    }
    st.endArray();
    emit log(removed ? QStringLiteral("Player: Favorit entfernt") : QStringLiteral("Player: als Favorit gemerkt"));
    emit changed();
}

QStringList OwnPlayer::musicRoots()
{
    QStringList roots;
    const QString music = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    if (QFileInfo(music).isDir()) roots << music;
    // SD card / USB: /run/media/<user>/<label>/Music (or the card itself)
    QDirIterator it(QStringLiteral("/run/media"), QDir::Dirs | QDir::NoDotAndDotDot);
    while (it.hasNext()) {
        const QString userDir = it.next();
        for (const QFileInfo &card : QDir(userDir).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString m = card.absoluteFilePath() + QStringLiteral("/Music");
            roots << (QFileInfo(m).isDir() ? m : card.absoluteFilePath());
        }
    }
    return roots;
}

#include "ownplayer.moc"
