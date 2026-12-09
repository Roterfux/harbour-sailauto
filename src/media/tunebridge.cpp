#include "tunebridge.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegExp>
#include <QSet>

namespace {
QJsonDocument readJson(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QJsonDocument();
    return QJsonDocument::fromJson(f.readAll());
}

QString dataBase()
{
    const QString x = QString::fromLocal8Bit(qgetenv("XDG_DATA_HOME"));
    return x.isEmpty() ? QDir::homePath() + QStringLiteral("/.local/share") : x;
}
QString cacheBase()
{
    const QString x = QString::fromLocal8Bit(qgetenv("XDG_CACHE_HOME"));
    return x.isEmpty() ? QDir::homePath() + QStringLiteral("/.cache") : x;
}
} // namespace

TuneBridgeSource::TuneBridgeSource(QObject *parent)
    : QObject(parent),
      m_data(dataBase() + QStringLiteral("/harbour-tunebridge")),
      m_cache(cacheBase() + QStringLiteral("/harbour-tunebridge/audio"))
{
}

bool TuneBridgeSource::installed()
{
    return QFileInfo(dataBase() + QStringLiteral("/harbour-tunebridge")).isDir();
}

TuneBridgeSource::Track TuneBridgeSource::toTrack(const QJsonObject &o)
{
    Track t;
    t.id = o.value(QStringLiteral("id")).toString();
    t.title = o.value(QStringLiteral("title")).toString();
    t.artists = o.value(QStringLiteral("artists")).toString();
    t.album = o.value(QStringLiteral("album")).toString();
    t.cover = o.value(QStringLiteral("cover")).toString();
    t.videoId = o.value(QStringLiteral("videoId")).toString();
    t.seconds = int(o.value(QStringLiteral("ms")).toDouble() / 1000);
    return t;
}

QVector<TuneBridgeSource::Track> TuneBridgeSource::readTracks(const QString &file) const
{
    QVector<Track> out;
    for (const QJsonValue &v : readJson(m_data + QLatin1Char('/') + file).array())
        if (v.isObject()) out.append(toTrack(v.toObject()));
    return out;
}

QString TuneBridgeSource::videoIdOf(const Track &t) const
{
    if (!t.videoId.isEmpty()) return t.videoId;
    if (t.id.startsWith(QLatin1String("yt:"))) return t.id.mid(3);
    // Spotify song: the YouTube match TuneBridge found for it
    const QFileInfo mi(m_data + QStringLiteral("/matches.json"));
    const qint64 stamp = mi.exists() ? mi.lastModified().toMSecsSinceEpoch() : 0;
    if (stamp != m_matchesStamp) {
        m_matches = readJson(mi.filePath()).object();
        m_matchesStamp = stamp;
    }
    return m_matches.value(t.id).toObject().value(QStringLiteral("videoId")).toString();
}

QString TuneBridgeSource::savedFile(const QString &videoId) const
{
    if (videoId.isEmpty()) return QString();
    const QString f = m_cache + QLatin1Char('/') + videoId + QStringLiteral(".m4a");
    return QFile::exists(f) ? f : QString();
}

QVector<TuneBridgeSource::Track> TuneBridgeSource::allKnown() const
{
    QVector<Track> all = readTracks(QStringLiteral("favourites.json")) + readTracks(QStringLiteral("history.json"));
    const QStringList lists = QDir(m_data).entryList(QStringList() << QStringLiteral("list-*.json"), QDir::Files, QDir::Time);
    for (const QString &f : lists) all += readTracks(f);
    QVector<Track> out;
    QSet<QString> seen;
    for (const Track &t : all)
        if (!t.id.isEmpty() && !seen.contains(t.id)) {
            seen.insert(t.id);
            out.append(t);
        }
    return out;
}

QVector<TuneBridgeSource::Entry> TuneBridgeSource::lists() const
{
    QVector<Entry> out;
    int saved = 0;
    for (const Track &t : allKnown())
        if (!savedFile(videoIdOf(t)).isEmpty()) ++saved;
    if (saved) out.append({QStringLiteral("saved"), QString(), QStringLiteral("Auf dem Telefon"),
                           QStringLiteral("%1 Songs, ohne Internet").arg(saved), saved});
    const int favs = readTracks(QStringLiteral("favourites.json")).size();
    if (favs) out.append({QStringLiteral("favs"), QString(), QStringLiteral("Favoriten"), QStringLiteral("%1 Songs").arg(favs), favs});
    const int recent = readTracks(QStringLiteral("history.json")).size();
    if (recent) out.append({QStringLiteral("recent"), QString(), QStringLiteral("Zuletzt gehört"), QStringLiteral("%1 Songs").arg(recent), recent});
    const QJsonObject lib = readJson(m_data + QStringLiteral("/library.json")).object();
    const int liked = lib.value(QStringLiteral("liked")).toInt();
    if (liked) out.append({QStringLiteral("liked"), QStringLiteral("liked"), QStringLiteral("Lieblingssongs"),
                           QStringLiteral("%1 Songs (Spotify)").arg(liked), liked});
    QJsonArray entries = lib.value(QStringLiteral("lists")).toArray();
    for (const QJsonValue &v : readJson(m_data + QStringLiteral("/links.json")).array()) entries.append(v);
    for (const QJsonValue &v : entries) {
        const QJsonObject o = v.toObject();
        Entry e;
        e.kind = o.value(QStringLiteral("kind")).toString();
        e.id = o.value(QStringLiteral("id")).toString();
        e.name = o.value(QStringLiteral("name")).toString();
        e.count = o.value(QStringLiteral("count")).toInt();
        QString sub = o.value(QStringLiteral("sub")).toString();
        if (sub.isEmpty()) sub = e.kind == QLatin1String("album") ? QStringLiteral("Album") : QStringLiteral("Playlist");
        if (e.count > 0) sub += QStringLiteral(" · %1 Songs").arg(e.count);
        e.sub = sub;
        if (!e.id.isEmpty() && !e.name.isEmpty()) out.append(e);
    }
    return out;
}

QVector<TuneBridgeSource::Track> TuneBridgeSource::tracks(const QString &kind, const QString &id, QString *note) const
{
    QVector<Track> out;
    if (kind == QLatin1String("favs")) out = readTracks(QStringLiteral("favourites.json"));
    else if (kind == QLatin1String("recent")) out = readTracks(QStringLiteral("history.json"));
    else if (kind == QLatin1String("saved")) {
        for (const Track &t : allKnown())
            if (!savedFile(videoIdOf(t)).isEmpty()) out.append(t);
    } else {
        // the copy TuneBridge keeps of a list it has opened
        QString safe = id;
        safe.remove(QRegExp(QStringLiteral("[^A-Za-z0-9_]")));
        out = readTracks(QStringLiteral("list-%1-%2.json").arg(kind, safe));
        if (out.isEmpty()) {
            const QStringList any = QDir(m_data).entryList(QStringList() << QStringLiteral("list-%1-*.json").arg(kind), QDir::Files);
            if (kind == QLatin1String("liked") && !any.isEmpty()) out = readTracks(any.first());
        }
        if (out.isEmpty() && note) *note = QStringLiteral("Liste einmal in TuneBridge öffnen, dann ist sie hier");
    }
    return out;
}

bool TuneBridgeSource::readCarSearch(const QString &query, qint64 notBeforeMs, QVector<Track> *tracks) const
{
    const QFileInfo fi(m_data + QStringLiteral("/car-search.json"));
    if (!fi.exists() || fi.lastModified().toMSecsSinceEpoch() < notBeforeMs) return false;
    const QJsonObject o = readJson(fi.filePath()).object();
    if (o.value(QStringLiteral("query")).toString() != query) return false;
    tracks->clear();
    for (const QJsonValue &v : o.value(QStringLiteral("tracks")).toArray())
        if (v.isObject()) tracks->append(toTrack(v.toObject()));
    return true;
}
