#include "mprisclient.h"
#include "../net/dbusasync.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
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

const int kAnswerMs = 2000;   // a player that needs longer is frozen ...
const int kSilentMs = 10000;  // ... and is left alone for this long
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
    m_timer.start();
    poll();
}

void MprisClient::stop()
{
    m_timer.stop();
}

QVariant MprisClient::prop(const QString &service, const char *iface, const char *name) const
{
    const auto it = m_players.constFind(service);
    if (it == m_players.constEnd()) return QVariant();
    return (iface == kRootIface ? it->root : it->play).value(QLatin1String(name));
}

// Asks all players at once and evaluates when the answers are in (or the time is up)
void MprisClient::poll()
{
    if (!m_timer.isActive()) return; // stopped meanwhile
    if (m_polling) {
        m_pollAgain = true;
        return;
    }
    m_polling = true;
    const QDBusMessage list = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                                                             QStringLiteral("org.freedesktop.DBus"), QStringLiteral("ListNames"));
    DBusAsync::call(QDBusConnection::sessionBus(), list, kAnswerMs, this, [this](const QDBusMessage &r) {
        m_names.clear();
        for (const QString &n : DBusAsync::first(r).toStringList())
            if (n.startsWith(QLatin1String("org.mpris.MediaPlayer2."))) m_names << n;
        for (auto it = m_players.begin(); it != m_players.end();) { // forget closed players
            if (m_names.contains(it.key())) ++it;
            else it = m_players.erase(it);
        }
        auto open = std::make_shared<int>(1);
        const auto oneDone = [this, open]() {
            if (--*open > 0) return;
            m_polling = false;
            if (!m_timer.isActive()) return;
            evaluate();
            if (m_pollAgain) {
                m_pollAgain = false;
                QTimer::singleShot(0, this, &MprisClient::poll);
            }
        };
        for (const QString &n : m_names) {
            Player &p = m_players[n];
            if (!p.known.isValid()) p.known.start();
            if (p.silent.isValid() && p.silent.elapsed() < kSilentMs) continue; // its last words still count
            ++*open;
            ask(n, false, oneDone);
            // name, abilities: hardly ever change, but an app that just started may still add some
            if (!p.rootAge.isValid() || p.rootAge.elapsed() > (p.known.elapsed() < 20000 ? 0 : kSilentMs)) {
                ++*open;
                p.rootAge.start();
                ask(n, true, oneDone);
            }
        }
        oneDone(); // the 1 it started with
    });
}

void MprisClient::ask(const QString &service, bool root, const std::function<void()> &done)
{
    const QString iface = QLatin1String(root ? kRootIface : kPlayerIface);
    static const QStringList rootNames = {QStringLiteral("DesktopEntry"), QStringLiteral("Identity"), QStringLiteral("CanQuit"),
                                          QStringLiteral("HasTrackList"), QStringLiteral("SupportedUriSchemes")};
    static const QStringList playNames = {QStringLiteral("PlaybackStatus"), QStringLiteral("Metadata"), QStringLiteral("Position")};
    const QStringList names = root ? rootNames : playNames;
    const bool single = m_players.value(service).single;
    QVector<QDBusMessage> questions;
    if (single)
        for (const QString &n : names) questions << DBusAsync::get(service, QLatin1String(kPath), iface, n);
    else
        questions << DBusAsync::getAll(service, QLatin1String(kPath), iface);
    DBusAsync::callAll(QDBusConnection::sessionBus(), questions, kAnswerMs, this,
                       [this, service, root, names, single, done](const QVector<QDBusMessage> &r) {
        const auto it = m_players.find(service);
        if (it == m_players.end()) {
            done();
            return;
        }
        if (DBusAsync::timedOut(r.first())) {
            if (!it->silent.isValid())
                emit log(QStringLiteral("Musik: Player %1 antwortet nicht").arg(service.section(QLatin1Char('.'), 3, 3)));
            it->silent.start();
            done();
            return;
        }
        it->silent.invalidate();
        if (!single && !DBusAsync::ok(r.first())) { // some players only know Get
            it->single = true;
            ask(service, root, done);
            return;
        }
        QVariantMap now;
        if (single) {
            for (int i = 0; i < names.size(); ++i)
                if (DBusAsync::ok(r[i])) now.insert(names[i], DBusAsync::value(r[i]));
        } else {
            now = DBusAsync::toMap(DBusAsync::first(r.first()));
        }
        const QString md = QStringLiteral("Metadata");
        if (now.contains(md)) now.insert(md, DBusAsync::toMap(now.value(md)));
        (root ? it->root : it->play) = now;
        done();
    });
}

void MprisClient::evaluate()
{
    const QStringList players = m_names;

    // Prefer the app just started from the car (for 30 s, or while it plays
    // or nothing else does); else the one that is playing; else keep the
    // current one; else the first.
    QString chosen, playingOne, preferredOne;
    for (const QString &p : players) {
        if (m_desktopOf.value(p).isEmpty()) m_desktopOf.insert(p, prop(p, kRootIface, "DesktopEntry").toString());
        const bool playing = prop(p, kPlayerIface, "PlaybackStatus").toString() == QLatin1String("Playing");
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
        m_identity = chosen.isEmpty() ? QString() : prop(chosen, kRootIface, "Identity").toString();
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

    const QVariantMap md = prop(m_service, kPlayerIface, "Metadata").toMap();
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
    const QString status = prop(m_service, kPlayerIface, "PlaybackStatus").toString();
    const bool playing = status == QLatin1String("Playing");
    // Episode/album over: Playing -> Stopped (same player)
    if (m_lastStatus == QLatin1String("Playing") && status == QLatin1String("Stopped") && m_lastStatusService == m_service)
        emit finished();
    m_lastStatus = status;
    m_lastStatusService = m_service;
    const QVariant rawPosV = prop(m_service, kPlayerIface, "Position");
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
    const QDBusMessage m = QDBusMessage::createMethodCall(m_service, QLatin1String(kPath), QLatin1String(kPlayerIface), method);
    const QString name = playerName();
    DBusAsync::call(QDBusConnection::sessionBus(), m, kAnswerMs, this, [this, method, name](const QDBusMessage &r) {
        emit log(QStringLiteral("Musik: %1 -> %2%3").arg(method, name)
                     .arg(DBusAsync::ok(r) ? QString() : QStringLiteral(" (Fehler: %1)").arg(r.errorMessage())));
        QTimer::singleShot(150, this, &MprisClient::poll);
    });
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
    const QString name = playerName();
    DBusAsync::call(QDBusConnection::sessionBus(), m, kAnswerMs, this, [this, offsetMs, name](const QDBusMessage &r) {
        if (!DBusAsync::ok(r))
            emit log(QStringLiteral("Musik: Spulen %1 s -> %2 (Fehler: %3)").arg(offsetMs / 1000).arg(name, r.errorMessage()));
        QTimer::singleShot(150, this, &MprisClient::poll);
    });
    // Show the new position right away (the next poll corrects it).
    m_positionMs = qBound<qint64>(0, m_positionMs + offsetMs, m_lengthMs > 0 ? m_lengthMs : m_positionMs + offsetMs);
    m_ownBaseMs = qMax<qint64>(0, m_ownBaseMs + offsetMs);
    emit changed();
}

void MprisClient::seekToFraction(double fraction)
{
    if (m_service.isEmpty() || m_lengthMs <= 0) return;
    const qint64 target = static_cast<qint64>(qBound(0.0, fraction, 1.0) * m_lengthMs);
    emit log(QStringLiteral("Musik: Spulen auf %1:%2 -> %3")
                 .arg(target / 60000).arg((target / 1000) % 60, 2, 10, QLatin1Char('0')).arg(playerName()));
    const QString service = m_service;
    // No track id (or refused): relative seek from the current position.
    const auto relative = [this, service, target]() {
        DBusAsync::call(QDBusConnection::sessionBus(), DBusAsync::get(service, QLatin1String(kPath), QLatin1String(kPlayerIface), QStringLiteral("Position")),
                        kAnswerMs, this, [this, service, target](const QDBusMessage &r) {
            if (service != m_service || !DBusAsync::ok(r)) return;
            const qint64 now = DBusAsync::value(r).toLongLong() / 1000;
            m_positionMs = now;
            seek(target - now);
        });
    };
    if (!m_trackId.startsWith(QLatin1Char('/'))) {
        relative();
        return;
    }
    QDBusMessage m = QDBusMessage::createMethodCall(m_service, QLatin1String(kPath), QLatin1String(kPlayerIface), QStringLiteral("SetPosition"));
    m << QVariant::fromValue(QDBusObjectPath(m_trackId)) << static_cast<qlonglong>(target * 1000);
    DBusAsync::call(QDBusConnection::sessionBus(), m, kAnswerMs, this, [this, service, target, relative](const QDBusMessage &r) {
        if (service != m_service) return; // another player is shown by now
        if (DBusAsync::ok(r)) {
            m_positionMs = target;
            emit changed();
            QTimer::singleShot(150, this, &MprisClient::poll);
            return;
        }
        emit log(QStringLiteral("Musik: SetPosition geht nicht (%1), versuche Seek").arg(r.errorMessage()));
        if (!DBusAsync::timedOut(r)) relative();
    });
}

void MprisClient::setPreferred(const QString &desktopId)
{
    m_preferred = desktopId;
    m_showingPreferred = false;
    m_preferredSince.start();
    QTimer::singleShot(1500, this, &MprisClient::poll);
}

void MprisClient::browse(const std::function<void(const QVector<Entry> &, const QString &)> &done)
{
    if (m_service.isEmpty()) {
        done(QVector<Entry>(), QStringLiteral("kein Player"));
        return;
    }
    const QString service = m_service, name = playerName();
    // Playlists: GetPlaylists(u index, u max, s order, b reverse) -> a(oss)
    QDBusMessage lists = QDBusMessage::createMethodCall(service, QLatin1String(kPath), QStringLiteral("org.mpris.MediaPlayer2.Playlists"),
                                                        QStringLiteral("GetPlaylists"));
    lists << 0u << 200u << QStringLiteral("Alphabetical") << false;
    QVector<QDBusMessage> questions{lists};
    // TrackList: Tracks (ao) + GetTracksMetadata(ao) -> aa{sv}
    const QString trackIface = QStringLiteral("org.mpris.MediaPlayer2.TrackList");
    if (prop(service, kRootIface, "HasTrackList").toBool())
        questions << DBusAsync::get(service, QLatin1String(kPath), trackIface, QStringLiteral("Tracks"));
    DBusAsync::callAll(QDBusConnection::sessionBus(), questions, kAnswerMs, this,
                       [this, service, name, trackIface, done](const QVector<QDBusMessage> &r) {
        QVector<Entry> out;
        if (DBusAsync::first(r[0]).canConvert<QDBusArgument>()) {
            const QDBusArgument arg = DBusAsync::first(r[0]).value<QDBusArgument>();
            arg.beginArray();
            while (!arg.atEnd()) {
                QDBusObjectPath id;
                QString title, icon;
                arg.beginStructure();
                arg >> id >> title >> icon;
                arg.endStructure();
                out.append({id.path(), title, QString(), true});
            }
            arg.endArray();
        }
        QList<QDBusObjectPath> ids;
        const QVariant v = r.size() > 1 ? DBusAsync::value(r[1]) : QVariant();
        if (v.canConvert<QDBusArgument>()) v.value<QDBusArgument>() >> ids;
        const auto finish = [name, done](const QVector<Entry> &all, int playlists) {
            done(all, QStringLiteral("%1: %2 Playlists, %3 Titel in der Liste").arg(name).arg(playlists).arg(all.size() - playlists));
        };
        if (ids.isEmpty()) {
            finish(out, out.size());
            return;
        }
        QDBusMessage m = QDBusMessage::createMethodCall(service, QLatin1String(kPath), trackIface, QStringLiteral("GetTracksMetadata"));
        m << QVariant::fromValue(ids.mid(0, 200));
        DBusAsync::call(QDBusConnection::sessionBus(), m, kAnswerMs, this, [out, finish](const QDBusMessage &r) {
            QVector<Entry> all = out;
            if (DBusAsync::first(r).canConvert<QDBusArgument>()) {
                const QDBusArgument arg = DBusAsync::first(r).value<QDBusArgument>();
                arg.beginArray();
                while (!arg.atEnd()) {
                    QVariantMap md;
                    arg >> md;
                    const QVariant tid = md.value(QStringLiteral("mpris:trackid"));
                    const QString id = tid.canConvert<QDBusObjectPath>() ? tid.value<QDBusObjectPath>().path() : tid.toString();
                    all.append({id, md.value(QStringLiteral("xesam:title")).toString(),
                                joinList(md.value(QStringLiteral("xesam:artist"))), false});
                }
                arg.endArray();
            }
            finish(all, out.size());
        });
    });
}

void MprisClient::activate(const Entry &e)
{
    QDBusMessage m = e.playlist
        ? QDBusMessage::createMethodCall(m_service, QLatin1String(kPath), QStringLiteral("org.mpris.MediaPlayer2.Playlists"),
                                         QStringLiteral("ActivatePlaylist"))
        : QDBusMessage::createMethodCall(m_service, QLatin1String(kPath), QStringLiteral("org.mpris.MediaPlayer2.TrackList"),
                                         QStringLiteral("GoTo"));
    m << QVariant::fromValue(QDBusObjectPath(e.id));
    const bool playlist = e.playlist;
    DBusAsync::call(QDBusConnection::sessionBus(), m, kAnswerMs, this, [this, playlist](const QDBusMessage &r) {
        emit log(DBusAsync::ok(r) ? QStringLiteral("Musik: %1 gewählt").arg(playlist ? QStringLiteral("Playlist") : QStringLiteral("Titel"))
                                  : QStringLiteral("Musik: Auswahl fehlgeschlagen (%1)").arg(r.errorMessage()));
        QTimer::singleShot(300, this, &MprisClient::poll);
    });
}

QString MprisClient::serviceFor(const QString &app) const
{
    const QString shortName = QString(app).remove(QStringLiteral("harbour-"));
    for (const QString &n : m_names) {
        if (n.contains(shortName, Qt::CaseInsensitive)) return n;
        if (prop(n, kRootIface, "DesktopEntry").toString() == app) return n;
    }
    return QString();
}

bool MprisClient::supportsScheme(const QString &service, const QString &scheme) const
{
    return prop(service, kRootIface, "SupportedUriSchemes").toStringList().contains(scheme, Qt::CaseInsensitive);
}

void MprisClient::openUri(const QString &service, const QString &uri)
{
    QDBusMessage m = QDBusMessage::createMethodCall(service, QLatin1String(kPath), QLatin1String(kPlayerIface), QStringLiteral("OpenUri"));
    m << uri;
    const QString what = uri.section(QLatin1Char('?'), 0, 0); // the log gets no search terms
    DBusAsync::call(QDBusConnection::sessionBus(), m, 5000, this, [this, service, what](const QDBusMessage &r) {
        emit log(DBusAsync::ok(r) ? QStringLiteral("Musik: an %1 geschickt: %2").arg(service.section(QLatin1Char('.'), 3, 3), what)
                                  : QStringLiteral("Musik: OpenUri fehlgeschlagen (%1)").arg(r.errorMessage()));
        if (DBusAsync::ok(r)) setPreferred(m_desktopOf.value(service));
        QTimer::singleShot(500, this, &MprisClient::poll);
    });
}

void MprisClient::quitIdle(qint64 idleMs)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_lastActive.begin(); it != m_lastActive.end(); ++it) {
        if (now - it.value() < idleMs) continue;
        it.value() = now; // do not repeat right away
        quit(it.key(), QStringLiteral(" (%1 min Pause)").arg(idleMs / 60000));
    }
}

void MprisClient::quitCurrent()
{
    if (!m_service.isEmpty()) quit(m_service, QString());
}

void MprisClient::quit(const QString &service, const QString &why)
{
    const QString identity = prop(service, kRootIface, "Identity").toString();
    const QString name = identity.isEmpty() ? service : identity;
    const auto ended = [this, name, why](const QString &how) {
        emit log(QStringLiteral("Musik: %1 %2%3").arg(name, how, why));
        QTimer::singleShot(500, this, &MprisClient::poll);
    };
    // No Quit: end the process that owns the bus name (same user only).
    const auto stop = [this, service, ended](bool asked) {
        QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                                                        QStringLiteral("org.freedesktop.DBus"), QStringLiteral("GetConnectionUnixProcessID"));
        m << service;
        DBusAsync::call(QDBusConnection::sessionBus(), m, kAnswerMs, this, [ended, asked](const QDBusMessage &r) {
            const uint pid = DBusAsync::first(r).toUInt();
            if (pid > 1 && ::kill(static_cast<pid_t>(pid), SIGTERM) == 0) ended(QStringLiteral("gestoppt"));
            else if (asked && !DBusAsync::ok(r)) ended(QStringLiteral("beendet")); // gone before it could answer
            else ended(QStringLiteral("ließ sich nicht beenden"));
        });
    };
    if (!prop(service, kRootIface, "CanQuit").toBool()) {
        stop(false);
        return;
    }
    const QDBusMessage m = QDBusMessage::createMethodCall(service, QLatin1String(kPath), QLatin1String(kRootIface), QStringLiteral("Quit"));
    DBusAsync::call(QDBusConnection::sessionBus(), m, kAnswerMs, this, [ended, stop](const QDBusMessage &r) {
        if (DBusAsync::ok(r)) ended(QStringLiteral("beendet"));
        else stop(true);
    });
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
