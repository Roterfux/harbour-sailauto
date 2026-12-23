#include "mprisclient.h"
#include "../diag/watchdog.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusVariant>
#include <QDateTime>
#include <QThread>
#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>
#include <csignal>
#include <sys/types.h>
#include <QDBusMetaType>
#include <QUrl>
#include <QVariantMap>

namespace {
const char kPlayerIface[] = "org.mpris.MediaPlayer2.Player";
const char kRootIface[] = "org.mpris.MediaPlayer2";
const char kPath[] = "/org/mpris/MediaPlayer2";

QVariant getProperty(const QString &service, const char *iface, const char *name)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, QLatin1String(kPath),
                                                    QStringLiteral("org.freedesktop.DBus.Properties"),
                                                    QStringLiteral("Get"));
    m << QLatin1String(iface) << QLatin1String(name);
    const Watchdog::Task watch("Musik: Player abfragen");
    QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 500);
    if (r.type() != QDBusMessage::ReplyMessage || r.arguments().isEmpty()) return QVariant();
    return r.arguments().first().value<QDBusVariant>().variant();
}

QVariantMap toMap(const QVariant &v)
{
    if (v.canConvert<QDBusArgument>()) {
        QVariantMap map;
        const QDBusArgument arg = v.value<QDBusArgument>();
        arg >> map;
        return map;
    }
    return v.toMap();
}

QString joinList(const QVariant &v)
{
    if (v.type() == QVariant::StringList) return v.toStringList().join(QStringLiteral(", "));
    return v.toString();
}
} // namespace

MprisClient::MprisClient(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &MprisClient::poll);
}

void MprisClient::start()
{
    poll();
    m_timer.start();
}

void MprisClient::stop()
{
    m_timer.stop();
}

void MprisClient::poll()
{
    QDBusConnectionInterface *bus = QDBusConnection::sessionBus().interface();
    if (!bus) return;
    const QStringList names = bus->registeredServiceNames().value();
    QStringList players;
    for (const QString &n : names)
        if (n.startsWith(QLatin1String("org.mpris.MediaPlayer2."))) players << n;

    // Prefer the app just started from the car (for 30 s, or while it plays
    // or nothing else does); else the one that is playing; else keep the
    // current one; else the first.
    QString chosen, playingOne, preferredOne;
    for (const QString &p : players) {
        if (!m_desktopOf.contains(p))
            m_desktopOf.insert(p, getProperty(p, kRootIface, "DesktopEntry").toString());
        const bool playing = getProperty(p, kPlayerIface, "PlaybackStatus").toString() == QLatin1String("Playing");
        if (playing || !m_lastActive.contains(p)) m_lastActive.insert(p, QDateTime::currentMSecsSinceEpoch());
        if (playing && playingOne.isEmpty()) playingOne = p;
        if (!m_preferred.isEmpty()
            && (m_desktopOf.value(p) == m_preferred
                || p.contains(QString(m_preferred).remove(QStringLiteral("harbour-")), Qt::CaseInsensitive)))
            preferredOne = p;
        if (playing && p == preferredOne) playingOne = p;
    }
    if (!preferredOne.isEmpty()
        && (m_preferredSince.elapsed() < 30000 || playingOne.isEmpty() || playingOne == preferredOne)) {
        chosen = preferredOne;
        m_showingPreferred = true;
    } else {
        if (!preferredOne.isEmpty()) m_preferred.clear(); // user went back to another player
        chosen = playingOne;
    }
    for (auto it = m_lastActive.begin(); it != m_lastActive.end();) { // forget closed players
        if (players.contains(it.key())) ++it;
        else it = m_lastActive.erase(it);
    }
    if (chosen.isEmpty() && players.contains(m_service)) chosen = m_service;
    if (chosen.isEmpty() && !players.isEmpty()) chosen = players.first();

    if (chosen != m_service) {
        m_service = chosen;
        m_posScale = 0.001; // learn the unit again for this player
        m_unitVotes = 0;
        m_rawPrev = -1;
        m_identity = chosen.isEmpty() ? QString() : getProperty(chosen, kRootIface, "Identity").toString();
        emit log(chosen.isEmpty() ? QStringLiteral("Musik: kein Player gefunden")
                                  : QStringLiteral("Musik: Player \"%1\" (%2), insgesamt %3 Player")
                                        .arg(m_identity, chosen).arg(players.size()));
    }
    if (m_service.isEmpty()) {
        if (m_playing) emit finished(); // the playing app went away
        m_lastStatus.clear();
        if (!m_title.isEmpty() || m_playing) {
            m_title.clear(); m_artist.clear(); m_album.clear(); m_art = QImage(); m_playing = false;
            emit changed();
        }
        return;
    }

    const QVariantMap md = toMap(getProperty(m_service, kPlayerIface, "Metadata"));
    const QString title = md.value(QStringLiteral("xesam:title")).toString();
    const QString artist = joinList(md.value(QStringLiteral("xesam:artist")));
    const QString album = md.value(QStringLiteral("xesam:album")).toString();
    const QString artUrl = md.value(QStringLiteral("mpris:artUrl")).toString();
    // mpris:length is µs. Some players send ms (a 4 min song would read as
    // 240 ms): anything under 1 s with a raw value >= 1000 is taken as ms.
    const qint64 rawLen = md.value(QStringLiteral("mpris:length")).toLongLong();
    qint64 lenMs = rawLen / 1000;
    if (lenMs < 1000 && rawLen >= 1000) lenMs = rawLen;
    if (!m_metaLogged.contains(m_service)) {
        m_metaLogged.insert(m_service);
        emit log(QStringLiteral("Musik: %1 meldet Metadaten %2").arg(playerName(), QStringList(md.keys()).join(QLatin1Char(','))));
    }
    const QString mediaUrl = md.value(QStringLiteral("xesam:url")).toString();
    if (lenMs <= 0 && !mediaUrl.isEmpty()) {
        if (!m_probedLen.contains(mediaUrl)) probeLength(mediaUrl);
        else lenMs = m_probedLen.value(mediaUrl);
    }
    const QVariant tid = md.value(QStringLiteral("mpris:trackid"));
    m_trackId = tid.canConvert<QDBusObjectPath>() ? tid.value<QDBusObjectPath>().path() : tid.toString();
    const QString status = getProperty(m_service, kPlayerIface, "PlaybackStatus").toString();
    const bool playing = status == QLatin1String("Playing");
    // Episode/album over: Playing -> Stopped (same player)
    if (m_lastStatus == QLatin1String("Playing") && status == QLatin1String("Stopped") && m_lastStatusService == m_service)
        emit finished();
    m_lastStatus = status;
    m_lastStatusService = m_service;
    const QVariant rawPosV = getProperty(m_service, kPlayerIface, "Position");
    const qint64 rawPos = rawPosV.toLongLong();
    // Unit check while playing: raw growth per ms of wall time is ~1000 for µs
    // (the spec), ~1 for ms, ~0.001 for seconds. Three agreeing polls decide.
    if (status == QLatin1String("Playing") && m_rawPrev >= 0 && rawPos > m_rawPrev && m_rawClock.isValid()
        && m_rawClock.elapsed() >= 500 && m_rawClock.elapsed() < 5000) {
        const double rate = double(rawPos - m_rawPrev) / m_rawClock.elapsed();
        const double scale = rate > 300 && rate < 3000 ? 0.001 : rate > 0.3 && rate < 3 ? 1.0
                             : rate > 0.0003 && rate < 0.003 ? 1000.0 : 0;
        if (scale > 0 && scale != m_posScale) {
            if (++m_unitVotes >= 3) {
                m_posScale = scale;
                m_unitVotes = 0;
                emit log(QStringLiteral("Musik: %1 meldet die Position in %2").arg(playerName(),
                             scale == 1.0 ? QStringLiteral("ms") : scale == 1000.0 ? QStringLiteral("Sekunden") : QStringLiteral("µs")));
            }
        } else if (scale == m_posScale) {
            m_unitVotes = 0;
        }
    }
    if (rawPos != m_rawPrev) {
        m_rawPrev = rawPos;
        m_rawClock.start();
    }
    qint64 posMs = qint64(rawPos * m_posScale);
    // Same unit mix-up for Position (ms instead of µs): far below the length
    // although the song runs for a while -> take as ms.
    if (lenMs > 10000 && rawPos > 0 && posMs < 50 && rawPos <= lenMs) posMs = rawPos;
    if (!m_reportLogged.contains(m_service)) {
        m_reportLogged.insert(m_service);
        emit log(QStringLiteral("Musik: %1 meldet Länge %2, Position %3").arg(playerName())
                     .arg(lenMs > 0 ? QStringLiteral("ja") : QStringLiteral("nein"))
                     .arg(rawPosV.isValid() ? QStringLiteral("ja") : QStringLiteral("nein")));
    }
    // Some players (e.g. TuneBridge) never update Position. Then keep our own
    // clock: from the track start, running while playing.
    {
        const bool newTrack = title != m_title || artist != m_artist;
        if (newTrack || !m_ownClock.isValid()) {
            m_ownBaseMs = 0;
            m_ownClock.start();
            m_reportedLast = posMs;
            m_stuckPolls = 0;
        } else if (!playing && m_playing) {
            m_ownBaseMs += m_ownClock.elapsed(); // pause: freeze
        } else if (playing && !m_playing) {
            m_ownClock.start();                   // resume
        }
        if (playing && posMs == m_reportedLast) ++m_stuckPolls;
        else if (posMs != m_reportedLast) m_stuckPolls = 0;
        m_reportedLast = posMs;
        if (m_stuckPolls >= 2) {
            const qint64 own = m_ownBaseMs + (playing ? m_ownClock.elapsed() : 0);
            posMs = lenMs > 0 ? qMin(own, lenMs) : own;
            if (!m_posWarned) {
                m_posWarned = true;
                emit log(QStringLiteral("Musik: %1 meldet keine Position, SailAuto zählt selbst").arg(playerName()));
            }
        } else if (playing && m_stuckPolls == 0) {
            m_ownBaseMs = posMs;                  // follow the player while it reports
            m_ownClock.start();
        }
    }

    if (artUrl != m_artUrl) {
        m_artUrl = artUrl;
        m_art = QImage();
        const QUrl u(artUrl);
        if (u.isLocalFile()) m_art.load(u.toLocalFile());
        if (!m_art.isNull()) m_art = m_art.scaled(256, 256, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    const bool trackChanged = title != m_title || artist != m_artist;
    if (trackChanged || playing != m_playing || album != m_album || lenMs != m_lengthMs || posMs != m_positionMs) {
        if (trackChanged && !title.isEmpty())
            emit log(QStringLiteral("Musik: Titelwechsel%1") // no artist/title in the shared log
                         .arg(lenMs > 0 ? QString() : posMs > 0 ? QStringLiteral(" (Player meldet keine Länge)")
                                                                : QStringLiteral(" (Player meldet weder Länge noch Position)")));
        m_title = title; m_artist = artist; m_album = album;
        m_lengthMs = lenMs; m_positionMs = posMs; m_playing = playing;
        emit changed();
    }
}

void MprisClient::call(const QString &method)
{
    if (m_service.isEmpty()) {
        emit log(QStringLiteral("Musik: kein Player für \"%1\"").arg(method));
        return;
    }
    QDBusMessage m = QDBusMessage::createMethodCall(m_service, QLatin1String(kPath),
                                                    QLatin1String(kPlayerIface), method);
    const Watchdog::Task watch("Musik: Player steuern");
    QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 1000);
    emit log(QStringLiteral("Musik: %1 -> %2%3").arg(method, playerName())
                 .arg(r.type() == QDBusMessage::ErrorMessage ? QStringLiteral(" (Fehler: %1)").arg(r.errorMessage()) : QString()));
    QTimer::singleShot(150, this, &MprisClient::poll);
}

void MprisClient::playPause() { call(QStringLiteral("PlayPause")); }
void MprisClient::play() { call(QStringLiteral("Play")); }
void MprisClient::pause() { call(QStringLiteral("Pause")); }
void MprisClient::next() { call(QStringLiteral("Next")); }
void MprisClient::previous() { call(QStringLiteral("Previous")); }

void MprisClient::seek(qint64 offsetMs)
{
    if (m_service.isEmpty()) {
        emit log(QStringLiteral("Musik: kein Player zum Spulen"));
        return;
    }
    QDBusMessage m = QDBusMessage::createMethodCall(m_service, QLatin1String(kPath),
                                                    QLatin1String(kPlayerIface), QStringLiteral("Seek"));
    m << static_cast<qlonglong>(offsetMs * 1000);
    const Watchdog::Task watch("Musik: Player steuern");
    QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 1000);
    if (r.type() == QDBusMessage::ErrorMessage)
        emit log(QStringLiteral("Musik: Spulen %1 s -> %2 (Fehler: %3)")
                     .arg(offsetMs / 1000).arg(playerName(), r.errorMessage()));
    // Show the new position right away (the next poll corrects it).
    m_positionMs = qBound<qint64>(0, m_positionMs + offsetMs, m_lengthMs > 0 ? m_lengthMs : m_positionMs + offsetMs);
    m_ownBaseMs = qMax<qint64>(0, m_ownBaseMs + offsetMs);
    emit changed();
    QTimer::singleShot(150, this, &MprisClient::poll);
}

void MprisClient::seekToFraction(double fraction)
{
    if (m_service.isEmpty() || m_lengthMs <= 0) return;
    const qint64 target = static_cast<qint64>(qBound(0.0, fraction, 1.0) * m_lengthMs);
    emit log(QStringLiteral("Musik: Spulen auf %1:%2 -> %3")
                 .arg(target / 60000).arg((target / 1000) % 60, 2, 10, QLatin1Char('0')).arg(playerName()));
    if (m_trackId.startsWith(QLatin1Char('/'))) {
        QDBusMessage m = QDBusMessage::createMethodCall(m_service, QLatin1String(kPath),
                                                        QLatin1String(kPlayerIface), QStringLiteral("SetPosition"));
        m << QVariant::fromValue(QDBusObjectPath(m_trackId)) << static_cast<qlonglong>(target * 1000);
        const Watchdog::Task watch("Musik: Player steuern");
        QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 1000);
        if (r.type() != QDBusMessage::ErrorMessage) {
            m_positionMs = target;
            emit changed();
            QTimer::singleShot(150, this, &MprisClient::poll);
            return;
        }
        emit log(QStringLiteral("Musik: SetPosition geht nicht (%1), versuche Seek").arg(r.errorMessage()));
    }
    // No track id (or refused): relative seek from the current position.
    const qint64 now = getProperty(m_service, kPlayerIface, "Position").toLongLong() / 1000;
    m_positionMs = now;
    seek(target - now);
}

void MprisClient::setPreferred(const QString &desktopId)
{
    m_preferred = desktopId;
    m_showingPreferred = false;
    m_preferredSince.start();
    QTimer::singleShot(1500, this, &MprisClient::poll);
}

QVector<MprisClient::Entry> MprisClient::browse(QString *info)
{
    QVector<Entry> out;
    if (m_service.isEmpty()) {
        if (info) *info = QStringLiteral("kein Player");
        return out;
    }
    QDBusConnection bus = QDBusConnection::sessionBus();
    // Playlists: GetPlaylists(u index, u max, s order, b reverse) -> a(oss)
    int playlists = 0, tracks = 0;
    {
        QDBusMessage m = QDBusMessage::createMethodCall(m_service, QLatin1String(kPath),
                                                        QStringLiteral("org.mpris.MediaPlayer2.Playlists"),
                                                        QStringLiteral("GetPlaylists"));
        m << 0u << 200u << QStringLiteral("Alphabetical") << false;
        const Watchdog::Task watch("Musik: Listen laden");
        const QDBusMessage r = bus.call(m, QDBus::Block, 1500);
        if (r.type() == QDBusMessage::ReplyMessage && !r.arguments().isEmpty()) {
            const QDBusArgument arg = r.arguments().first().value<QDBusArgument>();
            arg.beginArray();
            while (!arg.atEnd()) {
                QDBusObjectPath id;
                QString name, icon;
                arg.beginStructure();
                arg >> id >> name >> icon;
                arg.endStructure();
                out.append({id.path(), name, QString(), true});
                ++playlists;
            }
            arg.endArray();
        }
    }
    // TrackList: Tracks (ao) + GetTracksMetadata(ao) -> aa{sv}
    if (getProperty(m_service, kRootIface, "HasTrackList").toBool()) {
        const QVariant v = getProperty(m_service, "org.mpris.MediaPlayer2.TrackList", "Tracks");
        QList<QDBusObjectPath> ids;
        if (v.canConvert<QDBusArgument>()) v.value<QDBusArgument>() >> ids;
        if (!ids.isEmpty()) {
            QDBusMessage m = QDBusMessage::createMethodCall(m_service, QLatin1String(kPath),
                                                            QStringLiteral("org.mpris.MediaPlayer2.TrackList"),
                                                            QStringLiteral("GetTracksMetadata"));
            m << QVariant::fromValue(ids.mid(0, 200));
            const Watchdog::Task watch("Musik: Listen laden");
            const QDBusMessage r = bus.call(m, QDBus::Block, 2000);
            if (r.type() == QDBusMessage::ReplyMessage && !r.arguments().isEmpty()) {
                const QDBusArgument arg = r.arguments().first().value<QDBusArgument>();
                arg.beginArray();
                while (!arg.atEnd()) {
                    QVariantMap md;
                    arg >> md;
                    const QVariant tid = md.value(QStringLiteral("mpris:trackid"));
                    const QString id = tid.canConvert<QDBusObjectPath>() ? tid.value<QDBusObjectPath>().path() : tid.toString();
                    out.append({id, md.value(QStringLiteral("xesam:title")).toString(),
                                joinList(md.value(QStringLiteral("xesam:artist"))), false});
                    ++tracks;
                }
                arg.endArray();
            }
        }
    }
    if (info)
        *info = QStringLiteral("%1: %2 Playlists, %3 Titel in der Liste").arg(playerName()).arg(playlists).arg(tracks);
    return out;
}

void MprisClient::activate(const Entry &e)
{
    QDBusMessage m = e.playlist
        ? QDBusMessage::createMethodCall(m_service, QLatin1String(kPath), QStringLiteral("org.mpris.MediaPlayer2.Playlists"),
                                         QStringLiteral("ActivatePlaylist"))
        : QDBusMessage::createMethodCall(m_service, QLatin1String(kPath), QStringLiteral("org.mpris.MediaPlayer2.TrackList"),
                                         QStringLiteral("GoTo"));
    m << QVariant::fromValue(QDBusObjectPath(e.id));
    const Watchdog::Task watch("Musik: Eintrag wählen");
    const QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 2000);
    emit log(r.type() == QDBusMessage::ErrorMessage
                 ? QStringLiteral("Musik: Auswahl fehlgeschlagen (%1)").arg(r.errorMessage())
                 : QStringLiteral("Musik: %1 gewählt").arg(e.playlist ? QStringLiteral("Playlist") : QStringLiteral("Titel")));
    QTimer::singleShot(300, this, &MprisClient::poll);
}

QString MprisClient::serviceFor(const QString &app) const
{
    QDBusConnectionInterface *bus = QDBusConnection::sessionBus().interface();
    if (!bus) return QString();
    const QString shortName = QString(app).remove(QStringLiteral("harbour-"));
    for (const QString &n : bus->registeredServiceNames().value()) {
        if (!n.startsWith(QLatin1String("org.mpris.MediaPlayer2."))) continue;
        if (n.contains(shortName, Qt::CaseInsensitive)) return n;
        if (getProperty(n, kRootIface, "DesktopEntry").toString() == app) return n;
    }
    return QString();
}

bool MprisClient::supportsScheme(const QString &service, const QString &scheme) const
{
    if (service.isEmpty()) return false;
    return getProperty(service, kRootIface, "SupportedUriSchemes").toStringList().contains(scheme, Qt::CaseInsensitive);
}

bool MprisClient::openUri(const QString &service, const QString &uri)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, QLatin1String(kPath), QLatin1String(kPlayerIface), QStringLiteral("OpenUri"));
    m << uri;
    const Watchdog::Task watch("Musik: Titel an Player schicken");
    const QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 3000);
    const bool ok = r.type() != QDBusMessage::ErrorMessage;
    emit log(ok ? QStringLiteral("Musik: an %1 geschickt: %2").arg(service.section(QLatin1Char('.'), 3, 3), uri.section(QLatin1Char('?'), 0, 0))
                : QStringLiteral("Musik: OpenUri fehlgeschlagen (%1)").arg(r.errorMessage()));
    if (ok) setPreferred(m_desktopOf.value(service));
    QTimer::singleShot(500, this, &MprisClient::poll);
    return ok;
}

QStringList MprisClient::quitIdle(qint64 idleMs)
{
    QStringList done;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_lastActive.begin(); it != m_lastActive.end(); ++it) {
        if (now - it.value() < idleMs) continue;
        const QString svc = it.key();
        const QString name = getProperty(svc, kRootIface, "Identity").toString();
        QString how;
        if (getProperty(svc, kRootIface, "CanQuit").toBool()) {
            QDBusMessage m = QDBusMessage::createMethodCall(svc, QLatin1String(kPath), QLatin1String(kRootIface), QStringLiteral("Quit"));
            const Watchdog::Task watch("Musik: Player beenden");
            if (QDBusConnection::sessionBus().call(m, QDBus::Block, 2000).type() != QDBusMessage::ErrorMessage)
                how = QStringLiteral("beendet");
        }
        if (how.isEmpty()) {
            // No Quit: end the process that owns the bus name (same user only).
            const QDBusReply<uint> pid = QDBusConnection::sessionBus().interface()->servicePid(svc);
            if (pid.isValid() && pid.value() > 1 && ::kill(static_cast<pid_t>(pid.value()), SIGTERM) == 0)
                how = QStringLiteral("gestoppt");
        }
        if (!how.isEmpty()) {
            done << QStringLiteral("%1 %2").arg(name.isEmpty() ? svc : name, how);
            it.value() = now; // do not repeat right away
        }
    }
    if (!done.isEmpty()) QTimer::singleShot(500, this, &MprisClient::poll);
    return done;
}

QString MprisClient::quitCurrent()
{
    if (m_service.isEmpty()) return QString();
    const QString name = playerName();
    m_lastActive.insert(m_service, 0); // older than any idle limit
    const QStringList done = quitIdle(1);
    return done.isEmpty() ? QString() : name;
}

namespace {
// gst_discoverer_discover_uri blocks (network): run it in a thread.
class ProbeThread : public QThread
{
public:
    explicit ProbeThread(const QString &url) : m_url(url) {}
    qint64 ms = 0;
protected:
    void run() override
    {
        GError *err = nullptr;
        GstDiscoverer *d = gst_discoverer_new(15 * GST_SECOND, &err);
        if (!d) { if (err) g_error_free(err); return; }
        GstDiscovererInfo *info = gst_discoverer_discover_uri(d, m_url.toUtf8().constData(), &err);
        if (info) {
            ms = qint64(gst_discoverer_info_get_duration(info) / GST_MSECOND);
            g_object_unref(info);
        }
        if (err) g_error_free(err);
        g_object_unref(d);
    }
private:
    QString m_url;
};
} // namespace

void MprisClient::probeLength(const QString &url)
{
    m_probedLen.insert(url, 0);
    if (!gst_is_initialized()) gst_init(nullptr, nullptr);
    auto *t = new ProbeThread(url);
    connect(t, &QThread::finished, this, [this, t, url]() {
        m_probedLen.insert(url, t->ms);
        if (t->ms > 0) {
            emit log(QStringLiteral("Musik: Länge aus der Audiodatei: %1:%2").arg(t->ms / 60000)
                         .arg((t->ms / 1000) % 60, 2, 10, QLatin1Char('0')));
            poll();
        }
        t->deleteLater();
    });
    t->start();
}
