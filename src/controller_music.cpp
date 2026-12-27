// Controller: player, lists for the car (folders, podcasts, radio, TuneBridge)
#include "controller.h"

#include "net/services.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QList>
#include <QLocale>
#include <QRegExp>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTimer>
#include <QUrl>
#include <QVector>

void Controller::onMediaCommand(const QString &cmd)
{
    if (cmd == QLatin1String("playpause")) m_mpris.playPause();
    else if (cmd == QLatin1String("next")) m_mpris.next();
    else if (cmd == QLatin1String("previous")) m_mpris.previous();
}

void Controller::startSeeking(int dir)
{
    m_seekDir = dir;
    m_seekSteps = 0;
    appendLog(dir > 0 ? QStringLiteral("Musik: spule vor") : QStringLiteral("Musik: spule zurück"));
    m_mpris.seek(dir * 10000);
    m_seekTimer.start();
}

void Controller::pushNowPlaying()
{
    qint64 len = m_mpris.lengthMs();
    bool estimated = false;
    // Sailcast gives no length: take the episode's duration from its feed
    if (len <= 0 && linkOn("sailcast") && m_mpris.hasPlayer() && m_mpris.playerName().contains(QStringLiteral("sailcast"), Qt::CaseInsensitive)
        && !m_mpris.title().isEmpty()) {
        len = podcastLengthMs(m_mpris.title());
        estimated = len > 0;
    }
    m_screen.setLengthEstimated(estimated);
    m_screen.setNowPlaying(m_mpris.hasPlayer(), m_mpris.playerName(), m_mpris.title(), m_mpris.artist(), m_mpris.album(),
                           m_mpris.art(), m_mpris.playing(), m_mpris.positionMs(), len);
}

qint64 Controller::podcastLengthMs(const QString &title)
{
    if (title == m_pcLenTitle) return m_pcLenMs;
    const QVector<Podcast> &pcs = m_appSources.podcasts();
    int eps = 0;
    for (const Podcast &pc : pcs) eps += pc.episodes.size();
    if (pcs.isEmpty() || eps == 0) {
        // feeds not read yet, or read without episodes (no network then): quietly, at most every 2 min
        if (!m_pcLookupAsked || !m_pcRetryClock.isValid() || m_pcRetryClock.elapsed() > 120000) {
            m_pcLookupAsked = true;
            m_pcLookupOnly = true;
            m_pcRetryClock.start();
            m_appSources.loadPodcasts();
        }
        return 0;
    }
    auto norm = [](const QString &t) { return t.simplified().toLower(); };
    const QString want = norm(title);
    int best = 0;
    for (const Podcast &pc : pcs)
        for (const Episode &e : pc.episodes) {
            if (e.seconds <= 0) continue;
            const QString have = norm(e.title);
            if (have == want) { best = e.seconds; break; }
            // players sometimes add or drop a prefix (show name, "#123:")
            if (!best && qMin(have.size(), want.size()) >= 10 && (have.contains(want) || want.contains(have))) best = e.seconds;
        }
    m_pcLenTitle = title;
    m_pcLenMs = qint64(best) * 1000;
    if (best)
        appendLog(QStringLiteral("Podcast: Länge aus dem Feed %1:%2 (geschätzt)").arg(best / 60).arg(best % 60, 2, 10, QLatin1Char('0')));
    return m_pcLenMs;
}

void Controller::showItems(const QVector<BrowseItem> &items, bool push)
{
    m_rootShown = false; // showBrowseRoot() sets it again
    if (push && !m_items.isEmpty()) m_itemStack.append(m_items);
    m_items = items;
    QVector<CarScreen::ListItem> list;
    static const QHash<QString, QString> icons = {
        {QStringLiteral("station"), QStringLiteral("radio")}, {QStringLiteral("favs"), QStringLiteral("star")},
        {QStringLiteral("top"), QStringLiteral("radio")}, {QStringLiteral("sailwave"), QStringLiteral("radio")},
        {QStringLiteral("rsearch"), QStringLiteral("search")}, {QStringLiteral("folder"), QStringLiteral("folder")},
        {QStringLiteral("file"), QStringLiteral("note")}, {QStringLiteral("sailcast"), QStringLiteral("podcast")},
        {QStringLiteral("podcast"), QStringLiteral("podcast")}, {QStringLiteral("episode"), QStringLiteral("podcast")},
        {QStringLiteral("switchapp"), QStringLiteral("apps")}, {QStringLiteral("quitapp"), QStringLiteral("close")},
        {QStringLiteral("fav"), QStringLiteral("star")}, {QStringLiteral("mprislists"), QStringLiteral("playlist")},
        {QStringLiteral("mprisitem"), QStringLiteral("playlist")}, {QStringLiteral("tblists"), QStringLiteral("playlist")},
        {QStringLiteral("tblist"), QStringLiteral("playlist")}, {QStringLiteral("tbsearch"), QStringLiteral("search")},
        {QStringLiteral("tbtrack"), QStringLiteral("note")}, {QStringLiteral("tbplayall"), QStringLiteral("play")},
        {QStringLiteral("tbload"), QStringLiteral("download")}, {QStringLiteral("pcnew"), QStringLiteral("star")},
        {QStringLiteral("pcnewep"), QStringLiteral("podcast")}, {QStringLiteral("pcskip"), QStringLiteral("next")},
        {QStringLiteral("stationlist"), QStringLiteral("radio")}};
    for (const BrowseItem &b : items) {
        CarScreen::ListItem li;
        li.title = b.title;
        li.sub = b.sub;
        li.playlist = false;
        li.icon = icons.value(b.kind);
        if (b.kind == QLatin1String("switchapp") || b.kind == QLatin1String("quitapp")) {
            li.tile = true; // small icon in the app strip
            const AppEntry *a = b.kind == QLatin1String("switchapp") ? m_apps.find(b.value) : nullptr;
            if (a && !a->iconPath.isEmpty()) li.image.load(a->iconPath);
        }
        list.append(li);
    }
    m_screen.setMusicList(list);
}

void Controller::withTuneBridge(std::function<void(const QString &svc)> fn)
{
    const QString svc = tuneBridgeControl();
    if (!svc.isEmpty()) {
        fn(svc);
        return;
    }
    if (!m_mpris.serviceFor(QStringLiteral("harbour-tunebridge")).isEmpty()) {
        tuneBridgeMissing(QStringLiteral("läuft ohne Auto-Erweiterung"));
        return;
    }
    // Not running: start it and wait for its car interface (up to 15 s)
    QString err;
    if (m_apps.launch(QStringLiteral("harbour-tunebridge"), &err) == AppCatalog::Failed) {
        appendLog(QStringLiteral("TuneBridge: Start nicht möglich (%1)").arg(err));
        m_screen.showNotification(QStringLiteral("TuneBridge"), QStringLiteral("Startet nicht"), err, QStringLiteral("none"));
        return;
    }
    appendLog(QStringLiteral("TuneBridge: gestartet"));
    showItems({{QStringLiteral("none"), QString(), QStringLiteral("TuneBridge startet …"), QString()}}, true);
    m_tbPending = fn;
    m_tbSeenAt = 0;
    m_tbStartClock.start();
    if (!m_tbStartPoll) {
        m_tbStartPoll = new QTimer(this);
        m_tbStartPoll->setInterval(500);
        connect(m_tbStartPoll, &QTimer::timeout, this, [this]() {
            const QString s = tuneBridgeControl();
            // its player is there but without "tunebridge" scheme: no car extension, stop waiting
            if (s.isEmpty() && !m_tbSeenAt && !m_mpris.serviceFor(QStringLiteral("harbour-tunebridge")).isEmpty())
                m_tbSeenAt = m_tbStartClock.elapsed();
            const bool noExt = m_tbSeenAt && m_tbStartClock.elapsed() - m_tbSeenAt > 4000;
            if (s.isEmpty() && !noExt && m_tbStartClock.elapsed() <= 15000) return;
            m_tbStartPoll->stop();
            if (!m_items.isEmpty()) m_items.clear(); // replace "TuneBridge startet"
            if (!m_itemStack.isEmpty()) m_items = m_itemStack.takeLast();
            const std::function<void(const QString &)> fn = m_tbPending;
            m_tbPending = nullptr;
            if (!s.isEmpty() && fn) {
                QTimer::singleShot(1500, this, [fn, s]() { fn(s); }); // let it settle
            } else if (s.isEmpty()) {
                showItems(m_items, false);
                tuneBridgeMissing(noExt ? QStringLiteral("läuft ohne Auto-Erweiterung") : QStringLiteral("meldet sich nicht"));
            }
        });
    }
    m_tbStartPoll->start();
}

void Controller::tuneBridgeMissing(const QString &why)
{
    appendLog(QStringLiteral("TuneBridge: %1 (kein \"tunebridge\" in SupportedUriSchemes) – Abspielen und Suche gehen erst mit "
                             "TuneBridge-Version mit Auto-Erweiterung (docs/tunebridge-carlink.md)").arg(why));
    m_screen.showNotification(QStringLiteral("TuneBridge"), QStringLiteral("Update nötig"),
                              QStringLiteral("TuneBridge %1. Abspielen und Suche aus dem Auto brauchen die Auto-Erweiterung.").arg(why),
                              QStringLiteral("none"));
}

void Controller::tuneBridgeSearch(const QString &t)
{
    withTuneBridge([this, t](const QString &svc) { tuneBridgeOnlineSearch(svc, t); });
}

void Controller::tuneBridgeOnlineSearch(const QString &svc, const QString &t)
{
    // TuneBridge searches online itself and writes the result for us
    m_tbSearchQuery = t;
    m_tbSearchSince = QDateTime::currentMSecsSinceEpoch() - 1000;
    m_mpris.openUri(svc, QStringLiteral("tunebridge:search?q=") + QString::fromUtf8(QUrl::toPercentEncoding(t)));
    showItems({{QStringLiteral("none"), QString(), QStringLiteral("TuneBridge sucht"), t}}, true);
    if (!m_tbSearchPoll) {
        m_tbSearchPoll = new QTimer(this);
        m_tbSearchPoll->setInterval(500);
        connect(m_tbSearchPoll, &QTimer::timeout, this, [this]() {
            QVector<TuneBridgeSource::Track> res;
            const bool late = QDateTime::currentMSecsSinceEpoch() - m_tbSearchSince > 20000;
            if (!m_tb.readCarSearch(m_tbSearchQuery, m_tbSearchSince, &res) && !late) return;
            m_tbSearchPoll->stop();
            if (!m_items.isEmpty()) m_items.clear(); // replace "TuneBridge sucht"
            if (!m_itemStack.isEmpty()) m_items = m_itemStack.takeLast();
            m_tbUriBase = QStringLiteral("tunebridge:play?source=search");
            // the log never gets the search words (it may be shared)
            if (late && res.isEmpty()) appendLog(QStringLiteral("TuneBridge: Suche ohne Antwort (20 s)"));
            else appendLog(QStringLiteral("TuneBridge: Suche: %1 Songs").arg(res.size()));
            showTuneBridgeSongs(res, QStringLiteral("Suche: ") + m_tbSearchQuery,
                                late ? QStringLiteral("TuneBridge hat nicht geantwortet") : QStringLiteral("Nichts gefunden"));
        });
    }
    m_tbSearchPoll->start();
}

QString Controller::tuneBridgeControl() const
{
    const QString svc = m_mpris.serviceFor(QStringLiteral("harbour-tunebridge"));
    return m_mpris.supportsScheme(svc, QStringLiteral("tunebridge")) ? svc : QString();
}

void Controller::showTuneBridgeSongs(const QVector<TuneBridgeSource::Track> &tracks, const QString &name, const QString &note)
{
    // List for the car; TuneBridge plays by position, so keep all songs in order
    m_tbQueue.clear();
    for (const TuneBridgeSource::Track &t : tracks) {
        QueueItem q;
        q.uri = QStringLiteral("tunebridge:");
        q.title = t.title;
        q.artist = t.artists;
        q.seconds = t.seconds;
        m_tbQueue.append(q);
    }
    m_tbListName = name;
    QVector<BrowseItem> items;
    if (!m_tbQueue.isEmpty() || !m_tbUriBase.startsWith(QLatin1String("tunebridge:play?source=search")))
        items.append({QStringLiteral("tbplayall"), QString(), QStringLiteral("Abspielen"),
                      m_tbQueue.isEmpty() ? QStringLiteral("in TuneBridge") : QStringLiteral("%1 Songs, in TuneBridge").arg(m_tbQueue.size())});
    for (int k = 0; k < m_tbQueue.size(); ++k) {
        const QueueItem &q = m_tbQueue[k];
        QString sub = q.artist;
        if (q.seconds > 0) sub += QStringLiteral(" · %1:%2").arg(q.seconds / 60).arg(q.seconds % 60, 2, 10, QLatin1Char('0'));
        items.append({QStringLiteral("tbtrack"), QString::number(k), q.title, sub});
    }
    if (m_tbQueue.isEmpty() && !note.isEmpty()) items.append({QStringLiteral("none"), QString(), note, QString()});
    showItems(items, true);
}

void Controller::tuneBridgeFetch(const QString &svc, const QString &kind, const QString &id, const QString &title)
{
    // TuneBridge loads the list (without playing) and keeps its copy; the
    // songs show as soon as the copy is there. "Abspielen" works anyway.
    m_mpris.openUri(svc, QStringLiteral("tunebridge:fetch?kind=%1&id=%2").arg(QString::fromUtf8(QUrl::toPercentEncoding(kind)),
                                                                             QString::fromUtf8(QUrl::toPercentEncoding(id))));
    m_tbWaitKind = kind;
    m_tbWaitId = id;
    m_tbWaitName = title;
    m_tbWaitSince = QDateTime::currentMSecsSinceEpoch();
    m_tbLoadOffered = false;
    showTuneBridgeSongs({}, title, QString());
    m_items.append({QStringLiteral("none"), QString(), QStringLiteral("TuneBridge lädt die Liste"), QStringLiteral("Songs erscheinen gleich")});
    showItems(m_items, false);
    if (!m_tbListPoll) {
        m_tbListPoll = new QTimer(this);
        m_tbListPoll->setInterval(700);
        connect(m_tbListPoll, &QTimer::timeout, this, [this]() {
            const bool late = QDateTime::currentMSecsSinceEpoch() - m_tbWaitSince > 25000;
            // only while that list is still on the car screen
            const QString base = QStringLiteral("tunebridge:list?kind=%1&id=%2").arg(QString::fromUtf8(QUrl::toPercentEncoding(m_tbWaitKind)),
                                                                                     QString::fromUtf8(QUrl::toPercentEncoding(m_tbWaitId)));
            if (late || m_tbUriBase != base || m_screen.currentPage() != 2) { m_tbListPoll->stop(); return; }
            const QVector<TuneBridgeSource::Track> got = m_tb.tracks(m_tbWaitKind, m_tbWaitId);
            if (got.isEmpty()) {
                // TuneBridge without "fetch": offer to load it by playing (it keeps a copy then)
                if (!m_tbLoadOffered && QDateTime::currentMSecsSinceEpoch() - m_tbWaitSince > 4000) {
                    m_tbLoadOffered = true;
                    appendLog(QStringLiteral("TuneBridge: lädt Listen nicht im Hintergrund (tunebridge:fetch fehlt)"));
                    QVector<BrowseItem> items = m_items;
                    if (!items.isEmpty() && items.last().kind == QLatin1String("none")) items.removeLast();
                    items.append({QStringLiteral("tbload"), QString(), QStringLiteral("Liste laden"),
                                  QStringLiteral("spielt den ersten Song, dann erscheinen alle")});
                    showItems(items, false);
                }
                return;
            }
            m_tbListPoll->stop();
            if (!m_itemStack.isEmpty()) m_items = m_itemStack.takeLast(); // replace the waiting list
            showTuneBridgeSongs(got, m_tbWaitName, QString());
            appendLog(QStringLiteral("TuneBridge: Liste geladen (%1 Songs)").arg(got.size()));
        });
    }
    m_tbListPoll->start();
}

void Controller::showBrowseRoot(bool askPlayer)
{
    m_itemStack.clear();
    m_items.clear();
    QVector<BrowseItem> root;
    if (m_own.playingRadio() && m_mpris.playerName().contains(QStringLiteral("SailAuto")))
        root.append({QStringLiteral("fav"), QString(),
                     m_own.isFavorite(m_own.currentStationUrl()) ? QStringLiteral("★ Sender aus Favoriten") : QStringLiteral("★ Sender merken"),
                     QString()});
    if (m_own.playingRadio() && m_own.stationCount() > 1 && m_mpris.playerName().contains(QStringLiteral("SailAuto")))
        root.append({QStringLiteral("stationlist"), QString(), QStringLiteral("Sender wechseln"),
                     QStringLiteral("%1 · %2 Sender").arg(m_own.stationSource()).arg(m_own.stationCount())});
    if (m_own.playingEpisode() && m_mpris.playerName().contains(QStringLiteral("SailAuto")))
        root.append({QStringLiteral("pcskip"), QString(), QStringLiteral("Folge als gehört markieren"), QStringLiteral("weiter mit der nächsten")});
    // Switch app: end the current one, start/show another
    if (m_mpris.hasPlayer())
        root.append({QStringLiteral("quitapp"), QString(), QStringLiteral("Beenden"), QString()});
    for (const AppEntry &a : m_apps.selected()) {
        if (!a.media || a.id == QLatin1String("harbour-sailauto") || a.id == m_mpris.currentDesktopEntry()) continue;
        root.append({QStringLiteral("switchapp"), a.id, a.name, QString()});
    }
    // The playing app's own lists first, then the other apps', music files, radio.
    const QString cur = m_mpris.currentDesktopEntry() + QLatin1Char(' ') + m_mpris.playerName();
    QVector<BrowseItem> mine, others;
    auto add = [&](const BrowseItem &b, const QString &app) {
        (cur.contains(app, Qt::CaseInsensitive) ? mine : others).append(b);
    };
    if (m_mpris.hasPlayer() && !m_mpris.playerName().contains(QStringLiteral("SailAuto"))) {
        // The page opens at once with the lists known so far; the player's answer completes it
        if (m_browseOf != m_mpris.playerName()) m_browse.clear();
        m_browseOf = m_mpris.playerName();
        if (askPlayer) {
            const QString of = m_browseOf;
            m_mpris.browse([this, of](const QVector<MprisClient::Entry> &lists, const QString &info) {
                appendLog(QStringLiteral("Musik: Liste – ") + info);
                if (of != m_browseOf) return;
                const bool news = lists.size() != m_browse.size();
                m_browse = lists;
                if (news && m_rootShown && m_screen.musicListOpen()) showBrowseRoot(false);
            });
        }
        if (!m_browse.isEmpty())
            mine.append({QStringLiteral("mprislists"), QString(), QStringLiteral("Listen von ") + m_mpris.playerName(),
                         QStringLiteral("%1 Einträge").arg(m_browse.size())});
    }
    if (linkOn("sailwave") && !AppSources::sailwaveStations().isEmpty())
        add({QStringLiteral("sailwave"), QString(), QStringLiteral("SailWave: Sender"), QStringLiteral("deine Sender aus SailWave")},
            QStringLiteral("sailwave"));
    if (linkOn("tunebridge") && TuneBridgeSource::installed()) {
        const bool parked = standing();
        const BrowseItem search{QStringLiteral("tbsearch"), QString(), QStringLiteral("TuneBridge: Suchen"),
                                parked ? QStringLiteral("online über TuneBridge") : QStringLiteral("nur im Stand")};
        if (cur.contains(QLatin1String("tunebridge"), Qt::CaseInsensitive)) {
            // TuneBridge plays: its lists right here
            mine.append(search);
            for (const TuneBridgeSource::Entry &e : m_tb.lists())
                mine.append({QStringLiteral("tblist"), e.kind + QLatin1Char('\n') + e.id, e.name, e.sub});
        } else {
            others.append({QStringLiteral("tblists"), QString(), QStringLiteral("TuneBridge: Listen"),
                           QStringLiteral("Playlists, Favoriten, auf dem Telefon")});
            others.append(search);
        }
    }
    if (linkOn("sailcast") && AppSources::sailcastInstalled()) {
        const QVector<Podcast> &pcs = m_appSources.podcasts();
        if (cur.contains(QLatin1String("sailcast"), Qt::CaseInsensitive) && !pcs.isEmpty()) {
            // Sailcast plays and its feeds are read: the subscriptions right here
            for (int k = 0; k < pcs.size(); ++k)
                if (pcs[k].error.isEmpty() && !pcs[k].episodes.isEmpty())
                    mine.append({QStringLiteral("podcast"), QString::number(k), pcs[k].title,
                                 QStringLiteral("%1 Folgen · neueste: %2").arg(pcs[k].episodes.size()).arg(pcs[k].episodes.first().title)});
            mine.append({QStringLiteral("sailcast"), QString(), QStringLiteral("Sailcast: neu laden"), QStringLiteral("Abos und Folgen")});
        } else {
            add({QStringLiteral("sailcast"), QString(), QStringLiteral("Sailcast: Podcasts"), QStringLiteral("deine Abos mit Folgen")},
                QStringLiteral("sailcast"));
        }
    }
    root += mine;
    root += others;
    for (const QString &r : OwnPlayer::musicRoots())
        root.append({QStringLiteral("folder"), r, QStringLiteral("Musik: ") + QFileInfo(r).fileName(),
                     r.startsWith(QStringLiteral("/run/media")) ? QStringLiteral("Speicherkarte") : QStringLiteral("Telefon")});
    root.append({QStringLiteral("favs"), QString(), QStringLiteral("Radio: Favoriten"), QStringLiteral("%1 Sender").arg(m_own.favorites().size())});
    const QString cc = QLocale().name().section(QLatin1Char('_'), 1, 1);
    root.append({QStringLiteral("top"), cc.isEmpty() ? QStringLiteral("DE") : cc, QStringLiteral("Radio: Beliebt"),
                 QStringLiteral("meistgehörte Sender (%1)").arg(cc.isEmpty() ? QStringLiteral("DE") : cc)});
    root.append({QStringLiteral("rsearch"), QString(), QStringLiteral("Radio suchen"),
                 standing() ? QStringLiteral("Tastatur") : QStringLiteral("nur im Stand")});
    showItems(root, false);
    m_rootShown = true;
}

void Controller::openFolder(const QString &dir)
{
    static const QStringList exts = {QStringLiteral("mp3"), QStringLiteral("ogg"), QStringLiteral("oga"), QStringLiteral("opus"),
                                     QStringLiteral("flac"), QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("wav")};
    QVector<BrowseItem> items;
    const QDir d(dir);
    for (const QFileInfo &fi : d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase))
        items.append({QStringLiteral("folder"), fi.absoluteFilePath(), fi.fileName(), QString()});
    for (const QFileInfo &fi : d.entryInfoList(QDir::Files, QDir::Name | QDir::IgnoreCase))
        if (exts.contains(fi.suffix().toLower()))
            items.append({QStringLiteral("file"), fi.absoluteFilePath(), fi.completeBaseName(), QString()});
    if (items.isEmpty()) items.append({QStringLiteral("none"), QString(), QStringLiteral("Keine Musik in diesem Ordner"), dir});
    showItems(items, true);
}

void Controller::onBrowsePick(int i)
{
    if (i < 0 || i >= m_items.size()) return;
    BrowseItem b = m_items[i];
    // SailWave / Sailcast picked as app: their lists play in SailAuto's own player
    // (the apps give no sound in the car / no length, and cannot switch stations)
    if (b.kind == QLatin1String("switchapp")) {
        bool wave = false;
        if (b.value.contains(QLatin1String("sailwave"), Qt::CaseInsensitive) && linkOn("sailwave")) {
            QString why;
            wave = !AppSources::sailwaveStations(&why).isEmpty();
            if (!wave) appendLog(QStringLiteral("Musik: SailWave-Sender nicht lesbar (%1), starte die App").arg(why));
        }
        const bool cast = b.value.contains(QLatin1String("sailcast"), Qt::CaseInsensitive) && linkOn("sailcast");
        if (wave || cast) {
            if (m_mpris.playing()) m_mpris.pause();
            appendLog(QStringLiteral("Musik: %1-Liste im eigenen Player").arg(wave ? QStringLiteral("SailWave") : QStringLiteral("Sailcast")));
            b.kind = wave ? QStringLiteral("sailwave") : QStringLiteral("sailcast");
        }
    }
    if (b.kind == QLatin1String("favs")) {
        m_stations = m_own.favorites();
        m_stationsSource = QStringLiteral("Favoriten");
        QVector<BrowseItem> items;
        for (int k = 0; k < m_stations.size(); ++k)
            items.append({QStringLiteral("station"), QString::number(k), m_stations[k].name, m_stations[k].info});
        if (items.isEmpty())
            items.append({QStringLiteral("none"), QString(), QStringLiteral("Noch keine Favoriten"),
                          QStringLiteral("Sender spielen, dann Liste → ★ Sender merken")});
        showItems(items, true);
    } else if (b.kind == QLatin1String("top")) {
        showItems({{QStringLiteral("none"), QString(), QStringLiteral("Lade Sender"), QString()}}, true);
        m_own.topStations(b.value);
    } else if (b.kind == QLatin1String("rsearch")) {
        if (!standing()) {
            m_screen.showNotification(QStringLiteral("Radio"), QStringLiteral("Suchen nur im Stand"), QStringLiteral("Gang P einlegen"));
            showItems(m_items, false);
            return;
        }
        m_screen.openMusicKeyboard();
    } else if (b.kind == QLatin1String("folder")) {
        openFolder(b.value);
    } else if (b.kind == QLatin1String("file")) {
        QStringList files;
        int start = 0;
        for (const BrowseItem &x : m_items)
            if (x.kind == QLatin1String("file")) {
                if (x.value == b.value) start = files.size();
                files << x.value;
            }
        m_mpris.setPreferred(QStringLiteral("harbour-sailauto"));
        m_own.playFiles(files, start);
        m_screen.closeMusicList();
    } else if (b.kind == QLatin1String("station")) {
        const int k = b.value.toInt();
        if (k >= 0 && k < m_stations.size()) {
            m_mpris.setPreferred(QStringLiteral("harbour-sailauto"));
            m_own.setStationList(m_stations, m_stationsSource);
            m_own.playStation(m_stations[k]);
        }
        m_screen.closeMusicList();
    } else if (b.kind == QLatin1String("quitapp")) {
        if (m_mpris.playerName().contains(QStringLiteral("SailAuto"))) {
            m_own.stop();
            appendLog(QStringLiteral("Musik: eigene Wiedergabe beendet"));
        } else {
            m_mpris.quitCurrent(); // reports the result itself
        }
        m_screen.closeMusicList();
    } else if (b.kind == QLatin1String("switchapp")) {
        if (m_mpris.playing()) m_mpris.pause();
        if (m_own.playingRadio() || m_own.status() == QLatin1String("Playing")) m_own.pause();
        m_screen.closeMusicList();
        m_mpris.setPreferred(b.value);
        QString err;
        const AppEntry *a = m_apps.find(b.value);
        switch (m_apps.launch(b.value, &err)) {
        case AppCatalog::Started: {
            QImage icon;
            if (a && !a->iconPath.isEmpty()) icon.load(a->iconPath);
            m_screen.showLoading(a ? a->name : b.value, icon);
            appendLog(QStringLiteral("Musik: wechsle zu %1").arg(a ? a->name : b.value));
            break;
        }
        case AppCatalog::Failed:
            appendLog(QStringLiteral("App: ") + err);
            break;
        default:
            appendLog(QStringLiteral("Musik: wechsle zu %1 (läuft schon)").arg(a ? a->name : b.value));
            break;
        }
    } else if (b.kind == QLatin1String("sailwave")) {
        QString err;
        m_stations = AppSources::sailwaveStations(&err);
        m_stationsSource = QStringLiteral("SailWave");
        QVector<BrowseItem> items;
        for (int k = 0; k < m_stations.size(); ++k)
            items.append({QStringLiteral("station"), QString::number(k), m_stations[k].name, QString()});
        if (items.isEmpty()) items.append({QStringLiteral("none"), QString(), QStringLiteral("Keine Sender in SailWave"), err});
        showItems(items, true);
    } else if (b.kind == QLatin1String("stationlist")) {
        m_stations = m_own.stationList();
        m_stationsSource = m_own.stationSource();
        QVector<BrowseItem> items;
        for (int k = 0; k < m_stations.size(); ++k)
            items.append({QStringLiteral("station"), QString::number(k),
                          (m_stations[k].url == m_own.currentStationUrl() ? QStringLiteral("▶ ") : QString()) + m_stations[k].name,
                          m_stations[k].info});
        showItems(items, true);
    } else if (b.kind == QLatin1String("sailcast") && m_pcListClock.isValid() && m_pcListClock.elapsed() < 10 * 60000
               && !m_appSources.podcasts().isEmpty()) {
        showItems(podcastRootItems(), true); // read a moment ago: at once
    } else if (b.kind == QLatin1String("pcnew")) {
        const QVector<Podcast> &pcs = m_appSources.podcasts();
        m_pcNew.clear();
        for (int k = 0; k < pcs.size(); ++k)
            for (int e = 0; e < pcs[k].episodes.size(); ++e)
                if (!OwnPlayer::episodeDone(pcs[k].episodes[e].url)) m_pcNew.append(qMakePair(k, e));
        std::stable_sort(m_pcNew.begin(), m_pcNew.end(), [&pcs](const QPair<int, int> &a, const QPair<int, int> &b) {
            return pcs[a.first].episodes[a.second].when > pcs[b.first].episodes[b.second].when;
        });
        if (m_pcNew.size() > 40) m_pcNew.resize(40);
        QVector<BrowseItem> items;
        for (int n = 0; n < m_pcNew.size(); ++n) {
            const Episode &ep = pcs[m_pcNew[n].first].episodes[m_pcNew[n].second];
            items.append({QStringLiteral("pcnewep"), QString::number(n), ep.title,
                          QStringList({pcs[m_pcNew[n].first].title, ep.date, episodeStatus(ep)}).filter(QRegExp(QStringLiteral(".+"))).join(QStringLiteral(" · "))});
        }
        if (items.isEmpty()) items.append({QStringLiteral("none"), QString(), QStringLiteral("Alles gehört"), QString()});
        showItems(items, true);
    } else if (b.kind == QLatin1String("pcnewep")) {
        playEpisodeList(m_pcNew, b.value.toInt());
        m_screen.closeMusicList();
    } else if (b.kind == QLatin1String("pcskip")) { // current episode: heard, on to the next
        m_own.markCurrentDone();
        m_own.next();
        m_screen.closeMusicList();
    } else if (b.kind == QLatin1String("sailcast")) {
        showItems({{QStringLiteral("none"), QString(), QStringLiteral("Lade Podcasts"), QString()}}, true);
        m_pcLookupOnly = false; // the list is wanted now
        m_appSources.loadPodcasts();
    } else if (b.kind == QLatin1String("podcast")) {
        const int k = b.value.toInt();
        const QVector<Podcast> &pcs = m_appSources.podcasts();
        if (k < 0 || k >= pcs.size()) return;
        QVector<BrowseItem> items;
        for (int e = 0; e < pcs[k].episodes.size(); ++e)
            items.append({QStringLiteral("episode"), QStringLiteral("%1:%2").arg(k).arg(e), pcs[k].episodes[e].title,
                          QStringList({pcs[k].episodes[e].date, pcs[k].episodes[e].duration, episodeStatus(pcs[k].episodes[e])})
                              .filter(QRegExp(QStringLiteral(".+"))).join(QStringLiteral(" · "))});
        if (items.isEmpty()) items.append({QStringLiteral("none"), QString(), QStringLiteral("Keine Folgen"), pcs[k].error});
        else if (pcs[k].cached) items.prepend({QStringLiteral("none"), QString(), QStringLiteral("Ohne Netz: gespeicherte Folgenliste"), pcs[k].error});
        showItems(items, true);
    } else if (b.kind == QLatin1String("episode")) {
        const int k = b.value.section(QLatin1Char(':'), 0, 0).toInt(), e = b.value.section(QLatin1Char(':'), 1, 1).toInt();
        const QVector<Podcast> &pcs = m_appSources.podcasts();
        if (k < 0 || k >= pcs.size()) return;
        QVector<QPair<int, int>> list;
        for (int n = 0; n < pcs[k].episodes.size(); ++n) list.append(qMakePair(k, n));
        playEpisodeList(list, e);
        m_screen.closeMusicList();
    } else if (b.kind == QLatin1String("fav")) {
        m_own.toggleFavorite();
        m_screen.closeMusicList();
    } else if (b.kind == QLatin1String("mprislists")) {
        QVector<BrowseItem> items;
        for (int k = 0; k < m_browse.size(); ++k)
            items.append({QStringLiteral("mprisitem"), QString::number(k), m_browse[k].title, m_browse[k].sub});
        showItems(items, true);
    } else if (b.kind == QLatin1String("tblists")) {
        QVector<BrowseItem> items;
        for (const TuneBridgeSource::Entry &e : m_tb.lists())
            items.append({QStringLiteral("tblist"), e.kind + QLatin1Char('\n') + e.id, e.name, e.sub});
        if (items.isEmpty())
            items.append({QStringLiteral("none"), QString(), QStringLiteral("Keine Listen gefunden"), QStringLiteral("TuneBridge einmal öffnen")});
        showItems(items, true);
    } else if (b.kind == QLatin1String("tblist")) {
        QString note;
        const QString kind = b.value.section(QLatin1Char('\n'), 0, 0), id = b.value.section(QLatin1Char('\n'), 1);
        m_tbUriBase = QStringLiteral("tunebridge:list?kind=%1&id=%2").arg(QString::fromUtf8(QUrl::toPercentEncoding(kind)),
                                                                          QString::fromUtf8(QUrl::toPercentEncoding(id)));
        const QVector<TuneBridgeSource::Track> tracks = m_tb.tracks(kind, id, &note);
        if (tracks.isEmpty() && !id.isEmpty()) {
            // Never opened in TuneBridge: ask it to load the list (without playing)
            const QString title = b.title;
            withTuneBridge([this, kind, id, title](const QString &svc) { tuneBridgeFetch(svc, kind, id, title); });
            return;
        }
        showTuneBridgeSongs(tracks, b.title, note.isEmpty() ? QStringLiteral("Liste ist leer") : note);
    } else if (b.kind == QLatin1String("tbload")) {
        // Opening the list to play makes TuneBridge keep its copy; then the songs show
        const QString svc = tuneBridgeControl();
        if (!svc.isEmpty() && !m_tbUriBase.isEmpty()) {
            if (m_own.status() == QLatin1String("Playing")) m_own.pause();
            m_mpris.openUri(svc, m_tbUriBase + QStringLiteral("&start=0"));
            m_tbWaitSince = QDateTime::currentMSecsSinceEpoch();
            if (m_tbListPoll) m_tbListPoll->start();
        }
        QVector<BrowseItem> items = m_items;
        if (!items.isEmpty() && items.last().kind == QLatin1String("tbload")) items.removeLast();
        items.append({QStringLiteral("none"), QString(), QStringLiteral("TuneBridge lädt die Liste"), QStringLiteral("Songs erscheinen gleich")});
        showItems(items, false);
    } else if (b.kind == QLatin1String("tbsearch")) {
        if (!standing()) {
            m_screen.showNotification(QStringLiteral("TuneBridge"), QStringLiteral("Suchen nur im Stand"), QStringLiteral("Gang P einlegen"));
            showItems(m_items, false);
            return;
        }
        m_kbForTuneBridge = true;
        m_screen.openMusicKeyboard(QStringLiteral("Titel oder Künstler"));
    } else if (b.kind == QLatin1String("tbtrack") || b.kind == QLatin1String("tbplayall")) {
        // TuneBridge plays it (its queue, covers, Spotify songs too)
        const int k = b.kind == QLatin1String("tbplayall") ? 0 : b.value.toInt();
        const QString uri = m_tbUriBase + QStringLiteral("&start=%1").arg(k);
        withTuneBridge([this, uri](const QString &svc) {
            if (m_own.status() == QLatin1String("Playing")) m_own.pause();
            m_mpris.openUri(svc, uri);
            m_screen.closeMusicList();
        });
    } else if (b.kind == QLatin1String("mprisitem")) {
        const int k = b.value.toInt();
        if (k >= 0 && k < m_browse.size()) m_mpris.activate(m_browse[k]);
        m_screen.closeMusicList();
    } else {
        showItems(m_items, false); // "none": stay
    }
}

QString Controller::episodeStatus(const Episode &e)
{
    if (OwnPlayer::episodeDone(e.url)) return QStringLiteral("gehört");
    const qint64 pos = OwnPlayer::savedPosition(e.url);
    if (pos > 0) return QStringLiteral("weiter bei %1:%2").arg(pos / 60000).arg((pos / 1000) % 60, 2, 10, QLatin1Char('0'));
    return QStringLiteral("neu");
}

QVector<Controller::BrowseItem> Controller::podcastRootItems() const
{
    QVector<BrowseItem> items;
    const QVector<Podcast> &pcs = m_appSources.podcasts();
    int allNew = 0, cached = 0;
    QVector<BrowseItem> subs;
    for (int k = 0; k < pcs.size(); ++k) {
        int fresh = 0;
        for (const Episode &e : pcs[k].episodes)
            if (!OwnPlayer::episodeDone(e.url) && OwnPlayer::savedPosition(e.url) == 0) ++fresh;
        allNew += fresh;
        if (pcs[k].cached) ++cached;
        QString sub;
        if (pcs[k].episodes.isEmpty()) sub = pcs[k].error.isEmpty() ? QStringLiteral("keine Folgen") : pcs[k].error;
        else sub = QStringLiteral("%1 neu · %2 Folgen%3").arg(fresh).arg(pcs[k].episodes.size())
                       .arg(pcs[k].cached ? QStringLiteral(" · ohne Netz") : QString());
        subs.append({QStringLiteral("podcast"), QString::number(k), pcs[k].title, sub});
    }
    if (!pcs.isEmpty())
        items.append({QStringLiteral("pcnew"), QString(), QStringLiteral("Neueste Folgen"),
                      QStringLiteral("%1 neu aus %2 Abos").arg(allNew).arg(pcs.size())});
    items += subs;
    if (items.isEmpty()) items.append({QStringLiteral("none"), QString(), QStringLiteral("Keine Abos in Sailcast gefunden"), m_appSources.lastInfo()});
    return items;
}

void Controller::playEpisodeList(const QVector<QPair<int, int>> &list, int index)
{
    const QVector<Podcast> &pcs = m_appSources.podcasts();
    if (index < 0 || index >= list.size()) return;
    QStringList urls, titles, names, images;
    QList<int> secs;
    // the feeds may have reloaded since the list was shown: skip what is gone
    auto valid = [&pcs](const QPair<int, int> &it) {
        return it.first >= 0 && it.first < pcs.size() && it.second >= 0 && it.second < pcs[it.first].episodes.size();
    };
    if (!valid(list[index])) return;
    int skipped = 0;
    for (int i = 0; i < list.size(); ++i) {
        const QPair<int, int> &it = list[i];
        if (!valid(it)) { if (i < index) ++skipped; continue; }
        const Podcast &pc = pcs[it.first];
        const Episode &ep = pc.episodes[it.second];
        urls << ep.url;
        titles << ep.title;
        secs << ep.seconds;
        names << pc.title;
        images << pc.image;
    }
    m_mpris.setPreferred(QStringLiteral("harbour-sailauto"));
    index -= skipped;
    m_own.playEpisodes(urls, titles, index, names.value(index), images.value(index), secs, names, images);
}
