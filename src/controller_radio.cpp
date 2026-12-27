// Controller: the car's own radio - stations, tuning, song names, heart
#include "controller.h"

#include <QElapsedTimer>
#include <QImage>
#include <QList>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTimer>
#include <QUrl>
#include <QVector>

void Controller::pushCarRadio()
{
    Exlap::CarRadio r = m_exlap.carRadio(); // not logged: station and song stay out of the log
    m_screen.setCarRadioVolume(r.volume, r.maxVolume, r.muted);
    const bool radioOn = r.source.isEmpty() || r.source.compare(QLatin1String("radio"), Qt::CaseInsensitive) == 0;
    // the station as far as known (list entry by frequency + name from the text), for its logo
    RadioArt::Station cur;
    cur.fullName = r.station;
    for (const Exlap::FmStation &st : m_exlap.fmStations())
        if (r.freq > 0 && st.freq == r.freq) {
            cur = radioStation(st);
            cur.fullName = r.station;
            if (!r.station.isEmpty() && r.station != st.name && m_radioNames.value(radioNameKey(st)) != r.station) {
                m_radioNames.insert(radioNameKey(st), r.station);
                QStringList l;
                for (auto it = m_radioNames.cbegin(); it != m_radioNames.cend(); ++it) l << QStringLiteral("%1=%2").arg(it.key()).arg(it.value());
                QSettings().setValue(QStringLiteral("carradio/names"), l);
            }
        }
    // The station's online playlist (title in its internet stream) is the reference for the song;
    // the radio text stands in until it has one. A stream of a merely related name never
    // overrides the radio.
    m_radioNow.follow(radioOn && !r.station.isEmpty() ? cur : RadioArt::Station());
    if (!m_radioNow.title().isEmpty() && (m_radioNow.exact() || r.title.isEmpty())) {
        const bool same = r.title.compare(m_radioNow.title(), Qt::CaseInsensitive) == 0;
        const qint64 online = m_radioNow.songMs();
        r.songMs = online >= 0 ? online : same ? r.songMs : -1;
        r.artist = m_radioNow.artist();
        r.title = m_radioNow.title();
    }
    m_nowArtist = r.artist;
    m_nowTitle = r.title;
    m_screen.setCarRadioLiked(!r.title.isEmpty() && likeIndex(r.artist, r.title) >= 0);
    m_screen.setCarRadio(r.station, r.artist, r.title, r.extra);
    m_radioArt.want(cur, r.artist, r.title);
    m_screen.setCarRadioProgress(r.songMs, m_radioArt.durationMs());
    // remember a station once its name stayed 30 s (slogans come and go)
    if (r.station != m_radioHeld) {
        m_radioHeld = r.station;
        m_radioHeldClock.start();
    } else if (!r.station.isEmpty() && m_radioHeldClock.isValid() && m_radioHeldClock.elapsed() > 30000
               && !m_radioStations.contains(r.station, Qt::CaseInsensitive)) {
        m_radioStations.append(r.station);
        while (m_radioStations.size() > 30) m_radioStations.removeFirst();
        QSettings().setValue(QStringLiteral("carradio/stations"), m_radioStations);
        appendLog(QStringLiteral("Autoradio: Sender %1 in die Senderliste aufgenommen").arg(m_radioStations.size()));
    }
    // found: the same name, or (list station) the radio is on its frequency
    if (!m_radioTarget.isEmpty() && (r.station.compare(m_radioTarget, Qt::CaseInsensitive) == 0
                                     || (m_radioTargetFreq > 0 && r.freq == m_radioTargetFreq))) {
        appendLog(QStringLiteral("Autoradio: Sender gefunden nach %1 Schritten").arg(m_radioTuneSteps));
        m_radioTarget.clear();
        m_radioTuneTimer.stop();
    }
    pushRadioStations();
    QStringList cmds;
    for (const char *c : {"previous", "next", "seekback", "seekfwd", "volup", "voldown", "mute"})
        if (!carRadioUrl(QLatin1String(c)).isEmpty()) cmds << QLatin1String(c);
    if (m_exlap.canCall(QStringLiteral("Radio_ActivateBand"))) cmds << QStringLiteral("radioon");
    m_screen.setCarRadioSource(r.source, r.traffic);
    updateVideoHold();
    m_screen.setCarRadioCmds(cmds);
}

// --- heart on the radio page ------------------------------------------------
// TuneBridge's files are its own (SailAuto only reads them): it is asked over MPRIS
// ("tunebridge:favorite", docs/tunebridge-carlink.md), and its favourites show
// whether it did. Song names never go into the log.

static QString likeKey(const QString &s)
{
    QString out;
    for (const QChar c : s.toLower())
        if (c.isLetterOrNumber()) out += c;
    return out;
}

int Controller::likeIndex(const QString &artist, const QString &title) const
{
    for (int i = 0; i < m_liked.size(); ++i)
        if (likeKey(m_liked[i].section(QLatin1Char('\t'), 0, 0)) == likeKey(artist)
            && likeKey(m_liked[i].section(QLatin1Char('\t'), 1, 1)) == likeKey(title))
            return i;
    return -1;
}

bool Controller::inTuneBridgeFavs(const QString &artist, const QString &title) const
{
    // the found track may be named a little differently ("Title - Remastered", "A, B")
    const QString t = likeKey(title), a = likeKey(artist);
    for (const TuneBridgeSource::Track &f : m_tb.tracks(QStringLiteral("favs"), QString())) {
        const QString ft = likeKey(f.title), fa = likeKey(f.artists);
        if (ft.isEmpty() || t.isEmpty() || !(ft.startsWith(t) || t.startsWith(ft))) continue;
        if (a.isEmpty() || fa.isEmpty() || a.contains(fa) || fa.contains(a)) return true;
    }
    return false;
}

void Controller::likeRadioSong()
{
    if (m_nowTitle.isEmpty()) return;
    int i = likeIndex(m_nowArtist, m_nowTitle);
    if (i < 0) {
        QString a = m_nowArtist, t = m_nowTitle;
        a.replace(QLatin1Char('\t'), QLatin1Char(' '));
        t.replace(QLatin1Char('\t'), QLatin1Char(' '));
        m_liked.prepend(a + QLatin1Char('\t') + t + QStringLiteral("\t0"));
        while (m_liked.size() > 200) m_liked.removeLast();
        QSettings().setValue(QStringLiteral("carradio/liked"), m_liked);
        appendLog(QStringLiteral("Autoradio: Lied gemerkt (Herz)"));
        i = 0;
    } else if (m_liked[i].endsWith(QLatin1String("\t1"))) {
        m_screen.showNotification(QStringLiteral("Favoriten"), QStringLiteral("Schon gespeichert"),
                                  QStringLiteral("Das Lied ist in den TuneBridge-Favoriten."));
        return;
    }
    m_screen.setCarRadioLiked(true);
    if (!TuneBridgeSource::installed()) {
        m_screen.showNotification(QStringLiteral("Favoriten"), QStringLiteral("Lied gemerkt"),
                                  QStringLiteral("TuneBridge ist nicht installiert."));
        return;
    }
    if (m_mpris.serviceFor(QStringLiteral("harbour-tunebridge")).isEmpty()) {
        QString err;
        if (m_apps.launch(QStringLiteral("harbour-tunebridge"), &err) == AppCatalog::Failed)
            appendLog(QStringLiteral("TuneBridge: Start nicht möglich (%1)").arg(err));
    }
    m_likeSent.clear(); // a tap asks again for everything still waiting
    m_likeClock.start();
    m_likeTimer.start();
    sendLikes();
}

void Controller::sendLikes()
{
    const QString svc = tuneBridgeControl();
    bool waiting = false, changed = false, saved = false;
    for (QString &e : m_liked) {
        if (!e.endsWith(QLatin1String("\t0"))) continue;
        const QString artist = e.section(QLatin1Char('\t'), 0, 0), title = e.section(QLatin1Char('\t'), 1, 1);
        if (inTuneBridgeFavs(artist, title)) {
            e.chop(1);
            e += QLatin1Char('1');
            changed = true;
            saved = true;
            continue;
        }
        waiting = true;
        if (!svc.isEmpty() && !m_likeSent.contains(e)) {
            m_likeSent.insert(e);
            m_mpris.openUri(svc, QStringLiteral("tunebridge:favorite?artist=%1&title=%2")
                                     .arg(QString::fromUtf8(QUrl::toPercentEncoding(artist)),
                                          QString::fromUtf8(QUrl::toPercentEncoding(title))));
        }
    }
    if (changed) QSettings().setValue(QStringLiteral("carradio/liked"), m_liked);
    const bool late = m_likeClock.elapsed() > 30000;
    if (waiting && !late) return;
    m_likeTimer.stop();
    if (!waiting && saved) {
        appendLog(QStringLiteral("Autoradio: Lied steht in den TuneBridge-Favoriten"));
        m_screen.showNotification(QStringLiteral("Favoriten"), QStringLiteral("In TuneBridge gespeichert"), QString());
    } else if (waiting) {
        appendLog(svc.isEmpty() ? QStringLiteral("Autoradio: Lied wartet, TuneBridge ohne Auto-Erweiterung")
                                : QStringLiteral("Autoradio: Lied wartet, TuneBridge hat es nicht in die Favoriten gelegt"));
        m_screen.showNotification(QStringLiteral("Favoriten"), QStringLiteral("Gemerkt, noch nicht in TuneBridge"),
                                  QStringLiteral("TuneBridge braucht dafür ein Update. SailAuto schickt es beim nächsten Herz wieder."));
    }
}

RadioArt::Station Controller::radioStation(const Exlap::FmStation &st) const
{
    RadioArt::Station s;
    s.name = st.name;
    s.fullName = m_radioNames.value(radioNameKey(st));
    s.freq = st.freq;
    s.pi = st.pi;
    return s;
}

void Controller::pushRadioStations()
{
    // the car's list of receivable stations, else the ones SailAuto has heard
    QStringList names, subs, keys;
    QList<QImage> logos;
    QString cur;
    const QVector<Exlap::FmStation> fm = m_exlap.fmStations();
    const Exlap::CarRadio r = m_exlap.carRadio();
    if (!fm.isEmpty()) {
        for (const Exlap::FmStation &st : fm) {
            names << (st.name.isEmpty() ? QStringLiteral("UKW") : st.name);
            subs << QString::number(st.freq / 1e6, 'f', 1) + QStringLiteral(" MHz");
            keys << QStringLiteral("f:%1").arg(st.freq);
            logos << m_radioArt.logo(radioStation(st));
            if (r.freq == st.freq) cur = keys.last();
        }
    } else {
        for (const QString &n : m_radioStations) {
            names << n;
            subs << QString();
            keys << QStringLiteral("h:") + n;
            RadioArt::Station s;
            s.fullName = n;
            logos << m_radioArt.logo(s);
            if (n.compare(r.station, Qt::CaseInsensitive) == 0) cur = keys.last();
        }
    }
    m_screen.setCarRadioLogos(logos);
    m_screen.setCarRadioStations(names, subs, keys, cur, m_radioTarget.isEmpty() ? QString() : QStringLiteral("h:") + m_radioTarget,
                                 !fm.isEmpty());
}

// Tap in the station list: step "next station" until the radio text names it.
// The car gives no list and no direct tuning by name, so this is the way.
void Controller::radioTune(const QString &name, qint64 freq)
{
    const Exlap::CarRadio now = m_exlap.carRadio();
    if (now.station.compare(name, Qt::CaseInsensitive) == 0 || (freq > 0 && now.freq == freq)) return;
    if (carRadioUrl(QStringLiteral("next")).isEmpty()) {
        m_screen.showNotification(QStringLiteral("Autoradio"), QStringLiteral("Sender wählen geht nicht"),
                                  QStringLiteral("Das Auto bietet keinen Befehl zum Senderwechsel an."));
        return;
    }
    m_radioTarget = name;
    m_radioTargetFreq = freq;
    m_radioTuneSteps = 0;
    m_radioTuneClock.start();
    m_radioStepClock = QElapsedTimer();
    appendLog(QStringLiteral("Autoradio: suche Sender aus der Liste"));
    radioTuneStep();
    m_radioTuneTimer.start();
    pushRadioStations();
}

void Controller::radioTuneStep()
{
    if (m_radioTarget.isEmpty()) {
        m_radioTuneTimer.stop();
        return;
    }
    const int maxSteps = qMax(12, m_radioStations.size() * 2 + 4);
    if (m_radioTuneSteps >= maxSteps || m_radioTuneClock.elapsed() > 90000) {
        appendLog(QStringLiteral("Autoradio: Sender nach %1 Schritten nicht gefunden").arg(m_radioTuneSteps));
        m_screen.showNotification(QStringLiteral("Autoradio"), QStringLiteral("Sender nicht gefunden"),
                                  QStringLiteral("Der Sender kam beim Durchschalten nicht. Vielleicht kein Empfang hier."));
        m_radioTarget.clear();
        m_radioTuneTimer.stop();
        pushRadioStations();
        return;
    }
    // the new station's name needs a few seconds to show up in the radio text
    if (m_radioStepClock.isValid() && m_radioStepClock.elapsed() < 4000) return;
    m_exlap.call(carRadioUrl(QStringLiteral("next")));
    ++m_radioTuneSteps;
    m_radioStepClock.start();
}

// Autoradio button -> ExLAP command the car offers (empty: none)
QString Controller::carRadioUrl(const QString &cmd) const
{
    auto first = [this](std::initializer_list<const char *> urls) {
        for (const char *u : urls)
            if (m_exlap.canCall(QLatin1String(u))) return QString::fromLatin1(u);
        return QString();
    };
    if (cmd == QLatin1String("next")) return first({"Radio_StationNext", "Radio_SeekForward"});
    if (cmd == QLatin1String("previous")) return first({"Radio_StationPrevious", "Radio_SeekBackward"});
    if (cmd == QLatin1String("seekfwd")) return first({"Radio_SeekForward"});
    if (cmd == QLatin1String("seekback")) return first({"Radio_SeekBackward"});
    if (cmd == QLatin1String("volup")) return first({"Sound_IncreaseVolume"});
    if (cmd == QLatin1String("voldown")) return first({"Sound_DecreaseVolume"});
    if (cmd == QLatin1String("mute")) return m_exlap.carRadio().muted ? first({"Sound_Unmute"}) : first({"Sound_Mute"});
    return QString();
}
