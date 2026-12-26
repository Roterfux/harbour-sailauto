#include "controller.h"
#include "diag/watchdog.h"
#include "net/dbusasync.h"

#include "net/services.h"
#include "ui/mdi.h"
#include <memory>
#include <QPainter>

#include <cstring>

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QProcess>
#include <QRegularExpression>
#include <QFileInfo>
#include <QLocale>
#include <QRegExp>
#include <QGeoPositionInfoSource>
#include <QtMath>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusArgument>
#include <QDBusReply>
#include <QDBusInterface>
#include <QNetworkInterface>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

#include "aap/usbaccessory.h"

Controller::Controller(QObject *parent) : QObject(parent)
{
    bool ok = false;
    const int envPort = qEnvironmentVariableIntValue("SAILAUTO_PORT", &ok);
    if (ok && envPort > 0) m_port = envPort;

    m_certDir = QString::fromLocal8Bit(qgetenv("SAILAUTO_CERT_DIR"));
    if (m_certDir.isEmpty()) {
        m_certDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        // Second place, used when the app folder has no certificate: survives
        // clearing the app data and is easy to reach for a backup.
        m_certBackupDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SailAuto");
    }
    QDir().mkpath(m_certDir);

    m_traceBase = QString::fromLocal8Bit(qgetenv("SAILAUTO_TRACE_DIR"));
    if (m_traceBase.isEmpty())
        m_traceBase = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SailAuto");

    if (Watchdog *w = Watchdog::instance()) {
        connect(w, &Watchdog::log, this, &Controller::appendLog);
        if (!w->lastRun().isEmpty()) appendLog(QStringLiteral("Letzter Lauf nicht sauber beendet:"));
        for (const QString &l : w->lastRun()) appendLog(QStringLiteral("  ") + l);
    }
    connect(&m_server, &QTcpServer::newConnection, this, &Controller::onNewConnection);
    connect(&m_frameTimer, &QTimer::timeout, this, &Controller::tick);
    connect(&m_encoder, &H264Encoder::encoded, this, &Controller::onEncoded);
    connect(&m_encoder, &H264Encoder::error, this, [this](const QString &e) {
        appendLog(QStringLiteral("Encoder: ") + e);
    });
    connect(&m_encoder, &H264Encoder::restarted, this, [this](const QString &name) {
        appendLog(QStringLiteral("Encoder gewechselt: ") + name);
        m_screen.setInfo(m_session ? m_session->headUnitName() : QString(), name);
        m_queue.clear();
    });
    connect(&m_audioTest, &AudioTest::log, this, &Controller::appendLog);
    connect(&m_router, &AudioRouter::log, this, &Controller::appendLog);
    connect(&m_router, &AudioRouter::volumeChanged, this, [this](int pct) { m_screen.showVolume(pct); });
    connect(&m_mpris, &MprisClient::log, this, &Controller::appendLog);
    pushAppsToScreen();
    connect(&m_apps, &AppCatalog::selectionChanged, this, &Controller::pushAppsToScreen);
    connect(m_screen.games(), &MiniGames::beep, this, [this](int count, double hz) { warnBeep(count, hz); });
    connect(m_screen.games(), &MiniGames::log, this, &Controller::appendLog);
    connect(&m_screen, &CarScreen::launchApp, this, [this](const QString &id) {
        if (id == QLatin1String("sailauto:fuel")) { // own app: fuel stations around
            m_screen.openFuel();
            return;
        }
        if (id == QLatin1String("sailauto:video")) { // own app (test): videos while standing
            m_screen.openVideo();
            return;
        }
        if (id == QLatin1String("sailauto:notes")) { // own app: notification history
            m_screen.openNotes();
            return;
        }
        if (id == QLatin1String("sailauto:carradio")) { // own app: the car's radio via ExLAP
            m_screen.openCarRadio();
            return;
        }
        if (id == QLatin1String("sailauto:games")) { // own app: mini games (parked)
            m_screen.openGames();
            return;
        }
        if (id == QLatin1String("sailauto:weather")) { // own app: weather in detail
            m_screen.openWeather();
            return;
        }
        QString err;
        const AppEntry *a = m_apps.find(id);
        const QString name = a ? a->name : id;
        switch (m_apps.launch(id, &err)) {
        case AppCatalog::Failed:
            appendLog(QStringLiteral("App: ") + err);
            return;
        case AppCatalog::TooSoon:
            return;
        case AppCatalog::AlreadyRunning:
            appendLog(QStringLiteral("App: \"%1\" läuft schon, starte nicht nochmal").arg(name));
            break;
        case AppCatalog::Started: {
            appendLog(QStringLiteral("App: starte \"%1\" vom Auto aus").arg(name));
            QImage icon;
            if (a && !a->iconPath.isEmpty()) icon.load(a->iconPath);
            m_screen.showLoading(name, icon);
            // Music apps: until their player shows up (see MPRIS). Others: a short moment.
            if (!a || !a->media) QTimer::singleShot(3000, this, [this]() { m_screen.hideLoading(); });
            break;
        }
        }
        if (a && a->media) m_mpris.setPreferred(id);
    });
    connect(&m_calls, &CallMonitor::log, this, &Controller::appendLog);
    connect(&m_exlap, &Exlap::log, this, &Controller::appendLog);
    connect(&m_obd, &Obd::log, this, &Controller::appendLog);
    connect(&m_exlap, &Exlap::handNear, this, [this](bool near) {
        m_screen.setHandNear(near);
        if (near) { // reaching for the screen: full frame rate at once, touches answer quickly
            m_lastTouch.start();
            m_staticTicks = 0;
        }
        static int logged = 0;
        if (logged < 3 && near) { ++logged; appendLog(QStringLiteral("Auto: Hand am Display (Näherungssensor)")); }
    });
    connect(&m_phonebook, &PhoneBook::log, this, &Controller::appendLog);
    connect(&m_phonebook, &PhoneBook::loaded, this, [this]() {
        if (!linkOn("contacts")) { // phone page without the address book
            m_screen.setContacts({});
            m_screen.setRecentCalls({});
            m_calls.setContacts({});
            return;
        }
        m_screen.setContacts(m_phonebook.contacts());
        m_screen.setRecentCalls(m_phonebook.recentCalls());
        m_calls.setContacts(m_phonebook.contacts());
    });
    connect(&m_screen, &CarScreen::settingPicked, this, [this](const QString &key, const QVariant &value) {
        appendLog(QStringLiteral("Einstellung im Auto: %1 = %2").arg(key, value.toString()));
        if (key == QLatin1String("notifyToCar")) setNotifyToCar(value.toBool());
        else setSetting(key, value);
    });
    connect(&m_screen, &CarScreen::dial, this, [this](const QString &number, const QString &name, const QImage &photo) {
        appendLog(QStringLiteral("Telefonbuch: Anruf vom Auto aus"));
        m_calls.dial(number, name, photo);
    });
    connect(&m_calls, &CallMonitor::changed, this, &Controller::onCallChanged);
    connect(&m_screen, &CarScreen::callAction, this, &Controller::onCallAction);
    connect(&m_nav, &PureMapsClient::log, this, &Controller::appendLog);
    connect(&m_map, &MapView::log, this, &Controller::appendLog);
    m_weatherEnabled = QSettings().value(QStringLiteral("weather/enabled"), true).toBool();
    applySettings();
    m_closeIdle = QSettings().value(QStringLiteral("music/closeIdle"), true).toBool();
    // Phone position source silent for 25 s: ask once more, then try the next source.
    m_posSilence.setSingleShot(true);
    connect(&m_posSilence, &QTimer::timeout, this, [this]() {
        if (m_phonePosLogged || !m_session) return;
        const int tried = m_posSourceIndex;
        if (m_phonePos) {
            appendLog(QStringLiteral("Telefon-GPS: Quelle \"%1\" liefert nichts").arg(m_phonePos->sourceName()));
            m_phonePos->stopUpdates();
            m_phonePos->deleteLater();
            m_phonePos = nullptr;
        }
        m_posSourceIndex = tried + 1;
        if (m_posSourceIndex <= QGeoPositionInfoSource::availableSources().size()) startPhonePosition();
        else appendLog(QStringLiteral("Telefon-GPS: keine Quelle liefert eine Position (Ortung an? Draußen?)"));
    });
    // Day / night look: checked every minute (sun), at once on the car's signal
    {
        QSettings st;
        if (st.contains(QStringLiteral("daynight/lat"))) {
            m_sunLat = st.value(QStringLiteral("daynight/lat")).toDouble();
            m_sunLon = st.value(QStringLiteral("daynight/lon")).toDouble();
        }
    }
    connect(&m_exlap, &Exlap::nightDesign, this, [this](bool n) { carNightSignal(n, true); });
    m_carNightTimer.setSingleShot(true);
    connect(&m_carNightTimer, &QTimer::timeout, this, [this]() {
        if (m_carNightStable == m_carNight) return;
        m_carNightStable = m_carNight;
        ++m_carNightChanges;
        updateDayNight();
    });
    m_darkSyncTimer.setInterval(30);
    connect(&m_darkSyncTimer, &QTimer::timeout, this, [this]() {
        if (m_pendingDark < 0) { m_darkSyncTimer.stop(); return; }
        // Map and buttons change together: wait for the map picture, at most 1.5 s
        if (!m_map.nightReady() && m_darkWaitClock.elapsed() < 1500) return;
        m_darkSyncTimer.stop();
        const bool d = m_pendingDark;
        m_pendingDark = -1;
        m_screen.setNight(d);
    });
    m_dayNightTimer.setInterval(60000);
    connect(&m_dayNightTimer, &QTimer::timeout, this, &Controller::updateDayNight);
    m_dayNightTimer.start();
    QTimer::singleShot(0, this, &Controller::updateDayNight);
    // Music apps not playing for 2 min while in the car: close them (saves battery).
    m_idleTimer.setInterval(qEnvironmentVariableIsSet("SAILAUTO_IDLE_MS") ? 2000 : 15000);
    connect(&m_idleTimer, &QTimer::timeout, this, [this]() {
        if (!m_closeIdle || !m_session || m_pausedForCall || m_calls.call().state != CallInfo::None) return;
        const int idle = qEnvironmentVariableIsSet("SAILAUTO_IDLE_MS") ? qgetenv("SAILAUTO_IDLE_MS").toInt() : 120000;
        // Pure Maps started from the car, no route for 5 min: end it.
        const NavState &nav = m_nav.state();
        if (nav.app && (nav.hasRoute || nav.running)) m_navUsed.start();
        else if (!nav.app) m_navUsed.invalidate();
        else if (!m_navUsed.isValid()) m_navUsed.start();
        if (nav.app && !nav.hasRoute && !nav.running && m_navUsed.isValid() && m_navUsed.elapsed() > idle * 5 / 2
            && m_apps.startedByUs().contains(QStringLiteral("harbour-pure-maps"))
            && m_apps.terminate(QStringLiteral("harbour-pure-maps")) > 0) {
            appendLog(QStringLiteral("App: Pure Maps beendet (5 min ohne Route)"));
            m_navUsed.invalidate();
        }
        m_mpris.quitIdle(idle);
    });
    connect(&m_weather, &WeatherClient::log, this, &Controller::appendLog);
    connect(&m_weather, &WeatherClient::changed, this, [this]() { m_screen.setWeather(m_weather.data()); });
    connect(&m_weather, &WeatherClient::routeChanged, this, [this]() { m_screen.setRouteWeather(m_weather.route()); });
    connect(&m_weather, &WeatherClient::newWarning, this, [this](const WeatherWarning &w) {
        appendLog(QStringLiteral("Wetter: Warnung %1 %2–%3").arg(w.title(), weatherWhen(w.start),
                                                                 weatherWhen(w.end)));
        if (w.level >= 2) // orange and red come as a banner; yellow only on the weather page
            m_screen.showNotification(QStringLiteral("Wetter"), QStringLiteral("Unwetterwarnung: ") + w.title(),
                                      QStringLiteral("ab %1 – antippen").arg(weatherWhen(w.start)),
                                      QStringLiteral("weather"));
    });
    // Weather along the route: points ahead, checked each minute (the client fetches at most every 10 min)
    m_wxRouteTimer.setInterval(60000);
    connect(&m_wxRouteTimer, &QTimer::timeout, this, &Controller::updateRouteWeather);
    m_wxRouteTimer.start();
    {
        QSettings st;
        m_mapEnabled = st.value(QStringLiteral("map/enabled"), true).toBool();
        const QString u = st.value(QStringLiteral("map/url")).toString();
        if (!u.isEmpty()) m_map.setTileUrl(u);
    }
    m_screen.setMap(m_mapEnabled ? &m_map : nullptr);
    {
        QSettings st;
        m_home = st.value(QStringLiteral("nav/home")).toString();
        m_work = st.value(QStringLiteral("nav/work")).toString();
        m_recentDest = st.value(QStringLiteral("nav/recent")).toStringList();
    }
    pushDestinations();
    connect(&m_screen, &CarScreen::navSearch, this, &Controller::onNavSearch);
    connect(&m_geo, &GeoSearch::log, this, &Controller::appendLog);
    connect(&m_geo, &GeoSearch::finished, this, [this](const QString &text, const QVector<GeoResult> &res, const QString &error) {
        m_geoResults = res;
        if (!error.isEmpty()) {
            if (m_ownNavEnabled) {
                appendLog(QStringLiteral("Navigation: Adresssuche nicht erreichbar (%1)").arg(error));
                m_screen.setSearchResults({}, false, QStringLiteral("Adresssuche nicht erreichbar.\nInternet oder OSM Scout Server nötig."));
                return;
            }
            appendLog(QStringLiteral("Navigation: Adresssuche nicht erreichbar (%1), suche in Pure Maps").arg(error));
            m_screen.setSearchResults({}, false, QStringLiteral("Adresssuche offline und online nicht erreichbar.\n"
                                                               "Pure Maps sucht am Telefon: Ergebnis antippen, dann „Route“."));
            sendToPureMaps(text);
            return;
        }
        appendLog(QStringLiteral("Navigation: %1 Treffer").arg(res.size()));
        m_screen.setSearchResults(res, false, QStringLiteral("Nichts gefunden. Anders schreiben?"));
    });
    connect(&m_screen, &CarScreen::navFuel, this, [this]() { searchFuel(false); });
    connect(&m_exlap, &Exlap::changed, this, &Controller::checkFuel);
    connect(&m_exlap, &Exlap::radioChanged, this, &Controller::pushCarRadio);
    // Diagnosis "volume keys do not always work": every change of the car's volume
    // (level or the source the knob controls) with what SailAuto does at that moment
    connect(&m_exlap, &Exlap::soundVolume, this, [this](const QString &source, int volume, bool muted) {
        static const char *focusNames[] = {"keiner", "GAIN", "GAIN_TRANSIENT", "LOSS", "LOSS_CAN_DUCK",
                                           "LOSS_TRANSIENT", "GAIN_MEDIA_ONLY", "GUIDANCE_ONLY"};
        auto ago = [](const QElapsedTimer &t) {
            return t.isValid() ? QStringLiteral("vor %1 s").arg(t.elapsed() / 1000) : QStringLiteral("nie");
        };
        QStringList now;
        now << (m_carAudioOn ? QStringLiteral("Ton zum Auto an") : QStringLiteral("Ton zum Auto aus"));
        now << (m_mpris.playing() ? QStringLiteral("Musik läuft") : QStringLiteral("keine Musik"));
        if (m_beeper.running()) now << QStringLiteral("Piepton läuft");
        else now << QStringLiteral("Piepton %1").arg(ago(m_lastBeepClock));
        if (m_audioTest.running()) now << QStringLiteral("Tontest läuft");
        if (callBlocksAudio()) now << QStringLiteral("Anruf");
        now << QStringLiteral("Fokus %1%2 %3").arg(QLatin1String(m_lastFocus >= 0 && m_lastFocus <= 7 ? focusNames[m_lastFocus] : "?"),
                                                   m_lastFocusUnsolicited ? QStringLiteral(" (vom Auto)") : QString(), ago(m_lastFocusClock));
        const bool switched = !m_volSource.isEmpty() && source != m_volSource;
        appendLog(QStringLiteral("Lautstärke im Auto: %1 %2%3%4 – SailAuto: %5")
                      .arg(source.isEmpty() ? QStringLiteral("?") : source).arg(volume)
                      .arg(muted ? QStringLiteral(" stumm") : QString(),
                           switched ? QStringLiteral(" (Drehrad regelt jetzt %1 statt %2)").arg(source, m_volSource) : QString(),
                           now.join(QStringLiteral(", "))));
        m_volSource = source;
    });
    m_radioStations = QSettings().value(QStringLiteral("carradio/stations")).toStringList();
    for (const QString &l : QSettings().value(QStringLiteral("carradio/names")).toStringList())
        if (l.contains(QLatin1Char('='))) m_radioNames.insert(l.section(QLatin1Char('='), 0, 0).toLongLong(), l.section(QLatin1Char('='), 1));
    m_liked = QSettings().value(QStringLiteral("carradio/liked")).toStringList();
    m_likeTimer.setInterval(2000);
    connect(&m_likeTimer, &QTimer::timeout, this, &Controller::sendLikes);
    m_ambienceTimer.setInterval(30000);
    connect(&m_ambienceTimer, &QTimer::timeout, this, &Controller::readAmbience);
    m_ambienceTimer.start();
    fetchBluetoothAddress();
    QTimer::singleShot(500, this, &Controller::readAmbience);
    m_radioTuneTimer.setInterval(1000);
    connect(&m_radioTuneTimer, &QTimer::timeout, this, &Controller::radioTuneStep);
    connect(&m_screen, &CarScreen::carRadioCommand, this, [this](const QString &cmd) {
        if (cmd.startsWith(QLatin1String("tune:f:"))) { // station from the car's list: tune directly
            const qint64 hz = cmd.mid(7).toLongLong();
            m_radioTarget.clear();
            m_radioTuneTimer.stop();
            for (const Exlap::FmStation &st : m_exlap.fmStations())
                if (st.freq == hz) {
                    if (m_exlap.tuneStation(st)) {
                        appendLog(QStringLiteral("Autoradio: Sender aus der Liste des Autos gewählt"));
                    } else { // no direct tuning offered: step through, found by frequency
                        appendLog(QStringLiteral("Autoradio: Auto bietet keinen direkten Senderwechsel (TuneStation %1, TuneFrequency %2)")
                                      .arg(m_exlap.canCall(QStringLiteral("Radio_TuneStation")) ? QStringLiteral("da") : QStringLiteral("fehlt"),
                                           m_exlap.canCall(QStringLiteral("Radio_TuneFrequency")) ? QStringLiteral("da") : QStringLiteral("fehlt")));
                        radioTune(st.name, st.freq);
                    }
                    break;
                }
            pushRadioStations();
            return;
        }
        if (cmd.startsWith(QLatin1String("tune:h:"))) {
            radioTune(cmd.mid(7));
            return;
        }
        if (cmd.startsWith(QLatin1String("forget:h:"))) {
            m_radioStations.removeAll(cmd.mid(9));
            QSettings().setValue(QStringLiteral("carradio/stations"), m_radioStations);
            pushRadioStations();
            return;
        }
        if (cmd == QLatin1String("radioon")) { // the car plays something else: switch to FM
            if (!m_exlap.call(QStringLiteral("Radio_ActivateBand"), QStringLiteral("<Enm name=\"Band\" val=\"FM\"/>")))
                m_screen.showNotification(QStringLiteral("Autoradio"), QStringLiteral("Radio einschalten geht nicht"),
                                          QStringLiteral("Das Auto nimmt den Befehl nicht an."));
            return;
        }
        if (cmd == QLatin1String("like")) {
            likeRadioSong();
            return;
        }
        const Exlap::CarRadio cr = m_exlap.carRadio();
        if (cmd == QLatin1String("mute") && cr.muted && !cr.source.isEmpty() && cr.source != QLatin1String("radio")
            && m_exlap.call(QStringLiteral("Radio_ActivateBand"), QStringLiteral("<Enm name=\"Band\" val=\"FM\"/>"))) {
            appendLog(QStringLiteral("Autoradio: Ton an – Radio war nicht die Quelle, schalte UKW auf"));
            return; // unmute alone does nothing while another source plays
        }
        if (cmd == QLatin1String("next") || cmd == QLatin1String("previous")) m_radioTarget.clear(); // by hand: stop searching
        const QString url = carRadioUrl(cmd);
        if (url.isEmpty() || !m_exlap.call(url))
            m_screen.showNotification(QStringLiteral("Autoradio"), QStringLiteral("Befehl geht gerade nicht"),
                                      QStringLiteral("Das Auto nimmt den Befehl nicht an (ExLAP nicht verbunden)."));
    });
    connect(&m_exlap, &Exlap::changed, this, &Controller::pushCarRadio); // songs time out
    connect(&m_exlap, &Exlap::stationsChanged, this, &Controller::pushRadioStations);
    connect(&m_radioArt, &RadioArt::changed, this, [this] {
        m_screen.setCarRadioArt(m_radioArt.image(), m_radioArt.kind());
        pushCarRadio(); // the song length may be new
    });
    connect(&m_radioArt, &RadioArt::logosChanged, this, &Controller::pushRadioStations);
    connect(&m_radioNow, &RadioNow::changed, this, &Controller::pushCarRadio);
    connect(&m_radioNow, &RadioNow::log, this, &Controller::appendLog);
    connect(&m_exlap, &Exlap::changed, this, &Controller::updateFuelMap);
    connect(&m_cams, &SpeedCams::log, this, &Controller::appendLog);
    connect(&m_carWatch, &CarWatch::log, this, &Controller::appendLog);
    connect(&m_carWatch, &CarWatch::alert, this, [this](const QString &head, const QString &text, int beeps) {
        m_screen.showNotification(QStringLiteral("Auto"), head, text, QStringLiteral("none"));
        if (beeps > 0) warnBeep(beeps, 880);
    });
    connect(&m_fuelLog, &FuelLog::log, this, &Controller::appendLog);
    connect(&m_exlap, &Exlap::changed, this, [this]() {
        m_fuelLog.carData(m_exlap.tankPercent(), m_exlap.odometerKm(), m_lastKmh >= 0 ? m_lastKmh : m_exlap.speedKmh());
    });
    // Refuelled: the price of the station the car stands at (else the last one)
    connect(&m_fuelLog, &FuelLog::refuelled, this, [this](double litres, double odo) {
        const QSettings st;
        const double fallback = st.value(QStringLiteral("fuel/lastPrice"), 1.60).toDouble();
        double lat = 0, lon = 0;
        if (!currentPosition(&lat, &lon) || !Services::allowOnline(Services::Fuel)) {
            fuelLogged(litres, odo, fallback, QString());
            return;
        }
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = connect(&m_fuelLogPrices, &FuelPrices::found, this, [this, conn, litres, odo, fallback](const QVector<FuelStation> &sts, const QString &) {
            disconnect(*conn);
            const FuelStation *best = nullptr;
            for (const FuelStation &f : sts)
                if (f.price > 0 && f.distanceKm >= 0 && f.distanceKm <= 0.4 && (!best || f.distanceKm < best->distanceKm)) best = &f;
            if (best) fuelLogged(litres, odo, best->price, best->name);
            else fuelLogged(litres, odo, fallback, QString());
        });
        m_fuelLogPrices.search(lat, lon, st.value(QStringLiteral("fuel/type"), QStringLiteral("DIE")).toString());
    });
    connect(&m_fuelMap, &FuelPrices::found, this, [this](const QVector<FuelStation> &st, const QString &err) {
        if (!m_fuelMapOn) return;
        if (!err.isEmpty()) {
            appendLog(QStringLiteral("Tanken (Karte): ") + err);
            return;
        }
        // sorted cheapest first: that one green; closed ones left out
        QVector<MapView::FuelMark> marks;
        for (const FuelStation &f : st) {
            if (!f.open || (f.lat == 0 && f.lon == 0)) continue;
            MapView::FuelMark m;
            m.lat = f.lat;
            m.lon = f.lon;
            m.price = f.price;
            m.cheapest = marks.isEmpty() && f.price > 0;
            marks.append(m);
            if (marks.size() >= 10) break;
        }
        m_map.setFuelMarks(marks);
        appendLog(QStringLiteral("Tanken: %1 Tankstellen auf der Karte").arg(marks.size()));
    });
    connect(&m_exlap, &Exlap::changed, this, &Controller::refreshCarInfo);
    connect(&m_fuel, &FuelPrices::found, this, [this](const QVector<FuelStation> &st, const QString &err) {
        const QString type = QSettings().value(QStringLiteral("fuel/type"), QStringLiteral("DIE")).toString();
        QVector<GeoResult> res;
        for (const FuelStation &s : st) {
            GeoResult g;
            g.title = s.name + (s.price > 0 ? QStringLiteral(" · %1 €").arg(QLocale(QLocale::German).toString(s.price, 'f', 3)) : QString());
            QStringList sub;
            if (!s.address.isEmpty()) sub << s.address + (s.city.isEmpty() ? QString() : QStringLiteral(", ") + s.city);
            if (s.distanceKm >= 0) sub << QStringLiteral("%1 km").arg(QLocale(QLocale::German).toString(s.distanceKm, 'f', 1));
            if (!s.open) sub << QStringLiteral("geschlossen");
            g.region = sub.join(QStringLiteral(" · "));
            g.lat = s.lat;
            g.lon = s.lon;
            res.append(g);
        }
        m_geoResults = res;
        m_pendingFav = -1; // the fuel list replaced the search results
        if (!st.isEmpty() && st.first().price > 0) QSettings().setValue(QStringLiteral("fuel/lastPrice"), st.first().price);
        if (!err.isEmpty()) appendLog(QStringLiteral("Tanken: ") + err);
        else appendLog(QStringLiteral("Tanken: %1 Tankstellen gefunden").arg(st.size()));
        m_screen.setSearchResults(res, false, err.isEmpty() ? QStringLiteral("Keine Tankstelle gefunden") : err);
        if (m_fuelForBanner) {
            m_fuelForBanner = false;
            const double km = m_exlap.rangeKm();
            const QString head = m_exlap.fuelWarning() ? QStringLiteral("Tankwarnung vom Auto")
                               : km >= 0 ? QStringLiteral("Tank: noch %1%2 km").arg(m_exlap.rangeEstimated() ? QStringLiteral("ca. ") : QString()).arg(qRound(km))
                                         : QStringLiteral("Tank fast leer (%1 %)").arg(qRound(m_exlap.tankPercent()));
            m_screen.showNotification(QStringLiteral("Tanken"), head,
                                      st.isEmpty() ? QStringLiteral("Antippen: Tankstellen") 
                                                   : QStringLiteral("%1 (%2) – antippen").arg(res.first().title, FuelPrices::fuelName(type)),
                                      QStringLiteral("fuel"));
        }
    });
    connect(&m_screen, &CarScreen::navVia, this, [this](int i) {
        if (i < 0 || i >= m_geoResults.size()) return;
        const GeoResult g = m_geoResults[i];
        appendLog(QStringLiteral("Tanken: als Zwischenstopp"));
        if (m_ownNavEnabled) m_ownNav.setWaypoint(g.title, g.lat, g.lon);
        else m_nav.showPoi(g.title, g.lat, g.lon); // Pure Maps: shown there
    });
    connect(&m_screen, &CarScreen::bannerAction, this, [this](const QString &a) {
        if (a != QLatin1String("commute") || m_commute.isEmpty() || m_ownNav.active()) return;
        const QString name = m_commute.value(QStringLiteral("name")).toString();
        appendLog(QStringLiteral("Pendel-Vorschlag angenommen"));
        m_ownNav.setDestination(name, m_commute.value(QStringLiteral("lat")).toDouble(), m_commute.value(QStringLiteral("lon")).toDouble());
        m_tripLog.destination(name);
        if (m_carFix.valid) m_ownNav.updatePosition(m_carFix.lat, m_carFix.lon, -1, -1);
    });
    connect(&m_screen, &CarScreen::navSaveDest, this, [this]() {
        if (addCurrentDestinationAsFavorite()) {
            appendLog(QStringLiteral("Navigation: aktuelles Ziel als Favorit gemerkt"));
            m_screen.showNotification(QStringLiteral("Navigation"), QStringLiteral("Ziel gemerkt"),
                                      QStringLiteral("Am Telefon unter SailAuto → Ziele umbenennen"));
        }
    });
    connect(&m_screen, &CarScreen::navFavorite, this, [this](int i) {
        const QVariantList fl = favorites();
        if (i < 0 || i >= fl.size()) return;
        const QVariantMap f = fl[i].toMap();
        const double lat = f.value(QStringLiteral("lat")).toDouble(), lon = f.value(QStringLiteral("lon")).toDouble();
        const QString name = f.value(QStringLiteral("name")).toString();
        appendLog(QStringLiteral("Navigation: Favorit gewählt"));
        if (lat != 0 && lon != 0 && m_ownNavEnabled) { // known place: straight to the route
            m_screen.closeNavChooser();
            m_ownNav.setDestination(name, lat, lon);
            m_tripLog.destination(name);
            if (m_parked.valid && !m_carFix.valid && !m_phonePosLogged)
                m_ownNav.updatePosition(m_parked.lat, m_parked.lon, -1, -1);
            return;
        }
        onNavSearch(f.value(QStringLiteral("address")).toString());
        m_pendingFav = i; // the picked search result gives it coordinates for next time
    });
    connect(&m_screen, &CarScreen::navPick, this, [this](int i) {
        if (i < 0 || i >= m_geoResults.size()) return;
        const GeoResult g = m_geoResults[i];
        if (m_pendingFav >= 0) {
            QVariantList fl = favorites();
            if (m_pendingFav < fl.size()) {
                QVariantMap f = fl[m_pendingFav].toMap();
                f.insert(QStringLiteral("lat"), g.lat);
                f.insert(QStringLiteral("lon"), g.lon);
                fl[m_pendingFav] = f;
                saveFavorites(fl);
            }
            m_pendingFav = -1;
        }
        if (m_ownNavEnabled) {
            m_ownNav.setDestination(g.title, g.lat, g.lon);
            m_tripLog.destination(g.title);
            if (m_parked.valid && !m_carFix.valid && !m_phonePosLogged) // no live position yet
                m_ownNav.updatePosition(m_parked.lat, m_parked.lon, -1, -1);
            return;
        }
        if (m_nav.state().app) {
            m_nav.showPoi(g.title, g.lat, g.lon);
            return;
        }
        m_pendingPoi = g;
        QString err;
        if (m_apps.launch(QStringLiteral("harbour-pure-maps"), &err) == AppCatalog::Failed)
            appendLog(QStringLiteral("Navigation: Pure Maps nicht startbar (%1)").arg(err));
    });
    connect(&m_screen, &CarScreen::musicListRequested, this, [this]() { showBrowseRoot(); });
    // Playback over: offer what is next (other episodes, sources, other apps)
    connect(&m_mpris, &MprisClient::finished, this, [this]() {
        if (!m_session || m_calls.call().state != CallInfo::None) return;
        appendLog(QStringLiteral("Musik: Wiedergabe zu Ende, zeige Auswahl"));
        if (m_items.size() > 0 && !m_itemStack.isEmpty() && m_items.first().kind == QLatin1String("episode")) {
            showItems(m_items, false); // back to the episode list of this podcast
        } else {
            showBrowseRoot();
        }
        if (m_screen.currentPage() == 0 /* Home */ || m_screen.currentPage() == 2 /* Music */) m_screen.showMusic();
        else m_screen.showNotification(QStringLiteral("Musik"), QStringLiteral("Wiedergabe zu Ende"), QStringLiteral("Auswahl unter Musik"));
    });
    connect(&m_screen, &CarScreen::musicListPicked, this, &Controller::onBrowsePick);
    connect(&m_screen, &CarScreen::musicListBack, this, [this]() {
        if (m_itemStack.isEmpty()) { m_screen.closeMusicList(); return; }
        m_items = m_itemStack.takeLast();
        showItems(m_items, false);
    });
    connect(&m_screen, &CarScreen::radioSearch, this, [this](const QString &t) {
        if (m_kbForTuneBridge) {
            m_kbForTuneBridge = false;
            tuneBridgeSearch(t);
            return;
        }
        showItems({{QStringLiteral("none"), QString(), QStringLiteral("Suche läuft"), QString()}}, true);
        m_own.searchStations(t);
    });
    connect(&m_own, &OwnPlayer::log, this, &Controller::appendLog);
    connect(&m_appSources, &AppSources::log, this, &Controller::appendLog);
    connect(&m_tripLog, &TripLog::log, this, &Controller::appendLog);
    connect(&m_tripLog, &TripLog::changed, this, &Controller::tripsChanged);
    connect(&m_tripLog, &TripLog::changed, this, &Controller::refreshTripStats);
    QTimer::singleShot(0, this, &Controller::refreshTripStats);
    m_carDataTimer.setInterval(20000);
    auto feedTrip = [this]() {
        if (!m_session || !m_exlap.active()) return;
        m_tripLog.carData(m_exlap.consumptionSinceStart(), m_exlap.tankPercent(), m_exlap.odometerKm(),
                          m_exlap.outsideTemp(), m_exlap.consumption(), m_exlap.speedKmh());
        const Exlap::DriveStats d = m_exlap.driveStats();
        m_tripLog.driving(d.hardBrakes, d.hardAccels, d.kickdowns, d.maxLatG);
    };
    connect(&m_carDataTimer, &QTimer::timeout, this, feedTrip);
    connect(&m_exlap, &Exlap::changed, this, feedTrip);
    m_carDataTimer.start();
    connect(&m_appSources, &AppSources::podcastsLoaded, this, [this]() {
        m_pcLenTitle.clear(); // look the playing episode up again
        if (m_pcLookupOnly) { // loaded only for the episode length: show nothing
            m_pcLookupOnly = false;
            pushNowPlaying();
            return;
        }
        m_pcListClock.start();
        const QVector<BrowseItem> items = podcastRootItems();
        m_items = items;
        showItems(items, false);
    });
    connect(&m_own, &OwnPlayer::stationsFound, this, [this](const QVector<RadioStation> &st, const QString &err) {
        m_stations = st;
        m_stationsSource = QStringLiteral("Radio");
        QVector<BrowseItem> items;
        if (!err.isEmpty()) items.append({QStringLiteral("none"), QString(), QStringLiteral("Senderliste nicht erreichbar"), err});
        else if (st.isEmpty()) items.append({QStringLiteral("none"), QString(), QStringLiteral("Keine Sender gefunden"), QString()});
        for (int i = 0; i < st.size(); ++i)
            items.append({QStringLiteral("station"), QString::number(i), st[i].name, st[i].info});
        // replaces the "Suche läuft" entry
        m_items = items;
        showItems(items, false);
    });
    connect(&m_screen, &CarScreen::navStart, &m_nav, &PureMapsClient::startNavigation);
    connect(&m_screen, &CarScreen::navStop, this, [this]() {
        if (m_ownNav.active()) m_ownNav.stop(); else m_nav.stopNavigation();
    });
    m_ownNavEnabled = QSettings().value(QStringLiteral("nav/own"), true).toBool();
    connect(&m_ownNav, &Navigator::log, this, &Controller::appendLog);
    connect(&m_ownNav, &Navigator::arrived, this, [this]() { showTripSummary(QStringLiteral("Ziel erreicht")); });
    connect(&m_ownNav, &Navigator::changed, this, &Controller::pushNav);
    connect(&m_ownNav, &Navigator::routeChanged, this, [this]() {
        m_map.setRoute(m_ownNav.shape());
        m_traffic.setRoute(m_ownNav.active() ? m_ownNav.shape() : QVector<QPointF>());
        m_speedLimit.setRoute(m_ownNav.active() ? m_ownNav.shape() : QVector<QPointF>());
        if (m_ownNav.active() && m_mapEnabled) m_map.prefetchRoute(m_ownNav.shape());
        if (!m_ownNav.active()) m_trafficAnnounced.clear();
        QTimer::singleShot(3000, this, &Controller::updateRouteWeather); // after the first position on it
    });
    connect(&m_traffic, &TrafficService::changed, this, &Controller::pushTraffic);
    connect(&m_traffic, &TrafficService::log, this, &Controller::appendLog);
    connect(&m_speedLimit, &SpeedLimit::log, this, &Controller::appendLog);
    connect(&m_screen, &CarScreen::gpuStatus, this, &Controller::appendLog);
    connect(&m_speedLimit, &SpeedLimit::limitChanged, this, [this](int kmh) { m_map.setSpeedLimit(kmh); });
    connect(&m_nav, &PureMapsClient::changed, this, [this]() {
        const NavState &n = m_nav.state();
        if (!m_ownNav.active()) m_screen.setNav(n, m_nav.icon(n.icon, 256));
        if (n.app && !m_pendingPoi.title.isEmpty()) {
            const GeoResult g = m_pendingPoi;
            m_pendingPoi = GeoResult();
            QTimer::singleShot(1500, this, [this, g]() { m_nav.showPoi(g.title, g.lat, g.lon); });
        }
        if (n.app && !m_pendingSearch.isEmpty()) {
            const QString t = m_pendingSearch;
            m_pendingSearch.clear();
            QTimer::singleShot(1500, this, [this, t]() { m_nav.search(t); }); // let its UI come up
        }
    });
    connect(&m_phoneStatus, &PhoneStatus::changed, this, [this]() { m_screen.setPhoneState(m_phoneStatus.state()); });
    connect(&m_phoneStatus, &PhoneStatus::log, this, &Controller::appendLog);
    connect(&m_mpris, &MprisClient::changed, this, [this]() {
        if (m_mpris.showingPreferred()) m_screen.hideLoading();
        pushNowPlaying();
    });
    connect(&m_screen, &CarScreen::mediaCommand, this, &Controller::onMediaCommand);
    connect(&m_screen, &CarScreen::mediaSeek, &m_mpris, &MprisClient::seekToFraction);
    connect(&m_router, &AudioRouter::chunk, this, &Controller::onPhoneAudio);
    m_soundToCar = QSettings().value(QStringLiteral("soundToCar"), true).toBool();
    m_autostart = QSettings().value(QStringLiteral("autostart"), false).toBool();
    m_notifyToCar = QSettings().value(QStringLiteral("notifyToCar"), true).toBool();
    refreshCarSettings();
    // Repair a phone left silent by an older version or a crash.
    QTimer::singleShot(1500, this, [this]() { if (!m_router.running() && !m_session) m_router.repairSilentStreams(); });
    {
        QSettings st;
        m_parked.valid = st.value(QStringLiteral("parked/valid"), false).toBool();
        m_parked.lat = st.value(QStringLiteral("parked/lat")).toDouble();
        m_parked.lon = st.value(QStringLiteral("parked/lon")).toDouble();
        m_parked.acc = st.value(QStringLiteral("parked/accuracy"), -1).toDouble();
        m_parked.time = st.value(QStringLiteral("parked/time")).toDateTime();
    }
    connect(&m_notify, &NotificationWatcher::log, this, &Controller::appendLog);
    connect(&m_notify, &NotificationWatcher::notification, this,
            [this](const QString &app, const QString &title, const QString &body, const QString &category) {
        if (app.contains(QStringLiteral("sailauto"), Qt::CaseInsensitive)) return;
        // Log only who and how long: the log may be shared for diagnosis.
        // Some apps send an account (mail address) or a number as their name.
        QString who = app;
        if (who.contains(QLatin1Char('@'))) who = QStringLiteral("E-Mail-Konto");
        else if (who.contains(QRegularExpression(QStringLiteral("\\d{4,}")))) who = QStringLiteral("(Name mit Nummer ausgeblendet)");
        appendLog(QStringLiteral("Benachrichtigung: %1%2 (Titel %3 Zeichen, Text %4 Zeichen)")
                      .arg(who, category.isEmpty() ? QString() : QStringLiteral(" [") + category + QLatin1Char(']'))
                      .arg(title.size()).arg(body.size()));
        CarScreen::Note n;
        n.id = ++m_noteSeq;
        n.app = app;
        n.title = title;
        n.body = body;
        n.time = QDateTime::currentDateTime();
        n.number = smsNumberFor(app, title, category);
        m_notes.prepend(n);
        while (m_notes.size() > 50) m_notes.removeLast();
        pushNotes();
        m_screen.showNotification(app, title, body, QStringLiteral("note:%1").arg(n.id));
        if (readAloudOn()) {
            m_unread.append({app, title, body});
            while (m_unread.size() > 20) m_unread.removeFirst();
            updateUnreadUi();
        }
    });
    connect(&m_speaker, &Speaker::log, this, &Controller::appendLog);
    connect(&m_speaker, &Speaker::started, this, [this]() {
        // music off while reading, back afterwards
        m_readPausedMusic = m_mpris.playing();
        if (m_readPausedMusic) m_mpris.pause();
        updateUnreadUi();
    });
    connect(&m_speaker, &Speaker::finished, this, [this]() {
        if (m_readPausedMusic) {
            m_readPausedMusic = false;
            QTimer::singleShot(600, this, [this]() { m_mpris.play(); });
        }
        updateUnreadUi();
    });
    connect(&m_screen, &CarScreen::readRequested, this, &Controller::readUnread);
    // Video test app (Piped)
    connect(&m_piped, &PipedClient::log, this, &Controller::appendLog);
    connect(&m_video, &VideoPlayer::log, this, &Controller::appendLog);
    loadVideoLibrary();
    connect(&m_ytdlp, &YtDlp::log, this, &Controller::appendLog);
    connect(&m_ytdlp, &YtDlp::versionKnown, this, &Controller::ytDlpInfoChanged);
    connect(&m_piped, &PipedClient::listReady, this, [this](const QVector<VideoItem> &items, const QString &err) { onVideoList(items, err, false); });
    connect(&m_ytdlp, &YtDlp::listReady, this, [this](const QVector<VideoItem> &items, const QString &err) { onVideoList(items, err, true); });
    connect(&m_ytdlp, &YtDlp::streamReady, this, [this](const VideoStream &st, const QString &err) { onVideoStream(st, err, true); });
    connect(&m_piped, &PipedClient::thumbnailReady, this, &Controller::pushVideoThumbs);
    connect(&m_screen, &CarScreen::videoSearch, this, [this](const QString &t) {
        m_videoSource = 0;
        m_videoLastSearch = t;
        m_videoLastPlaylist.clear();
        m_videoListTriedPiped = false;
        if (ytDlpFirst()) m_ytdlp.search(t);
        else m_piped.search(t);
    });
    connect(&m_screen, &CarScreen::videoOpen, this, [this](const QString &id, const QString &title) {
        int i = 0;
        while (i < m_videoItems.size() && m_videoItems[i].id != id) ++i;
        VideoItem v;
        if (i < m_videoItems.size()) v = m_videoItems[i];
        v.id = id;
        if (v.title.isEmpty()) v.title = title;
        // Favourites and playlists play through: the next one follows
        if (m_videoSource == 1 || m_videoSource == 3 || m_videoSource == 4) {
            m_videoQueue = m_videoItems;
            m_videoQueuePos = i < m_videoItems.size() ? i : -1;
        } else {
            m_videoQueue.clear();
            m_videoQueuePos = -1;
        }
        playVideoItem(v);
    });
    connect(&m_piped, &PipedClient::streamReady, this, [this](const VideoStream &st, const QString &err) { onVideoStream(st, err, false); });
    connect(&m_video, &VideoPlayer::stateChanged, this, &Controller::pushVideoState);
    connect(&m_video, &VideoPlayer::error, this, [this](const QString &e) {
        // split picture/sound addresses from yt-dlp often get 403 later on: once more as one stream
        if (m_videoSwitching) { // the smaller one is on its way already
            m_videoAsk.start();
            return;
        }
        if (!m_videoTriedSingle && !m_videoCurrent.id.isEmpty() && m_ytdlp.available() && videoWay() != 1) {
            m_videoTriedSingle = true;
            appendLog(QStringLiteral("Video: abgebrochen (%1), versuche ein einfaches Format (360p, ein Stream)").arg(e));
            m_videoAsk.start();
            m_ytdlp.stream(m_videoCurrent, true);
            return;
        }
        if (videoSmaller(QStringLiteral("abgebrochen"))) return;
        m_screen.showNotification(QStringLiteral("Video"), QStringLiteral("Wiedergabe abgebrochen"), e, QStringLiteral("none"));
        m_screen.closeVideoPlayer();
        pushVideoState();
    });
    connect(&m_video, &VideoPlayer::finished, this, [this]() {
        m_videoSwitching = false;
        if (m_videoQueuePos >= 0 && m_videoQueuePos + 1 < m_videoQueue.size()) { // next in the list
            ++m_videoQueuePos;
            playVideoItem(m_videoQueue[m_videoQueuePos]);
            return;
        }
        m_screen.closeVideoPlayer();
        pushVideoState();
    });
    connect(&m_screen, &CarScreen::videoCommand, this, [this](const QString &cmd) {
        if (cmd == QLatin1String("trending")) {
            m_videoSource = 0;
            m_videoLastSearch.clear();
            m_videoLastPlaylist.clear();
            if (videoWay() == 2) {
                m_screen.setVideoList({}, QStringLiteral("Trends gibt es nur über Piped.\nSuchen geht über yt-dlp."), false);
            } else {
                m_screen.setVideoList({}, QString(), true);
                m_piped.trending(QStringLiteral("AT"));
            }
        } else if (cmd == QLatin1String("favorites") || cmd == QLatin1String("lists")) {
            m_videoSource = cmd == QLatin1String("favorites") ? 1 : 2;
            showVideoSource();
        } else if (cmd.startsWith(QStringLiteral("list:pl:"))) {
            m_videoSource = 3;
            m_videoListName = cmd.mid(8);
            showVideoSource();
        } else if (cmd.startsWith(QStringLiteral("list:yt:"))) {
            m_videoSource = 4;
            m_videoLastSearch.clear();
            m_videoLastPlaylist = cmd.mid(8);
            m_videoListTriedPiped = false;
            m_screen.setVideoList({}, QString(), true);
            if (ytDlpFirst()) m_ytdlp.playlist(m_videoLastPlaylist);
            else m_piped.playlist(m_videoLastPlaylist);
        } else if (cmd.startsWith(QStringLiteral("plsearch:"))) {
            m_videoSource = 5;
            m_videoLastSearch.clear();
            m_videoLastPlaylist.clear();
            if (videoWay() == 2) {
                m_screen.setVideoList({}, QStringLiteral("Playlists suchen geht nur über Piped."), false);
            } else {
                m_screen.setVideoList({}, QString(), true);
                m_piped.searchPlaylists(cmd.mid(9));
            }
        } else if (cmd == QLatin1String("next")) {
            if (m_videoQueuePos >= 0 && m_videoQueuePos + 1 < m_videoQueue.size()) playVideoItem(m_videoQueue[++m_videoQueuePos]);
        } else if (cmd == QLatin1String("fav")) {
            if (!m_videoCurrent.id.isEmpty()) {
                int i = 0;
                while (i < m_videoFavs.size() && m_videoFavs[i].id != m_videoCurrent.id) ++i;
                if (i < m_videoFavs.size()) m_videoFavs.remove(i);
                else m_videoFavs.prepend(m_videoCurrent);
                saveVideoLibrary();
                if (m_videoSource == 1) showVideoSource();
            }
        } else if (cmd.startsWith(QStringLiteral("addto:")) || cmd.startsWith(QStringLiteral("newlist:"))) {
            const bool create = cmd.startsWith(QStringLiteral("newlist:"));
            const QString name = cmd.mid(create ? 8 : 6).trimmed().left(40);
            if (!m_videoCurrent.id.isEmpty() && !name.isEmpty()) {
                int l = 0;
                while (l < m_videoLists.size() && m_videoLists[l].first != name) ++l;
                if (l == m_videoLists.size()) m_videoLists.append(qMakePair(name, QVector<VideoItem>()));
                QVector<VideoItem> &items = m_videoLists[l].second;
                int i = 0;
                while (i < items.size() && items[i].id != m_videoCurrent.id) ++i;
                if (i < items.size() && !create) items.remove(i); // tapped again: out of the list
                else if (i == items.size()) items.append(m_videoCurrent);
                auto entry = m_videoLists.takeAt(l);
                if (!entry.second.isEmpty()) m_videoLists.prepend(entry); // an emptied list goes away
                saveVideoLibrary();
                if (m_videoSource == 2 || m_videoSource == 3) showVideoSource();
            }
        } else if (cmd == QLatin1String("toggle")) {
            if (m_video.playing()) m_video.pause();
            else if (standing()) {
                if (m_mpris.playing()) m_mpris.pause();
                m_video.resume();
            }
            m_videoHeld = false; // the driver decided
            m_videoCarBreak = false;
        } else if (cmd == QLatin1String("pause")) {
            m_video.pause();
            m_videoHeld = false;
        } else if (cmd == QLatin1String("fill")) {
            m_video.setFill(!m_video.fill());
        } else if (cmd == QLatin1String("back") || cmd == QLatin1String("fwd")) {
            m_video.seekBy(cmd == QLatin1String("fwd") ? 10 : -10);
        } else if (cmd.startsWith(QStringLiteral("seekto:"))) {
            if (m_video.durationMs() > 0)
                m_video.seekTo(qint64(cmd.mid(7).toDouble() * m_video.durationMs()));
        } else if (cmd == QLatin1String("delay+") || cmd == QLatin1String("delay-")) {
            m_video.setDelayMs(m_video.delayMs() + (cmd == QLatin1String("delay+") ? 50 : -50));
        } else if (cmd == QLatin1String("close")) {
            m_video.stop();
            m_videoAsk.invalidate(); // an address still on its way is not wanted any more
            m_videoSwitching = false;
        }
        pushVideoState();
    });
    // Notification history: open, read aloud, quick reply (SMS), call back
    connect(&m_sms, &SmsSender::log, this, &Controller::appendLog);
    connect(&m_screen, &CarScreen::noteOpened, this, [this](int id) {
        CarScreen::Note *n = findNote(id);
        if (!n || n->read) return;
        n->read = true;
        for (int i = 0; i < m_unread.size(); ++i)
            if (m_unread[i].title == n->title && m_unread[i].body == n->body) { m_unread.remove(i); break; }
        updateUnreadUi();
        pushNotes();
    });
    connect(&m_screen, &CarScreen::noteSpeak, this, [this](int id) {
        const CarScreen::Note *n = findNote(id);
        if (!n || !readAloudOn()) return;
        if (m_speaker.busy()) m_speaker.stop();
        m_speaker.say({QStringLiteral("%1. %2. %3").arg(n->app, n->title, n->body.left(600))});
    });
    connect(&m_screen, &CarScreen::noteCall, this, [this](int id) {
        const CarScreen::Note *n = findNote(id);
        if (n && !n->number.isEmpty()) m_calls.dial(n->number, n->title);
    });
    connect(&m_screen, &CarScreen::notesCleared, this, [this]() {
        m_notes.clear();
        m_unread.clear();
        updateUnreadUi();
        pushNotes();
    });
    connect(&m_screen, &CarScreen::noteReply, this, [this](int id, const QString &text) {
        CarScreen::Note *n = findNote(id);
        if (!n || n->number.isEmpty()) return;
        if (m_sms.busy()) { // one reply at a time: done() carries no id, the other reply would take this result
            n->status = QStringLiteral("Nicht gesendet: eine andere Antwort wird noch gesendet");
            pushNotes();
            m_screen.showNotification(QStringLiteral("SMS"), QStringLiteral("Antwort nicht gesendet"),
                                      QStringLiteral("Eine andere Antwort wird noch gesendet – gleich nochmal versuchen."), QStringLiteral("none"));
            return;
        }
        n->status = QStringLiteral("Wird gesendet: „%1“").arg(text);
        pushNotes();
        const QString number = n->number;
        const int noteId = id;
        // done() may come at once (no SIM account) or later; the note is found again by id
        QObject *once = new QObject(this);
        connect(&m_sms, &SmsSender::done, once, [this, once, noteId, text](const QString &, bool ok, const QString &err) {
            once->deleteLater();
            CarScreen::Note *x = findNote(noteId);
            if (x) {
                x->status = ok ? QStringLiteral("Gesendet %1: „%2“").arg(QTime::currentTime().toString(QStringLiteral("HH:mm")), text)
                               : QStringLiteral("Nicht gesendet: %1").arg(err);
                pushNotes();
            }
            m_screen.showNotification(QStringLiteral("SMS"), ok ? QStringLiteral("Antwort gesendet") : QStringLiteral("Antwort nicht gesendet"),
                                      ok ? text : err, QStringLiteral("none"));
        });
        m_sms.send(number, text);
    });
    connect(&m_screen, &CarScreen::readOne, this, [this](const QString &app, const QString &title, const QString &body) {
        if (!readAloudOn()) return;
        m_speaker.say({QStringLiteral("%1. %2. %3").arg(app, title, body.left(400))});
        for (int i = 0; i < m_unread.size(); ++i) // read: not unread any more
            if (m_unread[i].title == title && m_unread[i].body == body) { m_unread.remove(i); break; }
        updateUnreadUi();
    });
    // A running app follows the autostart watcher too (car came back while open).
    m_lastCarSeen = QFileInfo(QStringLiteral("/run/harbour-sailauto/car")).lastModified();
    m_carPoll.setInterval(2000);
    connect(&m_carPoll, &QTimer::timeout, this, &Controller::checkCarSignal);
    if (m_autostart) m_carPoll.start();
    connect(&m_screen, &CarScreen::tapped, this, [this](const QString &w) {
        appendLog(QStringLiteral("Auto-Display: ") + w);
        // Music page play button = media sound test.
        if (w == QLatin1String("Play")) soundTest(QStringLiteral("media"));
        else if (w == QLatin1String("Pause")) stopSoundTest();
    });
    m_usbRetry.setInterval(2000);
    connect(&m_usbRetry, &QTimer::timeout, this, &Controller::tryOpenUsb);
    m_holdTimer.setSingleShot(true);
    m_holdTimer.setInterval(600);
    connect(&m_holdTimer, &QTimer::timeout, this, [this]() {
        if (m_heldKey == 87 || m_heldKey == 88) startSeeking(m_heldKey == 87 ? 1 : -1);
    });
    m_seekTimer.setInterval(500);
    connect(&m_seekTimer, &QTimer::timeout, this, [this]() {
        // Safety net in case the release never arrives: stop after 60 s.
        if (!m_seekDir || !m_session || ++m_seekSteps > 120) {
            m_seekTimer.stop();
            m_seekDir = 0;
            m_heldKey = 0;
            return;
        }
        m_mpris.seek(m_seekDir * 10000);
    });
    // The car only starts Android Auto on a freshly enumerated device. After
    // a dropped session it stays silent on the old one, so "re-plug" the cable.
    m_usbKick.setSingleShot(true);
    m_usbKick.setInterval(12000);
    connect(&m_usbKick, &QTimer::timeout, this, [this]() {
        if (!m_session || !qobject_cast<UsbAccessoryDevice *>(m_socket.data())) return;
        if (m_session->receivedBytes() > 0) return;
        if (m_lastReplug.isValid() && m_lastReplug.elapsed() < 25000) {
            m_usbKick.start(qMax(1000, 25000 - int(m_lastReplug.elapsed())));
            return;
        }
        if (m_autoReplugs >= 3) {
            if (m_autoReplugs++ == 3)
                appendLog(QStringLiteral("USB: Auto antwortet auch nach 3x neu verbinden nicht. Kabel/Buchse prüfen, "
                                         "Android Auto im Auto-Menü wählen, oder Kabel wirklich neu einstecken."));
            return;
        }
        ++m_autoReplugs;
        appendLog(QStringLiteral("USB: Auto sendet nichts -> USB neu verbinden (wie Kabel neu einstecken, %1/3)")
                      .arg(m_autoReplugs));
        replugUsb();
    });
    setStatus(QStringLiteral("Bereit"));
    appendLog(QStringLiteral("SailAuto Version %1").arg(version()));
}

Controller::~Controller()
{
    // the socket outlives most members: its "disconnected" must not reach onSessionClosed now
    if (m_socket) m_socket->disconnect(this);
    if (m_session) { logBalance(); m_session->disconnect(this); m_session->setTrace(nullptr); }
    m_router.stop();
    delete m_trace;
    if (m_usbWanted && m_aoaRequested) requestAoa(QStringLiteral("off"));
    m_encoder.stop();
}

static bool hasCert(const QString &dir)
{
    return !dir.isEmpty() && QFile::exists(dir + QStringLiteral("/cert.pem")) && QFile::exists(dir + QStringLiteral("/key.pem"));
}

QString Controller::certSourceDir() const
{
    if (hasCert(m_certDir)) return m_certDir;
    if (hasCert(m_certBackupDir)) return m_certBackupDir;
    return m_certDir; // none: self-signed developer certificate
}

// The car only accepts a phone certificate signed for Android Auto. Without
// one (or with one it refuses) it ends the session right after TLS, before
// any picture - so say it on the phone: banner + line on the main page.
void Controller::certRejected()
{
    const bool own = customCert();
    const QString summary = own ? QStringLiteral("SailAuto: Zertifikat abgelehnt")
                                : QStringLiteral("SailAuto: Zertifikat fehlt");
    const QString body = own
        ? QStringLiteral("Das Auto lehnt cert.pem/key.pem ab (abgelaufen oder falsch?).")
        : QStringLiteral("cert.pem und key.pem nach Dokumente/SailAuto kopieren, dann neu verbinden.");
    if (m_certWarning != body) {
        m_certWarning = body;
        emit certWarningChanged();
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_certNotifiedMs && now - m_certNotifiedMs < 10 * 60 * 1000) return; // the car retries every few s
    m_certNotifiedMs = now;
    notifyPhone(summary, body);
    appendLog(QStringLiteral("Hinweis am Telefon: ") + summary);
}

// Sailfish notification with a popup banner (lipstick shows the preview hints)
void Controller::notifyPhone(const QString &summary, const QString &body)
{
    QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"),
                                                    QStringLiteral("/org/freedesktop/Notifications"),
                                                    QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    QVariantMap hints;
    hints.insert(QStringLiteral("x-nemo-preview-summary"), summary);
    hints.insert(QStringLiteral("x-nemo-preview-body"), body);
    hints.insert(QStringLiteral("urgency"), QVariant::fromValue<uchar>(2));
    m << QStringLiteral("SailAuto") << uint(0) << QStringLiteral("icon-lock-warning") << summary << body << QStringList()
      << hints << int(-1);
    QDBusConnection::sessionBus().asyncCall(m);
}

bool Controller::customCert() const
{
    return hasCert(certSourceDir());
}

QStringList Controller::addresses() const
{
    QStringList out;
    for (const QHostAddress &a : QNetworkInterface::allAddresses())
        if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback())
            out << a.toString();
    return out;
}

bool Controller::startListening()
{
    if (m_server.isListening()) return true;
    if (!m_server.listen(QHostAddress::AnyIPv4, static_cast<quint16>(m_port))) {
        appendLog(QStringLiteral("Port %1 nicht verfügbar: %2").arg(m_port).arg(m_server.errorString()));
        return false;
    }
    appendLog(QStringLiteral("Warte auf Head Unit auf %1:%2").arg(addresses().join(QStringLiteral(", "))).arg(m_port));
    setStatus(QStringLiteral("Warte auf Head Unit"));
    emit listeningChanged();
    return true;
}

void Controller::stopListening()
{
    disconnectHeadUnit();
    m_server.close();
    setStatus(QStringLiteral("Bereit"));
    emit listeningChanged();
}

void Controller::disconnectHeadUnit()
{
    if (m_session) m_session->requestShutdown();
}

void Controller::setSoundToCar(bool on)
{
    if (on == m_soundToCar) return;
    m_soundToCar = on;
    QSettings().setValue(QStringLiteral("soundToCar"), on);
    emit soundToCarChanged();
    if (on && m_session && m_encoder.running()) startRouter();
    else if (!on) stopRouter();
}

void Controller::startRouter()
{
    if (!m_soundToCar || m_router.running() || !m_session) return;
    if (m_session->audioChannel(3) < 0) return; // audioReady() starts us later
    QString err;
    if (!m_router.start(&err)) appendLog(QStringLiteral("Ton ins Auto nicht möglich: ") + err);
}

void Controller::stopRouter()
{
    stopCarAudio(QStringLiteral("Ton-Umleitung aus"));
    m_router.stop();
}

void Controller::stopCarAudio(const QString &why, bool releaseFocus)
{
    if (!m_carAudioOn) return;
    m_carAudioOn = false;
    if (m_session) {
        m_session->stopAudio(m_carAudioChannel);
        // During a short interruption keep the focus: the car then gives it back (GAIN)
        if (releaseFocus) m_session->requestAudioFocus(4 /*RELEASE*/);
    }
    appendLog(QStringLiteral("Ton: Stream ans Auto beendet (%1), %2 s gesendet%3")
                  .arg(why).arg(double(m_carFrames) / AudioRouter::Rate, 0, 'f', 1)
                  .arg(m_droppedChunks ? QStringLiteral(", %1 Pakete verworfen").arg(m_droppedChunks) : QString()));
}

void Controller::onPhoneAudio(const QByteArray &pcm)
{
    if (!m_session || m_audioTest.running()) return;
    if (callBlocksAudio()) return; // ringing or talking: the car's phone has the speakers
    if (m_pausedForFocus) {
        // Paused for the car (announcement): keep quiet (the player needs a
        // moment to stop, its state comes by polling). Once the music plays
        // again (user) or after 2 min without "back" from the car, carry on.
        const qint64 since = m_pausedForFocusClock.isValid() ? m_pausedForFocusClock.elapsed() : 0;
        if (since < 4000 || (!m_mpris.playing() && since < 120000)) return;
    }
    if (m_pausedForFocus) {
        m_pausedForFocus = 0; // the user started the music again, or the car never said "back"
        appendLog(QStringLiteral("Ton: wieder ans Auto"));
    }
    const qint16 *s = reinterpret_cast<const qint16 *>(pcm.constData());
    const int samples = pcm.size() / 2;
    int peak = 0;
    for (int i = 0; i < samples; ++i) peak = qMax(peak, qAbs(static_cast<int>(s[i])));
    const bool loud = peak > 64;

    if (!m_carAudioOn) {
        if (!loud) return;
        m_carAudioChannel = m_session->audioChannel(3);
        if (m_carAudioChannel < 0) return;
        m_session->requestAudioFocus(1 /*GAIN*/);
        if (!m_session->startAudio(m_carAudioChannel)) return;
        m_carAudioOn = true;
        m_carFrames = 0;
        m_silentMs = 0;
        m_droppedChunks = 0;
        appendLog(QStringLiteral("Ton: Telefon spielt etwas ab (Spitze %1 von 32767) -> Stream ans Auto (Kanal %2)")
                      .arg(peak).arg(m_carAudioChannel));
        m_router.dumpNow(QStringLiteral("bei Tonbeginn"));
    }
    const int frames = samples / AudioRouter::Channels;
    if (m_session->canSendAudio(m_carAudioChannel)) {
        m_session->sendAudio(m_carAudioChannel, pcm, static_cast<quint64>(m_carFrames * 1000000 / AudioRouter::Rate));
    } else if (++m_droppedChunks == 50) {
        appendLog(QStringLiteral("Ton: Auto bestätigt Audiopakete zu langsam, verwerfe welche"));
    }
    m_carFrames += frames;
    m_silentMs = loud ? 0 : m_silentMs + frames * 1000 / AudioRouter::Rate;
    // Every 60 s of streaming: level, to tell music from noise in the log.
    if ((m_carFrames / AudioRouter::Rate) % 60 == 0 && (m_carFrames % AudioRouter::Rate) < frames && m_carFrames >= AudioRouter::Rate)
        appendLog(QStringLiteral("Ton: läuft seit %1 s, Spitze gerade %2").arg(m_carFrames / AudioRouter::Rate).arg(peak));
    // 3 s silence: give the speakers back to the car (radio etc.).
    if (m_silentMs >= 3000) stopCarAudio(QStringLiteral("3 s Stille"));
}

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

void Controller::onCarKey(int code, bool pressed, bool longPress)
{
    // Voice key on the steering wheel: read the new notifications aloud
    if (code == 84 && readAloudOn() && QSettings().value(QStringLiteral("notify/readKey"), true).toBool()) {
        if (!pressed && !longPress) readUnread();
        return;
    }
    // CALL / ENDCALL: answer, decline, hang up.
    if ((code == 5 || code == 6) && m_calls.call().state != CallInfo::None) {
        if (!pressed) return;
        if (code == 5 && m_calls.call().state == CallInfo::Incoming) onCallAction(QStringLiteral("answer"));
        else if (code == 6) onCallAction(QStringLiteral("hangup"));
        return;
    }
    // NEXT/PREVIOUS: short press = track, hold = spool (like a car radio).
    if (code == 87 || code == 88) {
        const int dir = code == 87 ? 1 : -1;
        if (pressed) {
            if (m_heldKey == code && (longPress || m_seekDir)) {
                if (!m_seekDir) { m_holdTimer.stop(); startSeeking(dir); }
                return; // car repeats the press while held
            }
            m_heldKey = code;
            m_seekDir = 0;
            if (longPress) startSeeking(dir);
            else m_holdTimer.start();
            return;
        }
        // release
        const bool wasSeeking = m_seekDir != 0;
        m_holdTimer.stop();
        m_seekTimer.stop();
        m_seekDir = 0;
        if (m_heldKey == code && !wasSeeking) {
            if (code == 87) m_mpris.next();
            else m_mpris.previous();
        }
        m_heldKey = 0;
        return;
    }
    // MEDIA_REWIND / MEDIA_FAST_FORWARD: spool while held.
    if (code == 89 || code == 90) {
        if (pressed) {
            if (!m_seekDir) startSeeking(code == 90 ? 1 : -1);
        } else {
            m_seekTimer.stop();
            m_seekDir = 0;
        }
        return;
    }
    if (!pressed) return; // act on press, ignore release
    switch (code) {
    case 85: case 79: m_mpris.playPause(); break; // PLAY_PAUSE, HEADSETHOOK
    case 126: m_mpris.play(); break;
    case 127: m_mpris.pause(); break;
    default: break;
    }
}

void Controller::soundTest(const QString &kind)
{
    stopCarAudio(QStringLiteral("Tontest"));
    QString err;
    if (!m_audioTest.start(m_session, kind == QLatin1String("guidance") ? AudioTest::Guidance : AudioTest::Media, &err))
        appendLog(QStringLiteral("Tontest nicht möglich: ") + err);
}

void Controller::stopSoundTest()
{
    m_audioTest.stop();
}

void Controller::clearLog()
{
    m_log.clear();
    emit logChanged();
}

void Controller::onNewConnection()
{
    while (QTcpSocket *s = m_server.nextPendingConnection()) {
        if (m_session) {
            appendLog(QStringLiteral("Zweite Verbindung abgelehnt"));
            s->close();
            s->deleteLater();
            continue;
        }
        s->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        connect(s, &QTcpSocket::disconnected, this, [this]() {
            if (m_session) onSessionClosed(QStringLiteral("Verbindung getrennt"));
        });
        attachTransport(s, QStringLiteral("Head Unit verbunden: %1").arg(s->peerAddress().toString()));
    }
}

namespace {
const char kAoaRequest[] = "/run/harbour-sailauto-req/request";
const char kAoaState[] = "/run/harbour-sailauto/state";
const char kAoaLog[] = "/run/harbour-sailauto/last.log";
}

bool Controller::requestAoa(const QString &cmd)
{
    QFile f(QString::fromLatin1(kAoaRequest));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        appendLog(QStringLiteral("USB: Root-Dienst nicht erreichbar (%1). Manuell: devel-su sh "
                                 "/usr/share/harbour-sailauto/aoa-gadget.sh %2")
                      .arg(f.errorString(), cmd));
        return false;
    }
    f.write(cmd.toLatin1() + '\n');
    return true;
}

QString Controller::aoaState() const
{
    QFile f(QString::fromLatin1(kAoaState));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromLatin1(f.readAll()).trimmed();
}

bool Controller::startUsb()
{
    m_usbWanted = true;
    emit listeningChanged();
    setStatus(QStringLiteral("USB wird umgeschaltet"));
    m_aoaRequested = requestAoa(QStringLiteral("on"));
    m_aoaWait.start();
    m_aoaReported = false;
    m_autoReplugs = 0;
    m_usbStartedAt = QDateTime::currentDateTime();
    appendLog(QStringLiteral("USB: schalte auf Android-Accessory-Modus"));
    m_usbRetry.start(500);
    return true;
}

void Controller::stopUsb()
{
    const bool was = m_usbWanted;
    m_usbWanted = false;
    m_usbRetry.stop();
    m_usbKick.stop();
    if (m_session && qobject_cast<UsbAccessoryDevice *>(m_socket.data()))
        disconnectHeadUnit();
    if (was && m_aoaRequested) {
        requestAoa(QStringLiteral("off"));
        appendLog(QStringLiteral("USB: zurück auf normalen Modus"));
    }
    m_aoaRequested = false;
    emit listeningChanged();
    setStatus(listening() ? QStringLiteral("Warte auf Head Unit") : QStringLiteral("Bereit"));
}

void Controller::setAutostart(bool on)
{
    if (on == m_autostart) return;
    m_autostart = on;
    QSettings().setValue(QStringLiteral("autostart"), on);
    emit autostartChanged();
    if (on) m_carPoll.start(); else m_carPoll.stop();
    appendLog(on ? QStringLiteral("Autostart: an (Root-Dienst wird eingeschaltet)")
                 : QStringLiteral("Autostart: aus"));
    if (!requestAoa(on ? QStringLiteral("autoon") : QStringLiteral("autooff"))) return;
    QTimer::singleShot(4000, this, [this, on]() {
        QFile f(QStringLiteral("/run/harbour-sailauto/autostart"));
        const QString st = f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
        if (st == (on ? QLatin1String("on") : QLatin1String("off"))) {
            QFile c(m_certDir + QStringLiteral("/cars"));
            const QString cars = c.open(QIODevice::ReadOnly)
                ? QString::fromLatin1(c.readAll()).trimmed().replace(QLatin1Char('\n'), QLatin1Char(' ')) : QString();
            appendLog(!on ? QStringLiteral("Autostart: Root-Dienst aus")
                          : QStringLiteral("Autostart: Root-Dienst läuft. Bekannte Autos (Bluetooth): %1")
                                .arg(cars.isEmpty() ? QStringLiteral("noch keins – einmal per USB verbinden") : cars));
        } else {
            QFile l(QStringLiteral("/run/harbour-sailauto/last.log"));
            l.open(QIODevice::ReadOnly);
            appendLog(QStringLiteral("Autostart: Root-Dienst meldet \"%1\" %2").arg(st, QString::fromUtf8(l.readAll()).trimmed()));
        }
    });
}

QVariantList Controller::installedApps()
{
    m_apps.reload();
    return m_apps.model();
}

void Controller::setCarApp(const QString &id, bool on)
{
    m_apps.setSelected(id, on);
}

void Controller::pushAppsToScreen()
{
    QVector<CarScreen::CarApp> list;
    { // SailAuto's own "app": fuel prices around (first tile)
        QImage icon(96, 96, QImage::Format_ARGB32_Premultiplied);
        icon.fill(Qt::transparent);
        QPainter ip(&icon);
        ip.setRenderHint(QPainter::Antialiasing, true);
        ip.setPen(Qt::NoPen);
        ip.setBrush(QColor(0, 160, 200));
        ip.drawRoundedRect(QRectF(0, 0, 96, 96), 22, 22);
        drawMdiIcon(ip, QRectF(18, 18, 60, 60), QStringLiteral("fuel"), Qt::white);
        ip.end();
        list.append({QStringLiteral("sailauto:fuel"), QStringLiteral("Tanken"), icon, false});
    }
    { // ... and the weather app
        QImage icon(96, 96, QImage::Format_ARGB32_Premultiplied);
        icon.fill(Qt::transparent);
        QPainter ip(&icon);
        ip.setRenderHint(QPainter::Antialiasing, true);
        ip.setPen(Qt::NoPen);
        ip.setBrush(QColor(40, 110, 200));
        ip.drawRoundedRect(QRectF(0, 0, 96, 96), 22, 22);
        ip.setBrush(QColor(255, 205, 60));
        ip.drawEllipse(QPointF(38, 38), 17, 17);
        ip.setBrush(Qt::white);
        ip.drawEllipse(QRectF(30, 44, 30, 26));
        ip.drawEllipse(QRectF(46, 36, 32, 32));
        ip.drawRoundedRect(QRectF(26, 56, 56, 16), 8, 8);
        ip.end();
        list.append({QStringLiteral("sailauto:weather"), QStringLiteral("Wetter"), icon, false});
    }
    { // ... and the notification history
        QImage icon(96, 96, QImage::Format_ARGB32_Premultiplied);
        icon.fill(Qt::transparent);
        QPainter ip(&icon);
        ip.setRenderHint(QPainter::Antialiasing, true);
        ip.setPen(Qt::NoPen);
        ip.setBrush(QColor(110, 80, 200));
        ip.drawRoundedRect(QRectF(0, 0, 96, 96), 22, 22);
        drawMdiIcon(ip, QRectF(18, 18, 60, 60), QStringLiteral("bell"), Qt::white);
        ip.end();
        list.append({QStringLiteral("sailauto:notes"), QStringLiteral("Nachrichten"), icon, false});
    }
    { // ... and the car's own radio (ExLAP)
        QImage icon(96, 96, QImage::Format_ARGB32_Premultiplied);
        icon.fill(Qt::transparent);
        QPainter ip(&icon);
        ip.setRenderHint(QPainter::Antialiasing, true);
        ip.setPen(Qt::NoPen);
        ip.setBrush(QColor(230, 120, 30));
        ip.drawRoundedRect(QRectF(0, 0, 96, 96), 22, 22);
        drawMdiIcon(ip, QRectF(20, 20, 56, 56), QStringLiteral("radio"), Qt::white);
        ip.end();
        list.append({QStringLiteral("sailauto:carradio"), QStringLiteral("Autoradio"), icon, true});
    }
    { // ... and the mini games (parked only)
        QImage icon(96, 96, QImage::Format_ARGB32_Premultiplied);
        icon.fill(Qt::transparent);
        QPainter ip(&icon);
        ip.setRenderHint(QPainter::Antialiasing, true);
        ip.setPen(Qt::NoPen);
        ip.setBrush(QColor(30, 150, 110));
        ip.drawRoundedRect(QRectF(0, 0, 96, 96), 22, 22);
        ip.setPen(QPen(Qt::white, 6, Qt::SolidLine, Qt::RoundCap));
        ip.setBrush(Qt::NoBrush);
        ip.drawRoundedRect(QRectF(18, 18, 60, 60), 6, 6);
        ip.drawLine(QPointF(38, 18), QPointF(38, 58));
        ip.drawLine(QPointF(58, 78), QPointF(58, 38));
        ip.setPen(Qt::NoPen);
        ip.setBrush(QColor(255, 205, 60));
        ip.drawEllipse(QPointF(28, 68), 7, 7);
        ip.end();
        list.append({QStringLiteral("sailauto:games"), QStringLiteral("Spiele"), icon, false});
    }
    if (Services::enabled(Services::Video)) { // ... and the video test
        QImage icon(96, 96, QImage::Format_ARGB32_Premultiplied);
        icon.fill(Qt::transparent);
        QPainter ip(&icon);
        ip.setRenderHint(QPainter::Antialiasing, true);
        ip.setPen(Qt::NoPen);
        ip.setBrush(QColor(200, 40, 40));
        ip.drawRoundedRect(QRectF(0, 0, 96, 96), 22, 22);
        drawMdiIcon(ip, QRectF(22, 20, 56, 56), QStringLiteral("play"), Qt::white);
        ip.end();
        list.append({QStringLiteral("sailauto:video"), QStringLiteral("Video (Test)"), icon, false});
    }
    for (const AppEntry &a : m_apps.selected()) {
        QImage icon;
        if (!a.iconPath.isEmpty() && icon.load(a.iconPath))
            icon = icon.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        list.append({a.id, a.name, icon, a.media});
    }
    m_screen.setApps(list);
}

void Controller::setNotifyToCar(bool on)
{
    if (on == m_notifyToCar) return;
    m_notifyToCar = on;
    QSettings().setValue(QStringLiteral("notifyToCar"), on);
    emit notifyToCarChanged();
    if (!on) m_notify.stop();
    else if (m_encoder.running()) m_notify.start();
    refreshCarSettings();
}

void Controller::updateParked()
{
    // Text of notifications etc. only when standing: no restrictions, or gear P.
    m_wasStanding = standing();
    m_screen.setParked(m_wasStanding);
    if (!standing() && m_video.playing()) { // the car moves: the video stops at once
        m_video.pause();
        appendLog(QStringLiteral("Video: pausiert (Fahrt)"));
    }
}

QString Controller::parkedTime() const
{
    if (!m_parked.valid) return QString();
    const QDateTime t = m_parked.time.toLocalTime();
    return t.date() == QDate::currentDate() ? t.toString(QStringLiteral("HH:mm"))
                                            : t.toString(QStringLiteral("dd.MM. HH:mm"));
}

void Controller::onCarLocation(double lat, double lon, double acc, double bearing, double speed)
{
    m_carFixClock.start();
    m_tripLog.position(lat, lon);
    positionForNav(lat, lon, bearing, speed);
    if (m_mapEnabled) m_map.updateFix(lat, lon, bearing, speed);
    if (m_weatherEnabled) m_weather.setPosition(lat, lon);
    const bool first = !m_carFix.valid;
    m_carFix.valid = true;
    m_carFix.lat = lat;
    m_carFix.lon = lon;
    m_carFix.acc = acc;
    m_carFix.time = QDateTime::currentDateTimeUtc();
    if (first) {
        // No coordinates in the log (it may be shared for diagnosis).
        appendLog(QStringLiteral("Auto-GPS: Position empfangen (Genauigkeit %1)")
                      .arg(acc < 0 ? QStringLiteral("?") : QString::number(qRound(acc)) + QStringLiteral(" m")));
    }
    // Save now and then, so a crash or dead battery still leaves a position.
    if (first || !m_fixSaved.isValid() || m_fixSaved.elapsed() > 30000) saveParked(m_carFix, false);
}

void Controller::saveParked(const Fix &f, bool final)
{
    if (!f.valid) return;
    m_parked = f;
    if (final) m_parked.time = QDateTime::currentDateTimeUtc();
    QSettings st;
    st.setValue(QStringLiteral("parked/valid"), true);
    st.setValue(QStringLiteral("parked/lat"), m_parked.lat);
    st.setValue(QStringLiteral("parked/lon"), m_parked.lon);
    st.setValue(QStringLiteral("parked/accuracy"), m_parked.acc);
    st.setValue(QStringLiteral("parked/time"), m_parked.time);
    m_fixSaved.start();
    emit parkedChanged();
    if (final)
        appendLog(QStringLiteral("Parkplatz gemerkt (letzte Auto-Position, Genauigkeit %1)")
                      .arg(m_parked.acc < 0 ? QStringLiteral("?") : QString::number(qRound(m_parked.acc)) + QStringLiteral(" m")));
}

bool Controller::callBlocksAudio() const
{
    const CallInfo &c = m_calls.call();
    return (c.state == CallInfo::Incoming && !m_callSilenced) || c.state == CallInfo::Active
           || c.state == CallInfo::Outgoing || c.state == CallInfo::Held;
}

void Controller::onCallChanged()
{
    const CallInfo c = m_calls.call();
    const QString who = c.name.isEmpty() ? (c.number.isEmpty() ? QStringLiteral("Unbekannt") : c.number) : c.name;
    if (c.state != m_lastCall.state || c.id != m_lastCall.id) {
        static const char *names[] = {"keiner", "eingehend", "aktiv", "ausgehend", "gehalten"};
        // Log the state, not the number (the log may be shared).
        appendLog(QStringLiteral("Anruf: %1%2").arg(QLatin1String(names[c.state]))
                      .arg(c.state == CallInfo::Incoming ? (c.name.isEmpty() ? QStringLiteral(" (unbekannt)") : QStringLiteral(" (Kontakt)"))
                                                         : QString()));
    }
    if (c.state == CallInfo::Incoming && (m_lastCall.state != CallInfo::Incoming || c.id != m_lastCall.id)) {
        // New ringing call: music off, speakers free for the car's phone.
        m_callSilenced = false;
        m_callHandled = false;
        if (m_mpris.playing()) {
            m_mpris.pause();
            m_pausedForCall = true;
        }
        stopCarAudio(QStringLiteral("Anruf"));
    }
    if ((c.state == CallInfo::Active || c.state == CallInfo::Outgoing) && m_carAudioOn)
        stopCarAudio(QStringLiteral("Gespräch"));
    if (c.state == CallInfo::None && m_lastCall.state != CallInfo::None) {
        QTimer::singleShot(3000, &m_phonebook, &PhoneBook::load); // refresh "Zuletzt"
        if (m_lastCall.state == CallInfo::Incoming && !m_callHandled) {
            const QString lastWho = m_lastCall.name.isEmpty() ? m_lastCall.number : m_lastCall.name;
            m_screen.showNotification(QStringLiteral("Telefon"), QStringLiteral("Verpasster Anruf"), lastWho);
        }
        if (m_pausedForCall) {
            m_pausedForCall = false;
            QTimer::singleShot(4500, this, [this]() { m_mpris.play(); }); // after the sound redirect is back
            appendLog(QStringLiteral("Anruf vorbei: Musik läuft weiter"));
        }
        m_callSilenced = false;
    }
    Q_UNUSED(who)
    m_lastCall = c;
    m_screen.setCall(c, m_callSilenced);
    syncRouterForCall();
    updateVideoHold();
}

void Controller::syncRouterForCall()
{
    // While a call rings or runs, the phone's sound must not go to our
    // virtual car output: Sailfish would route the call audio there too
    // (silence in the car). Paused, the call goes the normal way: Bluetooth
    // hands-free of the car.
    if (callBlocksAudio()) {
        if (m_router.running()) {
            stopRouter();
            m_routerPausedForCall = true;
            const PhoneState &ps = m_phoneStatus.state();
            appendLog(ps.btConnected ? QStringLiteral("Anruf: Ton-Umleitung pausiert, Gespräch über Bluetooth (%1)").arg(ps.btDevice)
                                     : QStringLiteral("Anruf: Ton-Umleitung pausiert, aber kein Bluetooth verbunden – Gespräch am Telefon"));
        }
    } else if (m_routerPausedForCall && !m_routerRetrying) {
        // The phone needs a moment to leave call mode (it moves streams
        // around, PulseAudio may even refuse for a while): try for ~40 s
        m_routerRetrying = true;
        restartRouterAfterCall(0);
    }
}

void Controller::restartRouterAfterCall(int attempt)
{
    static const int delays[] = {3000, 3000, 4000, 5000, 10000, 15000};
    const int tries = int(sizeof(delays) / sizeof(delays[0]));
    QTimer::singleShot(delays[attempt], this, [this, attempt, tries]() {
        if (!m_session || !m_routerPausedForCall) { m_routerRetrying = false; return; }
        if (callBlocksAudio()) { m_routerRetrying = false; return; } // next call: its end tries again
        startRouter();
        if (m_router.running()) {
            m_routerPausedForCall = false;
            m_routerRetrying = false;
            appendLog(attempt == 0 ? QStringLiteral("Anruf vorbei: Ton-Umleitung wieder an")
                                   : QStringLiteral("Anruf vorbei: Ton-Umleitung wieder an (Versuch %1)").arg(attempt + 1));
            for (int ms : {3000, 8000}) QTimer::singleShot(ms, &m_router, &AudioRouter::sweep);
            return;
        }
        if (attempt + 1 < tries) {
            restartRouterAfterCall(attempt + 1);
            return;
        }
        m_routerRetrying = false;
        m_routerPausedForCall = false;
        appendLog(QStringLiteral("Anruf vorbei: Ton-Umleitung NICHT wieder an (%1 Versuche in 40 s)").arg(tries));
    });
}

void Controller::onCallAction(const QString &action)
{
    if (action == QLatin1String("answer")) {
        m_callHandled = true;
        m_calls.answer();
    } else if (action == QLatin1String("decline") || action == QLatin1String("hangup")) {
        m_callHandled = true;
        m_calls.hangup();
    } else if (action == QLatin1String("silence") || action == QLatin1String("silence_music")) {
        m_calls.silenceRingtone();
        m_callSilenced = true;
        if (action == QLatin1String("silence_music") && m_pausedForCall) {
            m_pausedForCall = false;
            m_mpris.play();
            appendLog(QStringLiteral("Anruf stumm: Musik läuft weiter"));
        }
        m_screen.setCall(m_calls.call(), true);
        syncRouterForCall();
    }
}

void Controller::repairAudio()
{
    if (m_router.running()) {
        appendLog(QStringLiteral("Ton reparieren: geht erst, wenn das Auto getrennt ist"));
        return;
    }
    const int n = m_router.repairSilentStreams();
    if (n == 0) appendLog(QStringLiteral("Ton reparieren: keine stumme Wiedergabe gefunden"));
}

void Controller::startPhonePosition()
{
    if (m_phonePos || (!m_mapEnabled && !m_weatherEnabled)) return;
    const QStringList sources = QGeoPositionInfoSource::availableSources();
    if (m_posSourceIndex == 0) appendLog(QStringLiteral("Telefon-GPS: Quellen %1").arg(sources.join(QStringLiteral(", "))));
    // First the default source; if it stays silent, the others one by one.
    m_phonePos = m_posSourceIndex == 0 ? QGeoPositionInfoSource::createDefaultSource(this)
                 : m_posSourceIndex - 1 < sources.size() ? QGeoPositionInfoSource::createSource(sources[m_posSourceIndex - 1], this)
                                                         : nullptr;
    if (m_phonePos) appendLog(QStringLiteral("Telefon-GPS: nutze Quelle \"%1\"").arg(m_phonePos->sourceName()));
    m_posSilence.start(25000);
    if (!m_phonePos) {
        appendLog(QStringLiteral("Telefon-GPS: keine Positionsquelle (Ortung aus?)"));
        return;
    }
    m_phonePos->setUpdateInterval(1000);
    connect(m_phonePos, static_cast<void (QGeoPositionInfoSource::*)(QGeoPositionInfoSource::Error)>(&QGeoPositionInfoSource::error),
            this, [this](QGeoPositionInfoSource::Error e) {
        appendLog(QStringLiteral("Telefon-GPS: Fehler %1 (Ortung in den Einstellungen an?)").arg(int(e)));
    });
    connect(m_phonePos, &QGeoPositionInfoSource::positionUpdated, this, [this](const QGeoPositionInfo &info) {
        if (!info.isValid()) return;
        m_posSilence.stop();
        if (!m_phonePosLogged) {
            m_phonePosLogged = true;
            appendLog(QStringLiteral("Telefon-GPS: Position da (Genauigkeit %1 m)")
                          .arg(info.hasAttribute(QGeoPositionInfo::HorizontalAccuracy)
                                   ? QString::number(qRound(info.attribute(QGeoPositionInfo::HorizontalAccuracy))) : QStringLiteral("?")));
        }
        // The car's GPS wins while it is fresh.
        if (m_carFixClock.isValid() && m_carFixClock.elapsed() < 3000) return;
        const QGeoCoordinate c = info.coordinate();
        const double dir = info.hasAttribute(QGeoPositionInfo::Direction) ? info.attribute(QGeoPositionInfo::Direction) : -1;
        const double speed = info.hasAttribute(QGeoPositionInfo::GroundSpeed) ? info.attribute(QGeoPositionInfo::GroundSpeed) : -1;
        if (m_mapEnabled) m_map.updateFix(c.latitude(), c.longitude(), dir, speed);
        if (m_weatherEnabled) m_weather.setPosition(c.latitude(), c.longitude());
        m_tripLog.position(c.latitude(), c.longitude());
        positionForNav(c.latitude(), c.longitude(), dir, speed);
    });
    m_phonePos->startUpdates();
    // Use what the phone already knows right away (a fix can take a while).
    const QGeoPositionInfo last = m_phonePos->lastKnownPosition(false);
    if (last.isValid()) {
        const QGeoCoordinate c = last.coordinate();
        appendLog(QStringLiteral("Telefon-GPS: letzte bekannte Position genutzt"));
        if (m_mapEnabled && !(m_carFixClock.isValid() && m_carFixClock.elapsed() < 3000))
            m_map.updateFix(c.latitude(), c.longitude(), -1, -1);
        if (m_weatherEnabled) m_weather.setPosition(c.latitude(), c.longitude());
    } else if (m_parked.valid && m_mapEnabled && !m_carFix.valid) {
        m_map.updateFix(m_parked.lat, m_parked.lon, -1, -1); // better than nothing until a fix
    }
}

void Controller::stopPhonePosition()
{
    m_posSilence.stop();
    m_posSourceIndex = 0;
    if (!m_phonePos) return;
    m_phonePos->stopUpdates();
    m_phonePos->deleteLater();
    m_phonePos = nullptr;
    m_phonePosLogged = false;
}

void Controller::positionForNav(double lat, double lon, double bearing, double speed)
{
    if (qAbs(lat - m_sunLat) > 0.2 || qAbs(lon - m_sunLon) > 0.2) { // ~20 km: enough for the sun
        const bool first = m_sunLat > 900;
        m_sunLat = lat;
        m_sunLon = lon;
        QSettings st;
        st.setValue(QStringLiteral("daynight/lat"), qRound(lat * 10) / 10.0); // rounded, only for sunrise/sunset
        st.setValue(QStringLiteral("daynight/lon"), qRound(lon * 10) / 10.0);
        if (first) updateDayNight();
    }
    m_ownNav.updatePosition(lat, lon, bearing, speed);
    if (m_ownNav.active()) m_traffic.updatePosition(lat, lon);
    if (m_mapEnabled) m_speedLimit.updatePosition(lat, lon, speed);
}

void Controller::pushTraffic()
{
    auto dist = [](double m) {
        if (m < 1000) return QStringLiteral("%1 m").arg(qMax(50, int(m / 50 + 0.5) * 50));
        return m < 10000 ? QStringLiteral("%1 km").arg(QLocale().toString(m / 1000, 'f', 1))
                         : QStringLiteral("%1 km").arg(int(m / 1000 + 0.5));
    };
    QVector<MapView::Mark> marks;
    const QVector<TrafficIncident> &ahead = m_traffic.ahead();
    for (const TrafficIncident &in : ahead)
        marks.append({in.line, in.category == 6 && in.magnitude < 3 ? QColor(240, 140, 20) : QColor(215, 40, 35)});
    m_map.setTraffic(marks);
    pushNav(); // arrival time with the jam delay
    if (ahead.isEmpty()) {
        m_screen.setTrafficWarning(QString(), QString(), false);
        return;
    }
    const TrafficIncident &n = ahead.first();
    const QString what = TrafficService::categoryName(n.category);
    const QString title = n.aheadM < 100 ? what + QStringLiteral(" hier") : QStringLiteral("%1 in %2").arg(what, dist(n.aheadM));
    QStringList sub;
    if (n.category == 6 && n.lengthM > 0) sub << QStringLiteral("%1 lang").arg(dist(n.lengthM));
    if (n.delayS >= 60) sub << QStringLiteral("+%1 min").arg(int(n.delayS / 60 + 0.5));
    if (!n.roads.isEmpty()) sub << n.roads;
    if (sub.isEmpty() && n.text != what) sub << n.text;
    const bool severe = n.category == 1 || n.category == 8 || n.magnitude >= 3;
    m_screen.setTrafficWarning(title, sub.join(QStringLiteral(" · ")), severe);
    // A banner once per new incident on the route
    const QString id = QStringLiteral("%1|%2|%3").arg(n.category).arg(n.text).arg(int(n.startAlong / 500));
    if (!m_trafficAnnounced.contains(id)) {
        m_trafficAnnounced.insert(id);
        // the map page has the warning card already; elsewhere a banner
        if (m_screen.currentPage() != CarScreen::Navigation)
            m_screen.showNotification(QStringLiteral("Verkehr"), title, sub.join(QStringLiteral(" · ")));
        appendLog(QStringLiteral("Verkehr: %1 (%2)").arg(title, n.text));
    }
}

void Controller::pushNav()
{
    m_screen.setNavDestTitle(currentDestination()); // the car can save it as a favourite
    if (m_ownNav.active()) {
        NavState n = m_ownNav.state();
        // Time lost in jams on the route ahead (TomTom): into remaining time and arrival
        double delay = 0;
        for (const TrafficIncident &in : m_traffic.ahead()) delay += in.delayS;
        if (delay >= 60 && n.destSeconds > 0) {
            n.destTime = Navigator::fmtTime(n.destSeconds + delay);
            n.destEta = QDateTime::currentDateTime().addSecs(qint64(n.destSeconds + delay)).toString(QStringLiteral("HH:mm"));
            n.destDelay = QStringLiteral("+%1 Stau").arg(Navigator::fmtTime(delay));
        }
        m_screen.setNav(n, m_nav.icon(n.icon, 256)); // Pure Maps' icons if installed, else own arrows
    } else {
        m_screen.setNav(m_nav.state(), m_nav.icon(m_nav.state().icon, 256));
        m_map.setRoute({});
    }
}

void Controller::setOwnNavigation(bool on)
{
    if (on == m_ownNavEnabled) return;
    m_ownNavEnabled = on;
    QSettings().setValue(QStringLiteral("nav/own"), on);
    if (!on) m_ownNav.stop();
    emit ownNavigationChanged();
}

void Controller::setCloseIdlePlayers(bool on)
{
    if (on == m_closeIdle) return;
    m_closeIdle = on;
    QSettings().setValue(QStringLiteral("music/closeIdle"), on);
    emit closeIdleChanged();
}

QVariant Controller::setting(const QString &key, const QVariant &fallback) const
{
    // QSettings gives strings back after a restart: return the fallback's type
    const QVariant v = QSettings().value(key, fallback);
    if (fallback.type() == QVariant::Bool) return v.toBool();
    if (fallback.type() == QVariant::Int) return v.toInt();
    return v;
}

void Controller::setSetting(const QString &key, const QVariant &value)
{
    QSettings st;
    // pages write their values when they open: nothing changed, nothing to apply
    if (st.contains(key)) {
        const QVariant old = st.value(key);
        if (old == value || (!value.toString().isEmpty() && old.toString() == value.toString())) return;
    }
    st.setValue(key, value);
    st.sync();
    applySettings();
}

void Controller::applySettings()
{
    QSettings st;
    m_map.setMarker(st.value(QStringLiteral("map/marker"), 0).toInt());
    m_map.setRange(st.value(QStringLiteral("map/range"), 0).toInt());
    m_map.setSmooth(st.value(QStringLiteral("map/smooth"), true).toBool());
    m_map.setAnisotropic(st.value(QStringLiteral("map/aniso"), true).toBool());
    m_map.setMinimal(st.value(QStringLiteral("map/detail"), 0).toInt() == 0);
    m_map.setHillshade(st.value(QStringLiteral("map/hillshade"), false).toBool());
    m_exlap.setTankLiters(st.value(QStringLiteral("fuel/tankLiters"), 58).toDouble());
    m_map.setBuildings3d(st.value(QStringLiteral("map/buildings3d"), false).toBool());
    m_screen.setHideControls(st.value(QStringLiteral("ui/handControls"), true).toBool());
    m_screen.setHideRail(st.value(QStringLiteral("ui/handRail"), true).toBool());
    // bar: 0 left, 1 bottom, 2 top (older setting: ui/barBottom)
    m_screen.setBarPos(st.value(QStringLiteral("ui/barPos"), st.value(QStringLiteral("ui/barBottom"), false).toBool() ? 1 : 0).toInt());
    m_map.setPrefetch(st.value(QStringLiteral("map/prefetch"), true).toBool());
    m_powerSave = st.value(QStringLiteral("power/save"), true).toBool();
    const int theme = st.value(QStringLiteral("ui/theme"), 0).toInt();
    m_screen.setThemeChoice(theme);
    m_screen.setLook(st.value(QStringLiteral("ui/look"), 0).toInt());
    m_screen.setAmbience(st.value(QStringLiteral("ui/ambience"), true).toBool() ? m_ambience : QColor());
    refreshCarSettings();
    if (theme != m_appliedTheme) { // a new look applies at once, not after the 10 s pause
        m_appliedTheme = theme;
        m_shownNight = -1;
    }
    updateDayNight();
    {
        const Services::Mode mm = Services::mode(Services::Map);
        m_map.setSourceMode(mm == Services::Offline ? 1 : mm == Services::Online ? 2 : 0);
    }
    m_screen.setServicesInfo(servicesSummary());
    m_screen.setGpu(st.value(QStringLiteral("ui/gpu"), true).toBool());
    H264Encoder::setHardwareAllowed(st.value(QStringLiteral("video/hw"), true).toBool());
    m_traffic.setKey(st.value(QStringLiteral("traffic/key")).toString());
}

void Controller::setWeatherEnabled(bool on)
{
    if (on == m_weatherEnabled) return;
    m_weatherEnabled = on;
    QSettings().setValue(QStringLiteral("weather/enabled"), on);
    if (!on) m_screen.setWeather(WeatherData());
    emit weatherChanged();
}

void Controller::setMapEnabled(bool on)
{
    if (on == m_mapEnabled) return;
    m_mapEnabled = on;
    QSettings().setValue(QStringLiteral("map/enabled"), on);
    m_screen.setMap(on ? &m_map : nullptr);
    appendLog(on ? QStringLiteral("Karte im Auto: an") : QStringLiteral("Karte im Auto: aus"));
    if (on && m_carFix.valid) m_map.updateFix(m_carFix.lat, m_carFix.lon, -1, -1);
    if (on && m_session) startPhonePosition();
    emit mapChanged();
}

void Controller::setMapUrl(const QString &u)
{
    if (u.trimmed().isEmpty() || u == m_map.tileUrl()) return;
    m_map.setTileUrl(u);
    QSettings().setValue(QStringLiteral("map/url"), u.trimmed());
    emit mapChanged();
}

void Controller::pushDestinations()
{
    m_screen.setDestinations(m_home, m_work, m_recentDest);
    QVector<QPair<QString, QString>> fav;
    for (const QVariant &v : favorites()) {
        const QVariantMap m = v.toMap();
        fav.append(qMakePair(m.value(QStringLiteral("name")).toString(), m.value(QStringLiteral("address")).toString()));
    }
    m_screen.setFavorites(fav);
}

void Controller::setHomeAddress(const QString &a)
{
    if (a == m_home) return;
    m_home = a.trimmed();
    QSettings().setValue(QStringLiteral("nav/home"), m_home);
    pushDestinations();
    emit destinationsChanged();
}

void Controller::setWorkAddress(const QString &a)
{
    if (a == m_work) return;
    m_work = a.trimmed();
    QSettings().setValue(QStringLiteral("nav/work"), m_work);
    pushDestinations();
    emit destinationsChanged();
}

void Controller::onNavSearch(const QString &text)
{
    m_pendingFav = -1; // a new search: its pick is no longer for a favourite (set again by navFavorite)
    // Remember (not home/work), newest first, max 5.
    if (text != m_home && text != m_work) {
        m_recentDest.removeAll(text);
        m_recentDest.prepend(text);
        while (m_recentDest.size() > 5) m_recentDest.removeLast();
        QSettings().setValue(QStringLiteral("nav/recent"), m_recentDest);
        pushDestinations();
    }
    // Results in the car via OSM Scout Server; fallback: Pure Maps search on the phone.
    if (m_carFix.valid) m_geo.setBias(m_carFix.lat, m_carFix.lon);
    else if (m_parked.valid) m_geo.setBias(m_parked.lat, m_parked.lon);
    m_geo.search(text);
}

void Controller::sendToPureMaps(const QString &text)
{
    if (m_nav.state().app) {
        m_nav.search(text);
        return;
    }
    m_pendingSearch = text;
    QString err;
    if (m_apps.launch(QStringLiteral("harbour-pure-maps"), &err) == AppCatalog::Failed)
        appendLog(QStringLiteral("Navigation: Pure Maps nicht startbar (%1)").arg(err));
    else
        appendLog(QStringLiteral("Navigation: starte Pure Maps für die Zielsuche"));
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

void Controller::startedByCar()
{
    appendLog(QStringLiteral("Autostart: vom Auto gestartet"));
    if (!m_usbWanted) startUsb();
}

void Controller::checkCarSignal()
{
    const QDateTime t = QFileInfo(QStringLiteral("/run/harbour-sailauto/car")).lastModified();
    if (!t.isValid() || t == m_lastCarSeen) return;
    m_lastCarSeen = t;
    if (m_usbWanted) return;
    appendLog(QStringLiteral("Autostart: Auto erkannt, schalte USB ein"));
    startUsb();
}

void Controller::rememberCar(const QString &mac)
{
    const QString m = mac.trimmed().toUpper();
    if (!QRegularExpression(QStringLiteral("^([0-9A-F]{2}:){5}[0-9A-F]{2}$")).match(m).hasMatch()) return;
    const QString path = m_certDir + QStringLiteral("/cars");
    QFile f(path);
    QStringList cars;
    if (f.open(QIODevice::ReadOnly)) {
        cars = QString::fromLatin1(f.readAll()).split(QLatin1Char('\n'), QString::SkipEmptyParts);
        f.close();
    }
    if (cars.contains(m)) return;
    cars << m;
    QDir().mkpath(m_certDir);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(cars.join(QLatin1Char('\n')).toLatin1() + '\n');
        appendLog(QStringLiteral("Autostart: Auto-Bluetooth %1 gemerkt (startet SailAuto, wenn sich das Telefon "
                                 "damit verbindet)").arg(m));
    }
}

void Controller::replugUsb()
{
    if (!m_usbWanted || !m_aoaRequested) {
        appendLog(QStringLiteral("USB: neu verbinden geht nur, wenn der USB-Schalter an ist"));
        return;
    }
    m_lastReplug.start();
    m_usbKick.stop();
    appendLog(QStringLiteral("USB: verbinde neu (Gerät kurz ab- und wieder anmelden)"));
    if (!requestAoa(QStringLiteral("replug"))) return;
    // The open session gets a read error ("USB getrennt"), then tryOpenUsb reopens.
    m_usbRetry.start(2000);
}

void Controller::tryOpenUsb()
{
    if (!m_usbWanted || m_session) return;
    // Autostart watcher switched USB back to normal (car gone for 60 s).
    if (m_aoaRequested && m_aoaReported && aoaState() == QLatin1String("off")
        && QFileInfo(QString::fromLatin1(kAoaState)).lastModified() > m_usbStartedAt) {
        appendLog(QStringLiteral("USB: Auto weg, Root-Dienst hat USB auf normal gestellt"));
        m_usbWanted = false;
        m_aoaRequested = false;
        m_usbRetry.stop();
        m_usbKick.stop();
        emit listeningChanged();
        setStatus(QStringLiteral("Bereit"));
        return;
    }
    if (m_aoaRequested && !m_aoaReported) {
        const QString st = aoaState();
        if (st == QLatin1String("error")) {
            QFile f(QString::fromLatin1(kAoaLog));
            f.open(QIODevice::ReadOnly);
            appendLog(QStringLiteral("USB-Umschaltung fehlgeschlagen: ") + QString::fromUtf8(f.readAll()).trimmed());
            m_aoaReported = true;
            stopUsb();
            return;
        }
        if (st != QLatin1String("on")) {
            if (m_aoaWait.elapsed() < 6000) return; // keep waiting for the root service
            appendLog(QStringLiteral("USB: Root-Dienst meldet nichts (Status \"%1\"). Versuche trotzdem. "
                                     "Manuell: devel-su sh /usr/share/harbour-sailauto/aoa-gadget.sh on").arg(st));
        } else {
            appendLog(QStringLiteral("USB: Accessory-Modus an (18d1:2d00). Kabel ans Auto / an den PC."));
        }
        m_aoaReported = true;
        m_usbRetry.setInterval(2000);
        setStatus(QStringLiteral("Warte auf USB"));
    }
    QString path = QString::fromLocal8Bit(qgetenv("SAILAUTO_USB_DEVICE"));
    if (path.isEmpty()) path = QStringLiteral("/dev/usb_accessory");
    // Open only once the car has (re)configured the USB port. Opening while
    // the cable is out gives a stale connection the car never talks to
    // (reconnect took 15+ s). The UDC state is world-readable.
    if (qEnvironmentVariableIsEmpty("SAILAUTO_USB_DEVICE")) {
        const QDir udc(QStringLiteral("/sys/class/udc"));
        const QStringList ctrls = udc.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System);
        if (!ctrls.isEmpty()) {
            QFile st(udc.filePath(ctrls.first() + QStringLiteral("/state")));
            const QString state = st.open(QIODevice::ReadOnly) ? QString::fromLatin1(st.readAll()).trimmed() : QString();
            if (!state.isEmpty() && state != QLatin1String("configured")) {
                if (state != m_lastUdcState) {
                    m_lastUdcState = state;
                    appendLog(QStringLiteral("USB: warte auf das Auto (Anschluss: %1)").arg(state));
                    setStatus(QStringLiteral("Warte auf Kabel/Auto"));
                }
                m_usbRetry.start(1000);
                return;
            }
            if (!m_lastUdcState.isEmpty() && state != m_lastUdcState)
                appendLog(QStringLiteral("USB: Auto verbunden (Anschluss: %1)").arg(state));
            m_lastUdcState = state;
        }
    }
    auto *dev = new UsbAccessoryDevice(path, this);
    if (!dev->open(QIODevice::ReadWrite)) {
        static QString lastError;
        if (dev->errorString() != lastError) {
            lastError = dev->errorString();
            QString who;
            if (dev->errorString().contains(QStringLiteral("busy"), Qt::CaseInsensitive)) {
                // Who holds it? (only our own user's processes are visible)
                const QDir proc(QStringLiteral("/proc"));
                for (const QString &pid : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                    bool num = false;
                    pid.toInt(&num);
                    if (!num || pid.toLongLong() == QCoreApplication::applicationPid()) continue;
                    const QDir fds(proc.filePath(pid + QStringLiteral("/fd")));
                    for (const QString &fd : fds.entryList(QDir::System | QDir::NoDotAndDotDot)) {
                        if (QFile::symLinkTarget(fds.filePath(fd)) != path) continue;
                        QFile cmd(proc.filePath(pid + QStringLiteral("/cmdline")));
                        cmd.open(QIODevice::ReadOnly);
                        who += QStringLiteral(" PID %1 (%2)").arg(pid, QString::fromLocal8Bit(cmd.readAll()).replace(QLatin1Char('\0'), QLatin1Char(' ')).trimmed());
                    }
                }
                if (who.isEmpty()) who = QStringLiteral(" (unbekannt; Root- oder fremder Prozess, oder alte Instanz hängt)");
            }
            appendLog(who.isEmpty()
                          ? QStringLiteral("USB: /dev/usb_accessory nicht offen (%1). Ist aoa-gadget.sh on gelaufen?").arg(lastError)
                          : QStringLiteral("USB: /dev/usb_accessory ist belegt von%1. Andere SailAuto-Instanz schließen "
                                           "oder Telefon neu starten.").arg(who));
        }
        delete dev;
        m_usbRetry.start();
        return;
    }
    m_usbRetry.stop();
    connect(dev, &UsbAccessoryDevice::disconnected, this, [this](int error) {
        if (!m_session) return;
        const UsbAccessoryDevice::Line now = UsbAccessoryDevice::line();
        const bool replugged = m_lastReplug.isValid() && m_lastReplug.elapsed() < 5000; // our own doing
        onSessionClosed(QStringLiteral("USB getrennt"));
        appendLog(QStringLiteral("USB: beim Abbruch %1, Lesefehler %2").arg(UsbAccessoryDevice::describe(now)).arg(error));
        // the root service re-registers USB too, when the car asks for it
        for (const char *n : {"watch.log", "autostart.log"}) {
            QFile f(QStringLiteral("/run/harbour-sailauto/") + QLatin1String(n));
            if (QFileInfo(f).lastModified().secsTo(QDateTime::currentDateTime()) > 15 || !f.open(QIODevice::ReadOnly)) continue;
            appendLog(QStringLiteral("USB: Root-Dienst kurz davor: ") + QString::fromUtf8(f.readAll()).trimmed().section(QLatin1Char('\n'), -2).right(200));
        }
        if (replugged) return;
        QTimer::singleShot(700, this, [this]() { // the first look can be too early
            const UsbAccessoryDevice::Line l = UsbAccessoryDevice::line();
            appendLog(QStringLiteral("USB: 0,7 s danach %1%2").arg(UsbAccessoryDevice::describe(l),
                l.power == 0 ? QStringLiteral(" -> Strom weg: Kabel oder Buchse ohne Kontakt, oder das Auto hat die Buchse abgeschaltet")
                : l.power == 1 ? QStringLiteral(" -> Strom noch da: nur die Daten sind weg (Datenadern im Kabel, oder das Auto hat neu gestartet)")
                               : QString()));
        });
    });
    attachTransport(dev, QStringLiteral("USB-Accessory geöffnet, warte auf Head Unit"));
    // Just lost while running: the car normally talks at once, so do not wait as long
    if (m_session) m_usbKick.start(m_lostClock.isValid() && m_lostClock.elapsed() < 120000 ? 6000 : 12000);
}

// Asks BlueZ for the phone's address. The answer waits in m_btAddress for the next connection and
// still reaches a session that has just begun (the car asks for it a moment later).
void Controller::fetchBluetoothAddress()
{
    const QDBusConnection bus = QDBusConnection::systemBus();
    // every adapter: hci0 is not always the name
    const QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.bluez"), QStringLiteral("/"),
                                                          QStringLiteral("org.freedesktop.DBus.ObjectManager"), QStringLiteral("GetManagedObjects"));
    DBusAsync::call(bus, m, 5000, this, [this](const QDBusMessage &r) {
        m_btAddress.clear();
        m_btWhy.clear();
        if (!DBusAsync::ok(r)) {
            m_btWhy = QStringLiteral("BlueZ antwortet nicht (%1)").arg(r.errorMessage());
            return;
        }
        const QDBusArgument arg = DBusAsync::first(r).value<QDBusArgument>();
        arg.beginMap();
        while (!arg.atEnd()) {
            QDBusObjectPath path;
            arg.beginMapEntry();
            arg >> path;
            arg.beginMap();
            while (!arg.atEnd()) {
                QString iface;
                QVariantMap props;
                arg.beginMapEntry();
                arg >> iface >> props;
                arg.endMapEntry();
                if (iface == QLatin1String("org.bluez.Adapter1") && m_btAddress.isEmpty())
                    m_btAddress = props.value(QStringLiteral("Address")).toString();
            }
            arg.endMap();
            arg.endMapEntry();
        }
        arg.endMap();
        if (m_btAddress.isEmpty()) {
            m_btWhy = QStringLiteral("BlueZ hat keinen Adapter (Bluetooth aus?)");
            return;
        }
        QFile c(m_certDir + QStringLiteral("/bt-address"));
        if (c.open(QIODevice::WriteOnly)) c.write(m_btAddress.toLatin1());
        if (m_session && qgetenv("SAILAUTO_BT_ADDRESS").isEmpty()) m_session->setPhoneBluetoothAddress(m_btAddress);
    });
}

QString Controller::phoneBluetoothAddress(QString *why) const
{
    const QByteArray forced = qgetenv("SAILAUTO_BT_ADDRESS");
    if (!forced.isEmpty()) return QString::fromLatin1(forced);
    if (!m_btAddress.isEmpty()) return m_btAddress;
    QStringList reasons;
    if (!m_btWhy.isEmpty()) reasons << m_btWhy;
    QFile f(QStringLiteral("/sys/class/bluetooth/hci0/address"));
    if (f.open(QIODevice::ReadOnly)) {
        const QString a = QString::fromLatin1(f.readAll()).trimmed().toUpper();
        if (!a.isEmpty()) return a;
    }
    // Bluetooth off: use the address seen last time.
    QFile c(m_certDir + QStringLiteral("/bt-address"));
    if (c.open(QIODevice::ReadOnly)) {
        const QString a = QString::fromLatin1(c.readAll()).trimmed();
        if (!a.isEmpty()) {
            reasons << QStringLiteral("nehme gespeicherte Adresse");
            if (why) *why = reasons.join(QStringLiteral("; "));
            return a;
        }
    }
    if (why) *why = reasons.join(QStringLiteral("; "));
    return QString();
}

void Controller::attachTransport(QIODevice *io, const QString &label)
{
    m_socket = io;
    delete m_trace;
    m_trace = new aap::Trace;
    if (m_trace->open(m_traceBase)) {
        m_lastTraceDir = m_trace->dir();
    } else {
        delete m_trace;
        m_trace = nullptr;
    }
    appendLog(label);
    appendLog(QStringLiteral("SailAuto Version %1").arg(version()));
    if (m_trace) appendLog(QStringLiteral("Diagnose-Aufzeichnung: ") + m_lastTraceDir);
    else appendLog(QStringLiteral("Diagnose-Aufzeichnung nicht möglich in ") + m_traceBase);

    const QString certFrom = certSourceDir();
    Services::takeStats(); // count from here
    if (Watchdog *w = Watchdog::instance()) w->start();
    m_session = new aap::Session(io, certFrom + QStringLiteral("/cert.pem"),
                                 certFrom + QStringLiteral("/key.pem"), this);
    connect(m_session, &aap::Session::log, this, &Controller::appendLog);
    // VW group cars: their own data channel (ExLAP: fuel, range, temperatures)
    m_session->setVendorWanted(linkOn("exlap"));
    m_exlap.attach(m_session);
    startObd();
    m_carWatch.attach();
    m_fuelLog.attach();
    m_commuteChecked = false;
    m_lastKmh = -1;
    m_fuelWarned = false;
    m_summaryShown = false;
    connect(m_session, &aap::Session::stateChanged, this, &Controller::onSessionState);
    connect(m_session, &aap::Session::videoStart, this, &Controller::onVideoStart);
    connect(m_session, &aap::Session::videoStop, this, &Controller::onVideoStop);
    connect(m_session, &aap::Session::videoCanSend, this, &Controller::flush);
    connect(m_session, &aap::Session::touch, &m_screen, &CarScreen::touch);
    connect(m_session, &aap::Session::touch, this, [this]() {
        m_lastTouch.start();
        m_staticTicks = 0;
    });
    connect(m_session, &aap::Session::key, this, &Controller::onCarKey);
    connect(m_session, &aap::Session::rotary, this, [this](int, int delta) {
        m_screen.rotary(delta);
        m_staticTicks = 0;
    });
    // The car may finish the media channel setup after the video started.
    connect(m_session, &aap::Session::audioReady, this, [this](int type) {
        if (type == 3 && m_encoder.running()) startRouter();
    });
    connect(m_session, &aap::Session::nightModeChanged, this, [this](bool n) { carNightSignal(n, false); });
    connect(m_session, &aap::Session::closed, this, &Controller::onSessionClosed);
    connect(m_session, &aap::Session::authRefused, this, &Controller::certRejected);
    connect(m_session, &aap::Session::locationChanged, this, &Controller::onCarLocation);
    connect(m_session, &aap::Session::carSilent, this, [this]() { m_replugOnClose = true; });
    connect(m_session, &aap::Session::drivingStatusChanged, this, [this](int st) {
        // 0 = UNRESTRICTED (parked); any bit set = driving restrictions.
        if (st == m_drivingStatus) return;
        m_drivingStatus = st;
        appendLog(st == 0 ? QStringLiteral("Fahrstatus: steht (keine Einschränkungen)")
                          : QStringLiteral("Fahrstatus: fährt (Einschränkungen %1)").arg(st));
        updateParked();
    });
    connect(m_session, &aap::Session::speedChanged, this, [this](double mps) {
        m_map.setCarSpeed(mps);
        m_tripLog.speed(mps);
    });
    m_tripLog.setEnabled(QSettings().value(QStringLiteral("trips/enabled"), true).toBool());
    m_tripLog.begin();
    connect(m_session, &aap::Session::gyroChanged, this, [this](double, double, double z) { m_map.setGyro(z); });
    connect(m_session, &aap::Session::satellitesChanged, this, [this](int inUse, int inView) {
        m_map.setSatellites(inUse, inView);
        if (!m_satsLogged) {
            m_satsLogged = true;
            appendLog(QStringLiteral("Auto-GPS: %1 Satelliten genutzt%2").arg(inUse)
                          .arg(inView >= 0 ? QStringLiteral(", %1 sichtbar").arg(inView) : QString()));
        }
    });
    // Tunnel: no GPS, the navigation goes on with the estimated position
    if (!m_drTimer) {
        m_drTimer = new QTimer(this);
        m_drTimer->setInterval(1000);
        connect(m_drTimer, &QTimer::timeout, this, [this]() {
            if (!m_ownNav.active() || !m_mapEnabled) return;
            double lat, lon, brg, spd;
            if (m_map.estimate(&lat, &lon, &brg, &spd)) positionForNav(lat, lon, brg, spd);
        });
    }
    m_drTimer->start();
    connect(m_session, &aap::Session::gearChanged, this, [this](int g) {
        if (g == m_gear) return;
        m_gear = g;
        appendLog(QStringLiteral("Gang: %1").arg(g == 101 ? QStringLiteral("P") : g == 102 ? QStringLiteral("R")
                                                  : g == 100 ? QStringLiteral("D") : g == 0 ? QStringLiteral("N")
                                                  : QString::number(g)));
        updateParked();
        if (g == 101) {
            showTripSummary(QStringLiteral("geparkt"));
            m_carWatch.parked(m_exlap.values());
        }
    });
    connect(m_session, &aap::Session::audioFocusChanged, &m_audioTest, &AudioTest::onFocus);
    connect(m_session, &aap::Session::audioFocusChanged, &m_beeper, &AudioTest::onFocus);
    connect(m_session, &aap::Session::audioFocusChanged, this, [this](int st) {
        if (m_carAudioOn && (st == 3 || st == 5))
            stopCarAudio(QStringLiteral("Auto nimmt Audio-Fokus weg"), st == 3);
    });
    connect(m_session, &aap::Session::audioFocusNotified, this, [this](int st, bool unsolicited) {
        m_lastFocus = st;
        m_lastFocusUnsolicited = unsolicited;
        m_lastFocusClock.start();
        // Only the car's own decisions (radio, its announcements, ...), not its
        // answers to our requests. 3 LOSS, 5 LOSS_TRANSIENT (comes back),
        // 4 LOSS_TRANSIENT_CAN_DUCK: keep playing quieter.
        if (st == 1) m_videoCarBreak = false;
        else if (unsolicited && (st == 3 || st == 5)) m_videoCarBreak = true;
        updateVideoHold();
        if (!unsolicited) return;
        if ((st == 3 || st == 5) && m_mpris.playing()) {
            m_mpris.pause();
            m_pausedForFocus = st;
            m_pausedForFocusClock.start();
            appendLog(st == 5 ? QStringLiteral("Musik: pausiert (Auto unterbricht kurz)")
                              : QStringLiteral("Musik: pausiert (Auto hat übernommen)"));
        } else if (st == 1 && m_pausedForFocus == 5) { // back after the short interruption
            m_pausedForFocus = 0;
            m_mpris.play();
            appendLog(QStringLiteral("Musik: läuft weiter (Auto gibt Ton zurück)"));
        } else if (st == 1) {
            m_pausedForFocus = 0;
        }
    });
    connect(m_session, &aap::Session::silent, this, [this]() {
        if (auto *usb = qobject_cast<UsbAccessoryDevice *>(m_socket.data())) {
            appendLog(QStringLiteral("USB-Handshake vom Auto (Kernel): ") + usb->handshakeInfo());
            appendLog(QStringLiteral("USB-Modus laut Root-Dienst: \"%1\". Leere Texte = das Auto hat (noch) keinen "
                                     "Accessory-Handshake geschickt (falsche Buchse? Gadget nicht an?).").arg(aoaState()));
            QFile f(QStringLiteral("/run/harbour-sailauto/watch.log"));
            if (f.open(QIODevice::ReadOnly))
                appendLog(QStringLiteral("Root-Wächter: ") + QString::fromUtf8(f.readAll()).trimmed().right(600));
        }
    });
    m_session->setTrace(m_trace);
    fetchBluetoothAddress(); // may have been switched on or off since the last drive
    QString btWhy;
    const QString bt = phoneBluetoothAddress(&btWhy);
    m_session->setPhoneBluetoothAddress(bt);
    appendLog(QStringLiteral("Bluetooth-Adresse Telefon: %1%2")
                  .arg(bt.isEmpty() ? QStringLiteral("unbekannt") : bt)
                  .arg(btWhy.isEmpty() ? QString() : QStringLiteral(" (") + btWhy + QLatin1Char(')')));
    if (customCert())
        appendLog(QStringLiteral("Zertifikat: eigenes (%1)").arg(certSourceDir() == m_certDir ? QStringLiteral("App-Ordner")
                                                                                                 : QStringLiteral("Dokumente/SailAuto")));
    else
        appendLog(QStringLiteral("Zertifikat: Entwickler (selbstsigniert) – kein cert.pem/key.pem im App-Ordner oder in Dokumente/SailAuto"));

    QString err;
    if (!m_session->start(&err)) {
        appendLog(err);
        onSessionClosed(err);
    }
    emit statusChanged();
}

// The car talks again: how long was it gone?
void Controller::logOutage()
{
    if (m_lostClock.isValid() && m_lostClock.elapsed() < 600000)
        appendLog(QStringLiteral("Verbindung: wieder da nach %1 s%2").arg(qRound(m_lostClock.elapsed() / 1000.0))
                      .arg(m_lostTries > 0 ? QStringLiteral(" (Versuche ohne Antwort: %1)").arg(m_lostTries) : QString()));
    m_lostClock.invalidate();
    m_lostTries = 0;
}

void Controller::onSessionState(aap::Session::State s)
{
    switch (s) {
    case aap::Session::Versioning: setStatus(QStringLiteral("Verbinde")); break;
    case aap::Session::Handshaking: setStatus(QStringLiteral("TLS-Handshake")); break;
    case aap::Session::Discovering:
        setStatus(QStringLiteral("Dienste abfragen"));
        if (!m_certWarning.isEmpty()) { // authenticated: the certificate is fine now
            m_certWarning.clear();
            m_certNotifiedMs = 0;
            emit certWarningChanged();
        }
        break;
    case aap::Session::OpeningChannels: setStatus(QStringLiteral("Kanäle öffnen")); break;
    case aap::Session::Streaming:
        setStatus(QStringLiteral("Verbunden"));
        logOutage();
        if (m_session && qobject_cast<UsbAccessoryDevice *>(m_socket.data()))
            rememberCar(m_session->carBluetoothAddress());
        break;
    default: break;
    }
}

void Controller::onVideoStart(const aap::VideoConfig &cfg)
{
    m_screen.setGeometry(cfg.width, cfg.height, cfg.marginWidth, cfg.marginHeight);
    m_video.setScreen(QSize(cfg.width - cfg.marginWidth, cfg.height - cfg.marginHeight));
    m_ytdlp.setMaxHeight(cfg.height);
    // A bit more than before: the moving map stays sharp (USB has plenty of room)
    const int kbps = cfg.height >= 1080 ? 9000 : cfg.height >= 720 ? 5000 : 3000;
    QString err;
    if (!m_encoder.start(cfg.width, cfg.height, cfg.fps, kbps, &err)) {
        appendLog(err);
        disconnectHeadUnit();
        return;
    }
    m_screen.setInfo(m_session ? m_session->headUnitName() : QString(), m_encoder.encoderName());
    m_screen.setVersion(version());
    m_queue.clear();
    m_clock.start();
    m_statClock.start();
    m_statFrames = 0;
    m_statBytes = 0;
    m_frameTimer.start(1000 / qMax(1, cfg.fps));
    appendLog(QStringLiteral("Video läuft (%1)").arg(m_encoder.encoderName()));
    startRouter();
    m_mpris.start();
    m_phoneStatus.start();
    m_idleTimer.start();
    startPhonePosition();
    if (m_weatherEnabled && m_parked.valid) m_weather.setPosition(m_parked.lat, m_parked.lon);
    m_nav.start();
    m_calls.start();
    QTimer::singleShot(2000, &m_phonebook, &PhoneBook::load); // after the picture is up
    if (m_notifyToCar) m_notify.start();
    setStatus(QStringLiteral("Projiziert auf %1").arg(m_session ? m_session->headUnitName() : QStringLiteral("Head Unit")));
}

void Controller::onVideoStop()
{
    m_frameTimer.stop();
    m_encoder.stop();
    m_queue.clear();
    emit statusChanged();
}

void Controller::tick()
{
    if (!m_session || !m_encoder.running()) return;
    flush();
    { // speed cameras and "too fast": every second
        static QElapsedTimer camTick;
        if (!camTick.isValid() || camTick.elapsed() > 1000) {
            camTick.start();
            updateSpeedCams();
            double lat = 0, lon = 0, b = 0, sp = 0;
            m_map.estimate(&lat, &lon, &b, &sp);
            const bool fix = lat != 0 || lon != 0;
            checkOverspeed(fix ? sp * 3.6 : -1);
            m_lastKmh = fix ? sp * 3.6 : m_exlap.speedKmh();
            if (standing() != m_wasStanding) updateParked();
            const double avg = m_tripLog.averageConsumption() > 1 ? m_tripLog.averageConsumption() : m_exlap.consumption();
            m_carWatch.update(m_exlap.values(), m_exlap.outsideTemp(), m_lastKmh, lat, lon, fix ? b : -1, avg);
            const CarWatch::Eco eco = m_carWatch.eco();
            m_map.setEco(eco.value, eco.perHour, eco.ratio, eco.gear);
            if (!m_commuteChecked && m_carFix.valid) {
                m_commuteChecked = true;
                suggestCommute(m_carFix.lat, m_carFix.lon);
            }
        }
    }
    { // petrol stations on the map: checked every 5 s (it throttles itself)
        static QElapsedTimer fuelTick;
        if (!fuelTick.isValid() || fuelTick.elapsed() > 5000) {
            fuelTick.start();
            updateFuelMap();
        }
    }
    if (m_videoAsk.isValid() && !m_video.active()) pushVideoState(); // the seconds go on
    if (m_video.active()) { // newest video picture + time into the car screen
        if (m_video.frameSerial() != m_videoSerial) {
            m_videoSerial = m_video.frameSerial();
            m_videoMoved.start();
            m_screen.setVideoFrame(m_video.frame());
        }
        updateVideoHold();
        watchVideoStall();
        pushVideoState();
    }
    // Back-pressure: the HU acks every frame (OpenAuto allows 1 in flight).
    // Only render when the pipe is nearly empty so latency stays low.
    if (!m_queue.isEmpty() || m_encoder.pending() >= 3) return;
    // Power save: a picture that does not change is not encoded again (one
    // frame a second keeps the car happy). After 1 s without change, look for
    // changes only 5 times a second; a touch brings full speed back at once.
    const bool fullRate = !m_powerSave || qEnvironmentVariableIsSet("SAILAUTO_FULLFPS");
    const bool touched = m_lastTouch.isValid() && m_lastTouch.elapsed() < 1500;
    if (!fullRate && m_staticTicks >= 30 && !touched && (++m_skipTicks % 6) != 0) return;
    const QImage &img = m_screen.render();
    const bool same = !fullRate && img.size() == m_lastFrame.size() && img.format() == m_lastFrame.format()
                      && std::memcmp(img.constBits(), m_lastFrame.constBits(), size_t(img.byteCount())) == 0;
    if (same) {
        ++m_staticTicks;
        if (m_lastFrameClock.isValid() && m_lastFrameClock.elapsed() < 1000) return;
    } else {
        m_staticTicks = 0;
    }
    m_lastFrame = img;
    m_lastFrameClock.start();
    m_encoder.push(img, static_cast<quint64>(m_clock.nsecsElapsed() / 1000));
}

void Controller::onEncoded(const QByteArray &data, quint64 ts, bool config)
{
    m_queue.enqueue({data, ts, config});
    flush();
}

void Controller::flush()
{
    while (m_session && !m_queue.isEmpty() && m_session->canSendVideo()) {
        Packet p = m_queue.dequeue();
        if (p.config) m_session->sendVideoConfig(p.data);
        else {
            m_session->sendVideoFrame(p.data, p.ts);
            ++m_statFrames;
        }
        m_statBytes += p.data.size();
    }
    if (m_statClock.isValid() && m_statClock.elapsed() >= 2000) {
        const double s = m_statClock.elapsed() / 1000.0;
        m_fps = m_statFrames / s;
        m_kbps = m_statBytes * 8 / 1000.0 / s;
        m_screen.setStats(m_fps, m_kbps);
        m_statFrames = 0;
        m_statBytes = 0;
        m_statClock.restart();
        emit statsChanged();
    }
}

void Controller::onSessionClosed(const QString &reason)
{
    if (!m_session) return;
    const bool moving = m_drivingStatus > 0 && !standing();
    m_carNightKnown = m_exlapNightKnown = false; // next drive: the car decides anew
    m_carNightChanges = 0;
    m_carNightTimer.stop();
    m_exlap.detach();
    m_obd.stop();
    m_carWatch.detach();
    m_fuelLog.detach();
    m_audioTest.stop();
    m_beeper.stop();
    m_video.stop();                         // would go on over the phone speaker
    m_videoAsk.invalidate();
    m_videoSwitching = false;
    if (m_speaker.busy()) m_speaker.stop();
    m_radioTarget.clear();                  // no "not found" banner in the next session
    m_radioTuneTimer.stop();
    if (m_drTimer) m_drTimer->stop();
    stopRouter();
    m_mpris.stop();
    m_phoneStatus.stop();
    m_idleTimer.stop();
    stopPhonePosition();
    m_nav.stop();
    m_calls.stop();
    m_screen.setCall(CallInfo(), false);
    m_lastCall = CallInfo();
    m_pausedForCall = false;
    m_routerPausedForCall = false;
    m_routerRetrying = false;
    m_notify.stop();
    m_drivingStatus = -1;
    m_lastKmh = -1;
    m_gear = -1;
    m_screen.setParked(false);
    appendLog(QStringLiteral("Sitzung beendet: ") + reason);
    if (m_session->receivedBytes() > 0) {
        ++m_endings[reason + (moving ? QStringLiteral(" während der Fahrt") : QString())];
        m_lostClock.start();
        m_lostTries = 0;
    } else { // the plug was there, the car never spoke: a failed try, not a lost connection
        ++m_endings[QStringLiteral("Versuch ohne Antwort vom Auto")];
        ++m_lostTries;
    }
    // Car gone: end what we started for it (music apps, Pure Maps).
    if (m_closeIdle) {
        for (const QString &id : m_apps.startedByUs())
            if (m_apps.terminate(id) > 0) appendLog(QStringLiteral("App: %1 beendet (Auto getrennt)").arg(id));
        m_apps.clearStarted();
        m_own.stop();
    }
    if (m_carFix.valid) saveParked(m_carFix, true);
    m_tripLog.end();
    m_carFix = Fix();
    // Fresh audio state for the next connection
    m_carAudioOn = false;
    m_pausedForFocus = 0;
    if (m_session->receivedBytes() > 0) m_autoReplugs = 0;
    m_usbKick.stop();
    if (m_session->state() != aap::Session::Closed) appendLog(m_session->summary());
    logBalance();
    onVideoStop();
    m_session->disconnect(this);
    m_session->deleteLater();
    m_session = nullptr;
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->close();
        m_socket->deleteLater();
    }
    m_fps = m_kbps = 0;
    emit statsChanged();
    if (m_trace) {
        m_trace->text(QStringLiteral("--- Ende ---"));
        delete m_trace;
        m_trace = nullptr;
    }
    setStatus(m_server.isListening() ? QStringLiteral("Warte auf Head Unit")
              : m_usbWanted ? QStringLiteral("Warte auf USB") : QStringLiteral("Bereit"));
    const bool replug = m_replugOnClose;
    m_replugOnClose = false;
    if (m_usbWanted) {
        m_usbRetry.start(); // car may come back (ignition, replug)
        // Car went silent without a USB error: re-register so it sees a fresh device.
        if (replug && m_aoaRequested) {
            m_lastReplug.start();
            appendLog(QStringLiteral("USB: verbinde neu (Gerät kurz ab- und wieder anmelden)"));
            requestAoa(QStringLiteral("replug"));
        }
    }
}

// How stable was this drive? One look at the log instead of reading all of it.
void Controller::logBalance()
{
    if (Watchdog *w = Watchdog::instance()) {
        w->stop();
        appendLog(QStringLiteral("Bilanz: ") + w->summary());
    }
    appendLog(QStringLiteral("Bilanz: Netz ") + Services::takeStats());
    QStringList ends;
    int n = 0;
    for (auto it = m_endings.constBegin(); it != m_endings.constEnd(); ++it) {
        ends << QStringLiteral("%1x %2").arg(it.value()).arg(it.key());
        n += it.value();
    }
    if (n > 1) appendLog(QStringLiteral("Bilanz: %1 Sitzungen seit App-Start beendet: %2").arg(n).arg(ends.join(QStringLiteral(", "))));
}

static QString logDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SailAuto/Protokolle");
}

void Controller::openLogFile()
{
    QDir().mkpath(logDir());
    // keep the newest 30
    QFileInfoList old = QDir(logDir()).entryInfoList(QStringList() << QStringLiteral("sailauto-*.log"), QDir::Files, QDir::Name);
    while (old.size() >= 30) QFile::remove(old.takeFirst().filePath());
    m_logFile = new QFile(logDir() + QStringLiteral("/sailauto-%1.log")
                              .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))), this);
    if (!m_logFile->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        delete m_logFile;
        m_logFile = nullptr;
    }
}

QVariantList Controller::logFiles() const
{
    QVariantList out;
    const QFileInfoList files = QDir(logDir()).entryInfoList(QStringList() << QStringLiteral("sailauto-*.log"), QDir::Files,
                                                             QDir::Name | QDir::Reversed);
    static const char *days[] = {"Mo", "Di", "Mi", "Do", "Fr", "Sa", "So"};
    for (const QFileInfo &fi : files) {
        const QDateTime t = QDateTime::fromString(fi.completeBaseName().mid(9), QStringLiteral("yyyyMMdd-HHmmss"));
        QVariantMap m;
        m[QStringLiteral("path")] = fi.filePath();
        m[QStringLiteral("label")] = t.isValid() ? QStringLiteral("%1 %2").arg(QString::fromLatin1(days[(t.date().dayOfWeek() + 6) % 7]),
                                                                              t.toString(QStringLiteral("dd.MM. HH:mm")))
                                                 : fi.fileName();
        m[QStringLiteral("size")] = QStringLiteral("%1 KB").arg(qMax<qint64>(1, fi.size() / 1024));
        m[QStringLiteral("current")] = m_logFile && fi.filePath() == m_logFile->fileName();
        out.append(m);
    }
    return out;
}

QStringList Controller::readLogFile(const QString &path) const
{
    if (!path.startsWith(logDir() + QLatin1Char('/'))) return QStringList(); // only our own logs
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QStringList();
    QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), QString::SkipEmptyParts);
    if (lines.size() > 3000) lines = lines.mid(lines.size() - 3000);
    return lines;
}

void Controller::appendLog(const QString &line)
{
    const QString l = QTime::currentTime().toString(QStringLiteral("HH:mm:ss ")) + line;
    qInfo("%s", qPrintable(l));
    if (!m_logFile) openLogFile();
    if (m_logFile) {
        m_logFile->write(l.toUtf8() + '\n');
        m_logFile->flush();
    }
    if (m_trace) m_trace->text(line);
    m_log.append(l);
    while (m_log.size() > 200) m_log.removeFirst();
    emit logChanged();
}

void Controller::setStatus(const QString &s)
{
    m_status = s;
    emit statusChanged();
}

// Sun height above the horizon in degrees (simple solar position, ~0.5 deg)
double Controller::sunElevation(double lat, double lon, const QDateTime &utc)
{
    const double d = utc.toMSecsSinceEpoch() / 86400000.0 + 2440587.5 - 2451545.0; // days since J2000
    const double rad = M_PI / 180.0;
    const double g = (357.529 + 0.98560028 * d) * rad;
    const double q = 280.459 + 0.98564736 * d;
    const double L = (q + 1.915 * std::sin(g) + 0.020 * std::sin(2 * g)) * rad;
    const double e = (23.439 - 0.00000036 * d) * rad;
    const double ra = std::atan2(std::cos(e) * std::sin(L), std::cos(L)) / rad;
    const double dec = std::asin(std::sin(e) * std::sin(L));
    const double gmst = std::fmod(18.697374558 + 24.06570982441908 * d, 24.0);
    const double lha = (gmst * 15.0 + lon - ra) * rad;
    const double la = lat * rad;
    return std::asin(std::sin(la) * std::sin(dec) + std::cos(la) * std::cos(dec) * std::cos(lha)) / rad;
}

// The car's day/night: its display design from the light sensor (ExLAP
// displayNightDesign / System_DayNight, read every 3 s), else the Android
// Auto night signal. Short flickers (bridges) are ignored: dark after 3 s,
// light after 8 s.
void Controller::carNightSignal(bool n, bool fromExlap)
{
    if (fromExlap) {
        if (!m_exlapNightKnown) appendLog(QStringLiteral("Auto: Tag/Nacht kommt jetzt vom Lichtsensor (ExLAP)"));
        m_exlapNightKnown = true;
    } else if (m_exlapNightKnown) {
        return; // the display design decides
    }
    if (!m_carNightKnown || n != m_carNight)
        appendLog(n ? QStringLiteral("Auto meldet: Nacht") : QStringLiteral("Auto meldet: Tag"));
    m_carNight = n;
    if (!m_carNightKnown) { // first value counts at once
        m_carNightKnown = true;
        m_carNightStable = n;
        updateDayNight();
        return;
    }
    if (n == m_carNightStable) m_carNightTimer.stop();
    else if (!m_carNightTimer.isActive()) m_carNightTimer.start(n ? 3000 : 8000);
}

// Look: 0 automatic (the car's light sensor; the sun while the car says
// nothing), 1 always light, 2 always dark, 3 sun only, 4 car only.
// Highlight colour of the phone's ambience: dconf key of Sailfish OS (a string like "#e5b84d").
// SAILAUTO_AMBIENCE overrides it (tests). The colour is no personal data, it goes into the log once.
void Controller::readAmbience()
{
    QString v = QString::fromLocal8Bit(qgetenv("SAILAUTO_AMBIENCE"));
    if (!v.isEmpty()) {
        setAmbienceText(v);
        return;
    }
    QProcess *pr = new QProcess(this);
    connect(pr, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this, [this, pr](int, QProcess::ExitStatus) {
        pr->deleteLater();
        setAmbienceText(QString::fromUtf8(pr->readAllStandardOutput()));
    });
    connect(pr, static_cast<void (QProcess::*)(QProcess::ProcessError)>(&QProcess::error), this, [this, pr](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return; // else finished() follows
        pr->deleteLater();
        setAmbienceText(QString());
    });
    QTimer::singleShot(3000, pr, [pr]() { pr->kill(); });
    pr->start(QStringLiteral("dconf"), {QStringLiteral("read"), QStringLiteral("/desktop/jolla/theme/color/highlight")});
}

void Controller::setAmbienceText(QString v)
{
    v = v.trimmed();
    if (v.startsWith(QLatin1Char('\'')) && v.endsWith(QLatin1Char('\''))) v = v.mid(1, v.size() - 2);
    QColor c(v);
    if (!c.isValid() && v.startsWith(QLatin1String("#")) && v.size() == 9) // #AARRGGBB
        c = QColor(QLatin1Char('#') + v.mid(3));
    c.setAlpha(255);
    if (c != m_ambience) {
        const bool first = !m_ambienceRead;
        m_ambience = c;
        if (first || c.isValid()) appendLog(c.isValid() ? QStringLiteral("Look: Ambience-Farbe des Telefons %1").arg(c.name())
                                                        : QStringLiteral("Look: Ambience-Farbe nicht lesbar, nehme die Standardfarbe"));
    }
    m_ambienceRead = true;
    m_screen.setAmbience(QSettings().value(QStringLiteral("ui/ambience"), true).toBool() ? m_ambience : QColor());
}

void Controller::updateDayNight()
{
    QSettings st;
    const int theme = st.value(QStringLiteral("ui/theme"), 0).toInt();
    if (m_sunLat < 900) {
        const double el = sunElevation(m_sunLat, m_sunLon, QDateTime::currentDateTimeUtc());
        if (el < -3.0) m_sunNight = 1;            // civil dusk
        else if (el > -1.0 || m_sunNight < 0) m_sunNight = 0; // hysteresis around dusk
        m_darkWhy = QStringLiteral("Sonne %1°").arg(qRound(el));
    }
    const int remembered = st.value(QStringLiteral("daynight/last"), 0).toInt();
    bool night = remembered;
    QString why = QStringLiteral("zuletzt");
    const bool sunKnown = m_sunNight >= 0;
    // automatic: the light sensor (ExLAP), or the AA signal once it really switched;
    // a car that sends the same value all day (headlights on) does not decide alone
    const bool carDecides = m_carNightKnown && (theme == 4 || (theme == 0 && (m_exlapNightKnown || m_carNightChanges > 0)));
    if (carDecides) {
        night = m_carNightStable;
        why = m_exlapNightKnown ? QStringLiteral("Lichtsensor Auto") : QStringLiteral("Auto");
    } else if (sunKnown) {
        night = m_sunNight;
        why = m_darkWhy;
    } else if (theme != 3 && m_carNightKnown) {
        night = m_carNightStable;
        why = QStringLiteral("Auto, noch keine Position");
    }
    if (theme == 1) { night = false; why = QStringLiteral("immer hell"); }
    if (theme == 2) { night = true; why = QStringLiteral("immer dunkel"); }
    const bool dark = night;
    m_screen.setNightReason(why);
    if (int(dark) == m_shownNight) return;
    // Automatic switches at most every 10 s (no flicker at dusk); a new setting at once
    if (m_shownNight >= 0 && (theme == 0 || theme >= 3) && m_darkSwitchClock.isValid()
        && m_darkSwitchClock.elapsed() < 10000) {
        if (!m_darkRecheck) {
            m_darkRecheck = true;
            QTimer::singleShot(int(10000 - m_darkSwitchClock.elapsed()) + 50, this, [this]() {
                m_darkRecheck = false;
                updateDayNight();
            });
        }
        return;
    }
    if (m_shownNight >= 0 || m_session)
        appendLog(QStringLiteral("Anzeige: %1 (%2)").arg(dark ? QStringLiteral("dunkel") : QStringLiteral("hell"), why));
    const bool first = m_shownNight < 0;
    m_shownNight = dark;
    if (first) m_darkSwitchClock.invalidate();
    else m_darkSwitchClock.start();
    if (dark != bool(remembered)) st.setValue(QStringLiteral("daynight/last"), int(dark));
    m_map.setNight(dark);
    if (first || !m_mapEnabled) { m_screen.setNight(dark); return; }
    m_pendingDark = dark;
    m_darkWaitClock.start();
    m_darkSyncTimer.start();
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

QString Controller::exportTrips()
{
    QString err;
    const QString file = m_tripLog.exportCsv(&err);
    return file.isEmpty() ? QStringLiteral("Fehler: ") + err : file;
}

bool Controller::linkOn(const char *app)
{
    return QSettings().value(QStringLiteral("link/") + QLatin1String(app), true).toBool();
}

QVariantList Controller::services() const
{
    QVariantList out = Services::describe();
    for (int i = 0; i < out.size(); ++i) {
        QVariantMap m = out[i].toMap();
        m.insert(QStringLiteral("effective"), int(Services::mode(Services::Kind(i))));
        out[i] = m;
    }
    return out;
}

QString Controller::servicesSummary() const
{
    if (Services::offlineOnly()) return QStringLiteral("nur offline");
    int on = 0, off = 0, offline = 0;
    for (int i = 0; i < Services::Count; ++i) {
        const Services::Mode m = Services::mode(Services::Kind(i));
        if (m == Services::Off) ++off;
        else if (m == Services::Offline) ++offline;
        else ++on;
    }
    QStringList parts;
    if (on) parts << QStringLiteral("%1 online").arg(on);
    if (offline) parts << QStringLiteral("%1 Telefon").arg(offline);
    if (off) parts << QStringLiteral("%1 aus").arg(off);
    if (QFileInfo::exists(QStringLiteral("/usr/bin/harbour-osmscout-server"))) parts << QStringLiteral("OSM Scout Server");
    return parts.join(QStringLiteral(" · "));
}

SelfTest *Controller::selfTest()
{
    if (m_selfTest) return m_selfTest;
    m_selfTest = new SelfTest(this);
    connect(m_selfTest, &SelfTest::result, this, [this](const QString &key, bool ok, const QString &text) {
        appendLog(QStringLiteral("Dienste: %1 – %2 %3").arg(key, ok ? QStringLiteral("ok,") : QStringLiteral("FEHLER,"), text));
        emit serviceTested(key, ok, text);
    });
    connect(m_selfTest, &SelfTest::done, this, [this](const QString &summary) {
        appendLog(QStringLiteral("Selbsttest: ") + summary);
        emit selfTestDone(summary);
    });
    return m_selfTest;
}

void Controller::testService(const QString &key)
{
    for (int i = 0; i < Services::Count; ++i)
        if (Services::key(Services::Kind(i)) == key) selfTest()->run(Services::Kind(i));
}

void Controller::testAllServices()
{
    selfTest()->runAll();
}

QVariantList Controller::dependencies() const
{
    QVariantList out;
    auto add = [&out](const QString &name, bool found, const QString &note) {
        QVariantMap m;
        m.insert(QStringLiteral("name"), name);
        m.insert(QStringLiteral("found"), found);
        m.insert(QStringLiteral("note"), note);
        out.append(m);
    };
    auto exists = [](const char *p) { return QFileInfo::exists(QString::fromLatin1(p)); };
    QString why;
    const bool hw = DroidMediaEncoder::available(&why);
    add(QStringLiteral("Video-Chip (droidmedia)"), hw, hw ? QStringLiteral("Bild über den Video-Chip") : QStringLiteral("Software-Encoder (") + why + QLatin1Char(')'));
    add(QStringLiteral("OSM Scout Server"), exists("/usr/bin/harbour-osmscout-server"),
        QStringLiteral("Karte, Route und Suche ohne Internet"));
    add(QStringLiteral("Pure Maps"), exists("/usr/bin/harbour-pure-maps"), QStringLiteral("Navigation, wenn die eigene aus ist"));
    add(QStringLiteral("TuneBridge"), TuneBridgeSource::installed(), QStringLiteral("Listen und Suche"));
    add(QStringLiteral("Sailcast"), AppSources::sailcastInstalled(), QStringLiteral("Podcast-Abos"));
    add(QStringLiteral("SailWave"), !AppSources::sailwaveStations().isEmpty(), QStringLiteral("deine Radiosender"));
    add(QStringLiteral("Fahrzeugdaten (ExLAP)"), m_exlap.active(),
        m_exlap.status().isEmpty() ? QStringLiteral("nur VW-Konzern, bei Verbindung") : m_exlap.status());
    add(QStringLiteral("USB-Dienste"), exists("/usr/lib/systemd/system/harbour-sailauto-aoa.service"),
        QStringLiteral("Auto per USB-Kabel"));
    return out;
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

bool Controller::currentPosition(double *lat, double *lon)
{
    double b, sp;
    if (m_map.estimate(lat, lon, &b, &sp) || (*lat != 0 && *lon != 0)) return true;
    if (m_parked.valid) { *lat = m_parked.lat; *lon = m_parked.lon; return true; }
    return false;
}

void Controller::searchFuel(bool forBanner)
{
    double lat = 0, lon = 0;
    if (!currentPosition(&lat, &lon)) {
        m_screen.setSearchResults({}, false, QStringLiteral("Noch keine Position"));
        return;
    }
    m_fuelForBanner = forBanner;
    m_fuel.search(lat, lon, QSettings().value(QStringLiteral("fuel/type"), QStringLiteral("DIE")).toString());
}

// Range below "fuel/mapKm" (100 km): petrol stations on the map, new around
// every 5 km or 10 minutes; off again after refuelling.
void Controller::updateFuelMap()
{
    const int limitKm = QSettings().value(QStringLiteral("fuel/mapKm"), 100).toInt();
    const double km = m_exlap.rangeKm(), pct = m_exlap.tankPercent();
    bool low = limitKm > 0 && (m_exlap.fuelWarning() || (km >= 0 ? km < limitKm : (pct >= 0 && pct < 15)));
    if (m_fuelMapOn && !low && km >= 0 && km < limitKm + 15 && limitKm > 0) low = true; // no flicker at the limit
    if (!low || !m_session) {
        if (m_fuelMapOn) {
            m_fuelMapOn = false;
            m_map.setFuelMarks({});
            appendLog(QStringLiteral("Tanken: Tankstellen von der Karte genommen"));
        }
        return;
    }
    double lat = 0, lon = 0;
    if (!currentPosition(&lat, &lon)) return;
    const double movedKm = std::hypot((lat - m_fuelMapLat) * 111.0, (lon - m_fuelMapLon) * 111.0 * std::cos(lat * M_PI / 180.0));
    if (m_fuelMapOn && movedKm < 5 && m_fuelMapClock.isValid() && m_fuelMapClock.elapsed() < 600000) return;
    if (m_fuelMapClock.isValid() && m_fuelMapClock.elapsed() < 20000) return; // at most every 20 s
    if (!m_fuelMapOn)
        appendLog(km >= 0 ? QStringLiteral("Tanken: Reichweite %1 km, Tankstellen auf die Karte").arg(qRound(km))
                          : QStringLiteral("Tanken: Tank %1 %, Tankstellen auf die Karte").arg(qRound(pct)));
    m_fuelMapOn = true;
    m_fuelMapLat = lat;
    m_fuelMapLon = lon;
    m_fuelMapClock.start();
    m_fuelMap.search(lat, lon, QSettings().value(QStringLiteral("fuel/type"), QStringLiteral("DIE")).toString());
}

// Speed cameras from OSM on the map; with mode 2 a banner about 20 s before
// one ahead (at least 300 m), once per camera until 2 km away again.
void Controller::updateSpeedCams()
{
    const int mode = QSettings().value(QStringLiteral("cams/mode"), 0).toInt();
    if (mode <= 0) {
        if (m_camShown) {
            m_camShown = false;
            m_camAlert = 0;
            m_map.setCamMarks({});
        }
        return;
    }
    double lat = 0, lon = 0, bearing = 0, speed = 0;
    m_map.estimate(&lat, &lon, &bearing, &speed); // the return value is not "have a fix"
    if (lat == 0 && lon == 0) return;
    m_cams.update(lat, lon);
    const double kmh = speed * 3.6;
    const double warnM = qBound(300.0, speed * 20.0, 1000.0);
    const double cosLat = std::cos(lat * M_PI / 180.0);
    QVector<MapView::CamMark> marks;
    const SpeedCam *ahead = nullptr;
    double aheadM = 0;
    bool alertStill = false;
    for (const SpeedCam &c : m_cams.cams()) {
        const double dx = (c.lon - lon) * 111320.0 * cosLat, dy = (c.lat - lat) * 110540.0;
        const double d = std::hypot(dx, dy);
        if (d > 25000) continue;
        const double bt = std::atan2(dx, dy) * 180.0 / M_PI; // 0 = north
        const double diff = std::fabs(std::remainder(bt - bearing, 360.0));
        if (d > 2000) m_camWarned.remove(c.id);
        if (c.id == m_camAlert && d < warnM * 1.5 && diff < 100) alertStill = true;
        if (mode >= 2 && kmh > 15 && d < warnM && diff < 35 && !m_camWarned.contains(c.id) && (!ahead || d < aheadM)) {
            ahead = &c;
            aheadM = d;
        }
        MapView::CamMark m;
        m.lat = c.lat;
        m.lon = c.lon;
        m.maxspeed = c.maxspeed;
        marks.append(m);
    }
    if (!alertStill) m_camAlert = 0;
    if (ahead) {
        m_camWarned.insert(ahead->id);
        m_camAlert = ahead->id;
        const int m50 = qMax(50, int(aheadM / 50) * 50);
        const bool over = ahead->maxspeed > 0 && kmh > ahead->maxspeed + 3;
        const QString title = (ahead->average ? QStringLiteral("Abschnittskontrolle in %1 m") : QStringLiteral("Blitzer in %1 m")).arg(m50);
        const QString body = ahead->maxspeed > 0 ? QStringLiteral("Tempo %1%2").arg(ahead->maxspeed).arg(over ? QStringLiteral(" – zu schnell!") : QString())
                                                 : QStringLiteral("Tempo nicht bekannt");
        m_screen.showNotification(QStringLiteral("Blitzer"), title, body, QStringLiteral("none"));
        if (over) warnBeep(3, 1200);
        else warnBeep(2, 988);
        m_overArmed = false; // this beep covers "too fast" too
        appendLog(QStringLiteral("Blitzer: Warnung (%1 m%2)").arg(m50).arg(over ? QStringLiteral(", zu schnell") : QString()));
    }
    for (MapView::CamMark &m : marks) {
        for (const SpeedCam &c : m_cams.cams())
            if (c.id == m_camAlert && c.lat == m.lat && c.lon == m.lon) m.alert = true;
    }
    m_map.setCamMarks(marks);
    m_camShown = true;
}

// Short beeps on the car's guidance channel: the car lowers the radio, the
// music from the phone goes on (focus goes back to it afterwards).
// Usual destination from here at this time (learnt from the trips): offer
// it once per connection; a tap on the banner starts the route
void Controller::suggestCommute(double lat, double lon)
{
    if (!m_ownNavEnabled || m_ownNav.active() || !QSettings().value(QStringLiteral("nav/commute"), true).toBool()) return;
    const QVariantMap u = m_tripLog.usualTrip(lat, lon, QDateTime::currentDateTime());
    if (u.isEmpty()) return;
    m_commute = u;
    // the log gets no place names
    appendLog(QStringLiteral("Pendel-Vorschlag: übliches Ziel (%1 Fahrten, meist um %2)")
                  .arg(u.value(QStringLiteral("count")).toInt()).arg(u.value(QStringLiteral("usual")).toString()));
    m_screen.showNotification(QStringLiteral("Navigation"), QStringLiteral("Wie üblich: %1?").arg(u.value(QStringLiteral("name")).toString()),
                              QStringLiteral("Antippen startet die Route · sonst meist um %1").arg(u.value(QStringLiteral("usual")).toString()),
                              QStringLiteral("emit:commute"));
}

void Controller::fuelLogged(double litres, double odo, double price, const QString &station)
{
    m_fuelLog.add(litres, odo > 0 ? odo : m_exlap.odometerKm(), price, station);
    if (!station.isEmpty()) QSettings().setValue(QStringLiteral("fuel/lastPrice"), price);
    const QLocale de(QLocale::German);
    // the log gets no place names
    appendLog(QStringLiteral("Tankbuch: %1 l zu %2 €/l%3").arg(de.toString(litres, 'f', 1)).arg(de.toString(price, 'f', 3))
                  .arg(station.isEmpty() ? QStringLiteral(" (letzter bekannter Preis)") : QString()));
    m_screen.showNotification(QStringLiteral("Tankbuch"), QStringLiteral("Getankt: ca. %1 l").arg(de.toString(litres, 'f', 0)),
                              QStringLiteral("%1%2 €/l · ca. %3 €").arg(station.isEmpty() ? QString() : station + QStringLiteral(" · "))
                                  .arg(de.toString(price, 'f', 3)).arg(de.toString(litres * price, 'f', 2)),
                              QStringLiteral("none"));
}

void Controller::warnBeep(int count, double hz)
{
    if (!m_session || m_audioTest.running() || m_beeper.running() || callBlocksAudio()) return;
    m_lastBeepClock.start();
    QString err;
    if (!m_beeper.beep(m_session, count, hz, m_carAudioOn ? 1 /*GAIN: media back*/ : 0, &err))
        appendLog(QStringLiteral("Piepton nicht möglich: ") + err);
}

// Over the speed limit (OSM / route) by more than "limit/beep" km/h for 2 s:
// two high beeps. Again only after being at or under the limit, or a new limit.
void Controller::checkOverspeed(double kmh)
{
    const int tol = QSettings().value(QStringLiteral("limit/beep"), 5).toInt(); // 0 = off
    const int limit = m_speedLimit.limit();
    if (limit != m_overLimit) { // new limit: new chance
        m_overLimit = limit;
        m_overArmed = true;
        m_overClock.invalidate();
    }
    if (tol <= 0 || limit <= 0 || kmh < 0) return;
    if (kmh <= limit) {
        m_overArmed = true;
        m_overClock.invalidate();
        return;
    }
    if (kmh <= limit + tol) {
        m_overClock.invalidate();
        return;
    }
    if (!m_overClock.isValid()) m_overClock.start();
    if (m_overArmed && m_overClock.elapsed() >= 2000) {
        m_overArmed = false;
        appendLog(QStringLiteral("Tempo: %1 statt %2 km/h, Piepton").arg(qRound(kmh)).arg(limit));
        warnBeep(2, 1320);
    }
}

// Low fuel (ExLAP): once per drive a banner with the cheapest station around
void Controller::checkFuel()
{
    const int warnKm = QSettings().value(QStringLiteral("fuel/warnKm"), 80).toInt();
    if (warnKm <= 0) return;
    const double km = m_exlap.rangeKm(), pct = m_exlap.tankPercent();
    const bool low = m_exlap.fuelWarning() || (km >= 0 ? km < warnKm : (pct >= 0 && pct < 10));
    if (!low) {
        if (km > warnKm + 50) m_fuelWarned = false; // refuelled
        return;
    }
    if (m_fuelWarned || !m_session) return;
    m_fuelWarned = true;
    appendLog(km >= 0 ? QStringLiteral("Tanken: Reichweite %1 km, suche Tankstellen").arg(qRound(km))
                      : QStringLiteral("Tanken: Tank %1 %, suche Tankstellen").arg(qRound(pct)));
    searchFuel(true);
}

// The settings that make sense in the car (Info page, tab "Einstellungen")
void Controller::refreshCarSettings()
{
    QSettings st;
    QVector<CarScreen::SettingRow> rows;
    auto add = [&](const QString &key, const QString &label, const QString &icon, const QStringList &opts,
                   const QVariantList &vals, const QVariant &cur) {
        CarScreen::SettingRow r;
        r.key = key;
        r.label = label;
        r.icon = icon;
        r.options = opts;
        r.values = vals;
        r.current = qMax(0, vals.indexOf(cur));
        rows.append(r);
    };
    const int theme = st.value(QStringLiteral("ui/theme"), 0).toInt();
    add(QStringLiteral("ui/theme"), QStringLiteral("Anzeige"), QStringLiteral("night"),
        {QStringLiteral("Auto"), QStringLiteral("Hell"), QStringLiteral("Dunkel")}, {0, 1, 2}, theme >= 3 ? 0 : theme);
    add(QStringLiteral("ui/look"), QStringLiteral("Look"), QStringLiteral("night"),
        {QStringLiteral("Standard"), QStringLiteral("VW Blau"), QStringLiteral("Sailfish"), QStringLiteral("Retro")},
        {0, 1, 2, 3}, qBound(0, st.value(QStringLiteral("ui/look"), 0).toInt(), 3));
    add(QStringLiteral("map/detail"), QStringLiteral("Karte"), QStringLiteral("map"),
        {QStringLiteral("Schlicht"), QStringLiteral("Ausführlich")}, {0, 1}, st.value(QStringLiteral("map/detail"), 0).toInt());
    add(QStringLiteral("map/hillshade"), QStringLiteral("Hangschatten"), QStringLiteral("terrain"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("map/hillshade"), false).toBool());
    add(QStringLiteral("map/buildings3d"), QStringLiteral("3D-Gebäude"), QStringLiteral("buildings"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("map/buildings3d"), false).toBool());
    add(QStringLiteral("fuel/type"), QStringLiteral("Sprit"), QStringLiteral("fuel"),
        {QStringLiteral("Diesel"), QStringLiteral("Super"), QStringLiteral("Gas")},
        {QStringLiteral("DIE"), QStringLiteral("SUP"), QStringLiteral("GAS")}, st.value(QStringLiteral("fuel/type"), QStringLiteral("DIE")).toString());
    add(QStringLiteral("fuel/warnKm"), QStringLiteral("Tankwarnung"), QStringLiteral("alert"),
        {QStringLiteral("Aus"), QStringLiteral("50 km"), QStringLiteral("80 km"), QStringLiteral("120 km")}, {0, 50, 80, 120},
        st.value(QStringLiteral("fuel/warnKm"), 80).toInt());
    add(QStringLiteral("limit/beep"), QStringLiteral("Piepton zu schnell"), QStringLiteral("speed"),
        {QStringLiteral("Aus"), QStringLiteral("ab +3 km/h"), QStringLiteral("ab +5 km/h"), QStringLiteral("ab +10 km/h")}, {0, 3, 5, 10},
        st.value(QStringLiteral("limit/beep"), 5).toInt());
    add(QStringLiteral("cams/mode"), QStringLiteral("Blitzer"), QStringLiteral("alert"),
        {QStringLiteral("Aus"), QStringLiteral("Auf Karte"), QStringLiteral("Karte + Warnung")}, {0, 1, 2},
        st.value(QStringLiteral("cams/mode"), 0).toInt());
    add(QStringLiteral("fuel/mapKm"), QStringLiteral("Tankstellen auf Karte"), QStringLiteral("map"),
        {QStringLiteral("Aus"), QStringLiteral("unter 50 km"), QStringLiteral("unter 100 km"), QStringLiteral("unter 150 km")}, {0, 50, 100, 150},
        st.value(QStringLiteral("fuel/mapKm"), 100).toInt());
    add(QStringLiteral("warn/ice"), QStringLiteral("Glättewarnung"), QStringLiteral("alert"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("warn/ice"), true).toBool());
    add(QStringLiteral("warn/pauseMin"), QStringLiteral("Pause-Erinnerung"), QStringLiteral("alert"),
        {QStringLiteral("Aus"), QStringLiteral("nach 1,5 h"), QStringLiteral("nach 2 h"), QStringLiteral("nach 3 h")}, {0, 90, 120, 180},
        st.value(QStringLiteral("warn/pauseMin"), 120).toInt());
    add(QStringLiteral("warn/eco"), QStringLiteral("Spar-Trainer"), QStringLiteral("fuel"),
        {QStringLiteral("Aus"), QStringLiteral("Anzeige"), QStringLiteral("Anzeige + Tipps")}, {0, 1, 2},
        st.value(QStringLiteral("warn/eco"), 2).toInt());
    add(QStringLiteral("nav/commute"), QStringLiteral("Übliches Ziel vorschlagen"), QStringLiteral("navigation"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("nav/commute"), true).toBool());
    add(QStringLiteral("warn/carCheck"), QStringLiteral("Auto-Check (Türen, Reifen, Service)"), QStringLiteral("car"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("warn/carCheck"), true).toBool());
    add(QStringLiteral("trips/summary"), QStringLiteral("Fahrt-Rückblick"), QStringLiteral("history"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("trips/summary"), true).toBool());
    add(QStringLiteral("ui/handControls"), QStringLiteral("Tasten bei Annäherung"), QStringLiteral("eye"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("ui/handControls"), true).toBool());
    add(QStringLiteral("ui/barPos"), QStringLiteral("Leiste"), QStringLiteral("apps"),
        {QStringLiteral("Links"), QStringLiteral("Unten"), QStringLiteral("Oben")}, {0, 1, 2},
        st.value(QStringLiteral("ui/barPos"), st.value(QStringLiteral("ui/barBottom"), false).toBool() ? 1 : 0).toInt());
    add(QStringLiteral("ui/handRail"), QStringLiteral("Leiste bei Annäherung"), QStringLiteral("apps"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("ui/handRail"), true).toBool());
    if (Speaker::installed())
        add(QStringLiteral("notify/read"), QStringLiteral("Vorlesen"), QStringLiteral("volume"),
            {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("notify/read"), true).toBool());
    add(QStringLiteral("notifyToCar"), QStringLiteral("Hinweise"), QStringLiteral("bell"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, m_notifyToCar);
    add(QStringLiteral("power/save"), QStringLiteral("Stromsparen"), QStringLiteral("battery"),
        {QStringLiteral("Aus"), QStringLiteral("An")}, {false, true}, st.value(QStringLiteral("power/save"), true).toBool());
    m_screen.setSettingRows(rows);
}

// Car data line for the Info page (ExLAP)
void Controller::refreshCarInfo()
{
    QStringList parts;
    if (m_exlap.rangeKm() >= 0) parts << QStringLiteral("%1%2 km").arg(m_exlap.rangeEstimated() ? QStringLiteral("ca. ") : QString()).arg(qRound(m_exlap.rangeKm()));
    if (m_exlap.tankPercent() >= 0) parts << QStringLiteral("Tank %1 %").arg(qRound(m_exlap.tankPercent()));
    if (m_exlap.outsideTemp() > -999) parts << QStringLiteral("%1 °C").arg(QLocale(QLocale::German).toString(m_exlap.outsideTemp(), 'f', 1));
    if (m_exlap.consumption() > 0) parts << QStringLiteral("%1 l/100 km").arg(QLocale(QLocale::German).toString(m_exlap.consumption(), 'f', 1));
    if (parts.isEmpty() && !m_exlap.status().isEmpty()) parts << QStringLiteral("ExLAP: ") + m_exlap.status();
    m_screen.setCarInfo(parts.join(QStringLiteral(" · ")));
}

void Controller::refreshTripStats()
{
    QVector<QPair<QString, double>> st;
    for (const QVariant &v : m_tripLog.trips(30)) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("cons")).toDouble() > 0)
            st.append(qMakePair(m.value(QStringLiteral("date")).toString(), m.value(QStringLiteral("cons")).toDouble()));
    }
    m_screen.setTripStats(st); // newest first
    const QVariantMap fs = funStats();
    const QVariantMap mo = fs.value(QStringLiteral("month")).toMap();
    QString line;
    if (mo.value(QStringLiteral("km")).toDouble() > 0) {
        const QLocale de(QLocale::German);
        line = QStringLiteral("%1: %2 km").arg(mo.value(QStringLiteral("name")).toString())
                   .arg(de.toString(mo.value(QStringLiteral("km")).toDouble(), 'f', mo.value(QStringLiteral("km")).toDouble() < 10 ? 1 : 0));
        if (mo.value(QStringLiteral("liters")).toDouble() > 0)
            line += QStringLiteral(" · %1 l · %2 € · %3 kg CO₂").arg(de.toString(mo.value(QStringLiteral("liters")).toDouble(), 'f', 1))
                        .arg(de.toString(mo.value(QStringLiteral("euro")).toDouble(), 'f', mo.value(QStringLiteral("euro")).toDouble() < 10 ? 2 : 0))
                        .arg(de.toString(mo.value(QStringLiteral("co2")).toDouble(), 'f', 0));
        if (fs.value(QStringLiteral("score")).toInt() >= 0)
            line += QStringLiteral(" · Effizienz %1 (Ø %2)").arg(fs.value(QStringLiteral("score")).toInt()).arg(fs.value(QStringLiteral("scoreAvg")).toInt());
        else if (!fs.value(QStringLiteral("grade")).toString().isEmpty())
            line += QStringLiteral(" · Fahrstil %1").arg(fs.value(QStringLiteral("grade")).toString());
    }
    m_screen.setStatsLine(line);
}

QVariantList Controller::carValues() const
{
    QVariantList out;
    const QVariantMap v = m_exlap.values();
    for (auto it = v.constBegin(); it != v.constEnd(); ++it) {
        QVariantMap m;
        m.insert(QStringLiteral("key"), it.key());
        m.insert(QStringLiteral("value"), it.value());
        out.append(m);
    }
    out.append(m_obd.rows());
    return out;
}

// OBD2 adapter: only while the car is connected (the plug sits in the car anyway)
void Controller::startObd()
{
    QSettings st;
    const int mode = st.value(QStringLiteral("obd/mode"), 0).toInt();
    const QString target = mode == Obd::Ble ? st.value(QStringLiteral("obd/ble")).toString() // empty: find it by name
                         : st.value(mode == Obd::Bluetooth ? QStringLiteral("obd/bt") : QStringLiteral("obd/host"),
                                    mode == Obd::Bluetooth ? QString() : QStringLiteral("192.168.0.10:35000")).toString();
    m_obd.start(Obd::Mode(qBound(0, mode, 3)), target);
}

QVariantList Controller::infoRows() const
{
    QStringList keys, vals;
    m_screen.infoLines(&keys, &vals);
    QVariantList out;
    for (int i = 0; i < keys.size(); ++i) {
        QVariantMap m;
        m.insert(QStringLiteral("key"), keys[i]);
        m.insert(QStringLiteral("value"), vals.value(i));
        out.append(m);
    }
    return out;
}

// Statistics for fun: month totals with litres, money and CO2, records, a
// driving-style grade, when you drive, and when the next refuel / service is due
QVariantMap Controller::funStats() const
{
    QSettings st;
    const QString type = st.value(QStringLiteral("fuel/type"), QStringLiteral("DIE")).toString();
    const double price = st.value(QStringLiteral("fuel/lastPrice"), 1.60).toDouble();
    const double co2PerL = type == QLatin1String("SUP") ? 2.37 : type == QLatin1String("GAS") ? 2.0 : 2.65;
    const QJsonArray trips = m_tripLog.rawTrips();
    const QDateTime now = QDateTime::currentDateTime();
    static const char *months[] = {"Jänner", "Februar", "März", "April", "Mai", "Juni", "Juli", "August",
                                   "September", "Oktober", "November", "Dezember"};
    double mKm = 0, mL = 0, mMin = 0, tKm = 0, tL = 0, km30 = 0;
    int mTrips = 0;
    QVector<int> heat(7 * 24, 0);
    QVariantMap longest, thrifty, fastest, coldest, smooth;
    double bestSmooth = 1e9;
    QString lastGrade;
    auto grade = [](double eventsPer10km) {
        return eventsPer10km < 0.5 ? QStringLiteral("A") : eventsPer10km < 1.5 ? QStringLiteral("B")
               : eventsPer10km < 3 ? QStringLiteral("C") : eventsPer10km < 5 ? QStringLiteral("D") : QStringLiteral("E");
    };
    auto rec = [](const QJsonObject &t, const QString &value) {
        QVariantMap m;
        const QDateTime s = QDateTime::fromString(t.value(QStringLiteral("start")).toString(), Qt::ISODate);
        m.insert(QStringLiteral("value"), value);
        m.insert(QStringLiteral("when"), s.toString(QStringLiteral("dd.MM.yy")));
        const QString from = t.value(QStringLiteral("from")).toString(), to = t.value(QStringLiteral("to")).toString();
        m.insert(QStringLiteral("route"), (from.isEmpty() ? QStringLiteral("?") : from) + QStringLiteral(" → ") + (to.isEmpty() ? QStringLiteral("?") : to));
        return m;
    };
    const QLocale de(QLocale::German);
    for (int i = 0; i < trips.size(); ++i) {
        const QJsonObject t = trips[i].toObject();
        const QDateTime s = QDateTime::fromString(t.value(QStringLiteral("start")).toString(), Qt::ISODate);
        const QDateTime e = QDateTime::fromString(t.value(QStringLiteral("end")).toString(), Qt::ISODate);
        const double km = t.value(QStringLiteral("km")).toDouble();
        const double cons = t.value(QStringLiteral("cons")).toDouble(-1);
        const double l = cons > 0 ? km * cons / 100.0 : 0;
        tKm += km;
        tL += l;
        if (s.daysTo(now) < 30) km30 += km;
        if (s.date().year() == now.date().year() && s.date().month() == now.date().month()) {
            mKm += km; mL += l; ++mTrips;
            mMin += t.value(QStringLiteral("movingMin")).toInt();
        }
        // when: minutes per weekday / hour
        if (s.isValid() && e.isValid())
            for (QDateTime x = s; x < e && x.secsTo(e) > 0; x = x.addSecs(900))
                heat[(x.date().dayOfWeek() - 1) * 24 + x.time().hour()] += qMin(15, int(x.secsTo(e) / 60));
        if (longest.isEmpty() || km > longest.value(QStringLiteral("km")).toDouble()) {
            longest = rec(t, QStringLiteral("%1 km").arg(de.toString(km, 'f', 1)));
            longest.insert(QStringLiteral("km"), km);
        }
        if (cons > 0 && km >= 5 && (thrifty.isEmpty() || cons < thrifty.value(QStringLiteral("c")).toDouble())) {
            thrifty = rec(t, QStringLiteral("%1 l/100 km").arg(de.toString(cons, 'f', 1)));
            thrifty.insert(QStringLiteral("c"), cons);
        }
        const int vmax = t.value(QStringLiteral("maxKmh")).toInt();
        if (vmax > 0 && (fastest.isEmpty() || vmax > fastest.value(QStringLiteral("v")).toInt())) {
            fastest = rec(t, QStringLiteral("%1 km/h").arg(vmax));
            fastest.insert(QStringLiteral("v"), vmax);
        }
        if (t.contains(QStringLiteral("tempC"))) {
            const double tc = t.value(QStringLiteral("tempC")).toDouble();
            if (coldest.isEmpty() || tc < coldest.value(QStringLiteral("t")).toDouble()) {
                coldest = rec(t, QStringLiteral("%1 °C").arg(de.toString(tc, 'f', 1)));
                coldest.insert(QStringLiteral("t"), tc);
            }
        }
        if (t.contains(QStringLiteral("brakes")) && km >= 3) {
            const double ev = (t.value(QStringLiteral("brakes")).toInt() + t.value(QStringLiteral("accels")).toInt()
                               + t.value(QStringLiteral("kicks")).toInt()) / km * 10.0;
            if (lastGrade.isEmpty()) lastGrade = grade(ev);
            if (ev < bestSmooth) {
                bestSmooth = ev;
                smooth = rec(t, QStringLiteral("Note %1").arg(grade(ev)));
            }
        }
    }
    QVariantMap out;
    QVariantMap month;
    month.insert(QStringLiteral("name"), QString::fromUtf8(months[now.date().month() - 1]));
    month.insert(QStringLiteral("km"), mKm);
    month.insert(QStringLiteral("liters"), mL);
    month.insert(QStringLiteral("euro"), mL * price);
    month.insert(QStringLiteral("co2"), mL * co2PerL);
    month.insert(QStringLiteral("trips"), mTrips);
    month.insert(QStringLiteral("hours"), mMin / 60.0);
    out.insert(QStringLiteral("month"), month);
    out.insert(QStringLiteral("totalKm"), tKm);
    out.insert(QStringLiteral("totalLiters"), tL);
    out.insert(QStringLiteral("earth"), tKm / 40075.0 * 100.0);        // % around the earth
    out.insert(QStringLiteral("moon"), tKm / 384400.0 * 100.0);        // % to the moon
    out.insert(QStringLiteral("price"), price);
    out.insert(QStringLiteral("grade"), lastGrade);
    {
        const double avgCons = m_tripLog.averageConsumption();
        int n = 0, sum = 0, last = -1;
        QString lastTip;
        QVariantMap lastParts;
        for (int i = 0; i < trips.size(); ++i) {
            QString tip;
            QVariantMap parts;
            const int sc = TripLog::score(trips[i].toObject(), avgCons, &tip, &parts);
            if (sc < 0) continue;
            if (last < 0) { last = sc; lastTip = tip; lastParts = parts; }
            if (n < 20) { sum += sc; ++n; }
        }
        out.insert(QStringLiteral("score"), last);
        out.insert(QStringLiteral("scoreAvg"), n ? qRound(double(sum) / n) : -1);
        out.insert(QStringLiteral("scoreTip"), lastTip);
        out.insert(QStringLiteral("scoreParts"), lastParts);
    }
    QVariantList records;
    auto addRec = [&records](const QString &title, const QString &icon, const QVariantMap &m) {
        if (m.isEmpty()) return;
        QVariantMap r = m;
        r.insert(QStringLiteral("title"), title);
        r.insert(QStringLiteral("icon"), icon);
        records.append(r);
    };
    addRec(QStringLiteral("Längste Fahrt"), QStringLiteral("navigation"), longest);
    addRec(QStringLiteral("Sparsamste Fahrt"), QStringLiteral("fuel"), thrifty);
    addRec(QStringLiteral("Schnellste Fahrt"), QStringLiteral("speed"), fastest);
    addRec(QStringLiteral("Kälteste Fahrt"), QStringLiteral("night"), coldest);
    addRec(QStringLiteral("Sanfteste Fahrt"), QStringLiteral("car"), smooth);
    out.insert(QStringLiteral("records"), records);
    QVariantList hv;
    for (int v : heat) hv.append(v);
    out.insert(QStringLiteral("heat"), hv);
    // Forecasts from the average of the last 30 days
    const double perDay = km30 / 30.0;
    out.insert(QStringLiteral("kmPerDay"), perDay);
    if (perDay > 0.5 && m_exlap.rangeKm() > 0) {
        const QDate d = now.date().addDays(int(m_exlap.rangeKm() / perDay));
        out.insert(QStringLiteral("refuel"), QStringLiteral("in ca. %1 km, etwa am %2").arg(qRound(m_exlap.rangeKm())).arg(d.toString(QStringLiteral("dd.MM."))));
    }
    const QVariantMap vals = m_exlap.values();
    const double svcKm = vals.value(QStringLiteral("serviceOil/distance")).toDouble();
    const double svcDays = vals.value(QStringLiteral("serviceOil/time")).toDouble();
    if (svcKm > 0 || svcDays > 0) {
        int days = svcDays > 0 ? int(svcDays) : 99999;
        if (perDay > 0.5 && svcKm > 0) days = qMin(days, int(svcKm / perDay));
        out.insert(QStringLiteral("service"), QStringLiteral("Ölservice in %1 km / %2 Tagen – etwa %3")
                                                  .arg(de.toString(svcKm, 'f', 0)).arg(int(svcDays))
                                                  .arg(now.date().addDays(days).toString(QStringLiteral("MMMM yyyy"))));
    }
    if (m_exlap.odometerKm() > 0) out.insert(QStringLiteral("odo"), m_exlap.odometerKm());
    return out;
}

// At the destination / when parking: the drive in one card (once per drive)
void Controller::showTripSummary(const QString &why)
{
    if (m_summaryShown || !m_session || !QSettings().value(QStringLiteral("trips/summary"), true).toBool()) return;
    const QJsonObject t = m_tripLog.current();
    const double km = t.value(QStringLiteral("km")).toDouble();
    if (km < 1.0) return;
    m_summaryShown = true;
    const QLocale de(QLocale::German);
    const int min = t.value(QStringLiteral("minutes")).toInt();
    const int moving = t.value(QStringLiteral("movingMin")).toInt();
    QStringList lines;
    lines << QStringLiteral("%1 km in %2").arg(de.toString(km, 'f', 1))
                 .arg(min >= 60 ? QStringLiteral("%1 h %2 min").arg(min / 60).arg(min % 60) : QStringLiteral("%1 min").arg(min));
    QString speed = moving > 0 ? QStringLiteral("Ø %1 km/h").arg(qRound(km * 60 / moving)) : QString();
    if (t.value(QStringLiteral("maxKmh")).toInt() > 0) speed += QStringLiteral(" · max %1 km/h").arg(t.value(QStringLiteral("maxKmh")).toInt());
    if (!speed.isEmpty()) lines << speed;
    const double cons = t.value(QStringLiteral("cons")).toDouble(-1);
    if (cons > 0) {
        QSettings st;
        const double price = st.value(QStringLiteral("fuel/lastPrice"), 1.60).toDouble();
        const double l = km * cons / 100.0;
        const double avg = m_tripLog.averageConsumption();
        QString c = QStringLiteral("%1 l/100 km · %2 l · %3 €").arg(de.toString(cons, 'f', 1)).arg(de.toString(l, 'f', 1))
                        .arg(de.toString(l * price, 'f', 2));
        if (avg > 0) c += QStringLiteral(" (Ø %1)").arg(de.toString(avg, 'f', 1));
        lines << c;
    }
    if (t.contains(QStringLiteral("brakes"))) {
        const Exlap::DriveStats d = m_exlap.driveStats();
        lines << QStringLiteral("Bremsen %1× · Gas %2× kräftig · Kurve %3 g")
                     .arg(t.value(QStringLiteral("brakes")).toInt()).arg(t.value(QStringLiteral("accels")).toInt())
                     .arg(de.toString(d.maxLatG, 'f', 2));
    }
    QString tip;
    const int score = TripLog::score(t, m_tripLog.averageConsumption(), &tip);
    const QString dest = t.value(QStringLiteral("dest")).toString();
    m_screen.showSummary(why == QLatin1String("Ziel erreicht") && !dest.isEmpty() ? QStringLiteral("Angekommen: ") + dest
                                                                                  : QStringLiteral("Deine Fahrt"),
                         lines, score, score >= 0 ? tip : QString());
    appendLog(QStringLiteral("Fahrt-Rückblick (%1): %2 km%3").arg(why).arg(de.toString(km, 'f', 1))
                  .arg(score >= 0 ? QStringLiteral(", Effizienz %1").arg(score) : QString()));
}

bool Controller::readAloudOn() const
{
    return Speaker::installed() && QSettings().value(QStringLiteral("notify/read"), true).toBool();
}

void Controller::updateUnreadUi()
{
    m_screen.setUnread(readAloudOn() ? m_unread.size() : 0, m_speaker.busy());
}

// Voice key / bell: the new notifications aloud (again: stop)
void Controller::readUnread()
{
    if (!readAloudOn()) return;
    if (m_speaker.busy()) {
        m_speaker.stop();
        appendLog(QStringLiteral("Vorlesen: gestoppt"));
        if (m_readPausedMusic) { m_readPausedMusic = false; m_mpris.play(); }
        updateUnreadUi();
        return;
    }
    QStringList parts;
    if (m_unread.isEmpty()) {
        parts << QStringLiteral("Keine neuen Nachrichten.");
    } else {
        parts << (m_unread.size() == 1 ? QStringLiteral("Eine neue Nachricht.") : QStringLiteral("%1 neue Nachrichten.").arg(m_unread.size()));
        for (const Unread &u : m_unread)
            parts << QStringLiteral("%1. %2. %3").arg(u.app, u.title, u.body.left(400));
    }
    // Log only how many (the log may be shared)
    appendLog(QStringLiteral("Vorlesen: %1 Nachricht(en)").arg(m_unread.size()));
    m_unread.clear();
    m_speaker.say(parts);
    updateUnreadUi();
}

QVariantList Controller::favorites() const
{
    return QSettings().value(QStringLiteral("nav/favorites")).toList();
}

void Controller::saveFavorites(const QVariantList &l)
{
    QSettings().setValue(QStringLiteral("nav/favorites"), l);
    pushDestinations();
    emit destinationsChanged();
}

void Controller::addFavorite(const QString &name, const QString &address)
{
    if (address.trimmed().isEmpty()) return;
    QVariantList l = favorites();
    QVariantMap m;
    m.insert(QStringLiteral("name"), name.trimmed().isEmpty() ? address.trimmed() : name.trimmed());
    m.insert(QStringLiteral("address"), address.trimmed());
    l.append(m);
    saveFavorites(l);
}

void Controller::removeFavorite(int index)
{
    m_pendingFav = -1; // indices shift
    QVariantList l = favorites();
    if (index < 0 || index >= l.size()) return;
    l.removeAt(index);
    saveFavorites(l);
}

QString Controller::currentDestination() const
{
    return m_ownNav.active() ? m_ownNav.destTitle() : QString();
}

void Controller::renameFavorite(int index, const QString &name)
{
    QVariantList l = favorites();
    if (index < 0 || index >= l.size() || name.trimmed().isEmpty()) return;
    QVariantMap m = l[index].toMap();
    m.insert(QStringLiteral("name"), name.trimmed());
    l[index] = m;
    saveFavorites(l);
}

bool Controller::addCurrentDestinationAsFavorite(const QString &name)
{
    if (!m_ownNav.active() || m_ownNav.destTitle().isEmpty()) return false;
    QVariantList l = favorites();
    QVariantMap m;
    m.insert(QStringLiteral("name"), name.trimmed().isEmpty() ? m_ownNav.destTitle() : name.trimmed());
    m.insert(QStringLiteral("address"), m_ownNav.destTitle());
    m.insert(QStringLiteral("lat"), m_ownNav.destLat());
    m.insert(QStringLiteral("lon"), m_ownNav.destLon());
    l.append(m);
    saveFavorites(l);
    return true;
}

void Controller::updateRouteWeather()
{
    if (!m_weatherEnabled || !m_ownNav.active()) {
        m_weather.clearRoute();
        return;
    }
    QVector<WeatherClient::RouteSample> pts;
    for (const Navigator::Sample &s : m_ownNav.samplesAhead(25000, 8)) pts.append({s.lat, s.lon, s.km, s.secs});
    if (pts.size() < 2) m_weather.clearRoute();
    else m_weather.setRoute(pts, m_ownNav.destTitle());
}

CarScreen::Note *Controller::findNote(int id)
{
    for (CarScreen::Note &n : m_notes)
        if (n.id == id) return &n;
    return nullptr;
}

void Controller::pushNotes()
{
    m_screen.setNotes(m_notes, readAloudOn());
    m_screen.setQuickReplies(quickReplies());
}

// Quick replies: own list (app, Dienste page; one per line) and, with a
// route running, one with the arrival time first.
QStringList Controller::quickReplies() const
{
    QStringList out;
    if (m_ownNav.active() && m_ownNav.state().destSeconds > 0) {
        const QTime eta = QTime::currentTime().addSecs(int(m_ownNav.state().destSeconds));
        out << QStringLiteral("Bin unterwegs, Ankunft ca. %1.").arg(eta.toString(QStringLiteral("HH:mm")));
    }
    const QString own = QSettings().value(QStringLiteral("notify/replies")).toString();
    const QStringList lines = own.trimmed().isEmpty()
        ? QStringList{QStringLiteral("Bin am Fahren, melde mich später."), QStringLiteral("Ok, passt."),
                      QStringLiteral("Rufe gleich zurück."), QStringLiteral("Bin gleich da."), QStringLiteral("Danke!")}
        : own.split(QLatin1Char('\n'));
    for (const QString &l : lines)
        if (!l.trimmed().isEmpty() && out.size() < 6) out << l.trimmed();
    return out;
}

// Reply possible: SMS notifications whose title is a number or a contact's name
QString Controller::smsNumberFor(const QString &app, const QString &title, const QString &category) const
{
    const bool sms = category.startsWith(QStringLiteral("x-nemo.messaging.sms")) || category.startsWith(QStringLiteral("x-nemo.messaging.mms"))
                     || (category.isEmpty() && (app == QLatin1String("Nachrichten") || app == QLatin1String("Messages")));
    if (!sms) return QString();
    const QString t = title.trimmed();
    static const QRegularExpression numRe(QStringLiteral("^\\+?[0-9][0-9 ()/-]{3,}$"));
    if (numRe.match(t).hasMatch()) {
        QString n = t;
        n.remove(QRegularExpression(QStringLiteral("[ ()/-]")));
        return n;
    }
    for (const PhoneContact &k : m_phonebook.contacts()) {
        if (k.name.compare(t, Qt::CaseInsensitive) != 0 || k.numbers.isEmpty()) continue;
        for (int i = 0; i < k.numbers.size(); ++i) // a mobile number first
            if (k.labels.value(i).contains(QStringLiteral("Mobil"), Qt::CaseInsensitive)) return QString(k.numbers[i]).remove(QRegularExpression(QStringLiteral("[ ()/-]")));
        return QString(k.numbers.first()).remove(QRegularExpression(QStringLiteral("[ ()/-]")));
    }
    return QString();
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
