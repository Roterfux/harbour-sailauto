// Glue between network, protocol session, car UI renderer and encoder.
// Exposed to QML as "controller".
#pragma once

#include <functional>

#include "aap/session.h"
#include "aap/trace.h"
#include "audio/audiotest.h"
#include "audio/audiorouter.h"
#include "media/mprisclient.h"
#include "media/ownplayer.h"
#include "media/appsources.h"
#include "media/tunebridge.h"
#include "nav/vehicles.h"
#include "nav/traffic.h"
#include "nav/speedlimit.h"
#include "phone/phonestatus.h"
#include "phone/notificationwatcher.h"
#include "phone/callmonitor.h"
#include "phone/phonebook.h"
#include "apps/appcatalog.h"
#include "nav/puremaps.h"
#include "nav/mapview.h"
#include "nav/geosearch.h"
#include "nav/navigator.h"
#include "weather/weather.h"
#include "video/carscreen.h"
#include "video/h264encoder.h"
#include "trips/triplog.h"
#include "car/exlap.h"
#include "car/obd.h"
#include "nav/fuelprices.h"
#include "car/carwatch.h"
#include "trips/fuellog.h"
#include "phone/speaker.h"
#include "phone/smssender.h"
#include "media/piped.h"
#include "media/videoplayer.h"
#include "media/ytdlp.h"
#include "media/radioart.h"
#include "media/radionow.h"
#include "net/selftest.h"
#include "nav/speedcams.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QVariant>
#include <QPointer>
#include <QQueue>
#include <QStringList>
#include <QTcpServer>
#include <QTimer>
#include <QColor>

class QTcpSocket;

class Controller : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool listening READ listening NOTIFY listeningChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY statusChanged)
    Q_PROPERTY(bool streaming READ streaming NOTIFY statusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString headUnit READ headUnit NOTIFY statusChanged)
    Q_PROPERTY(QStringList addresses READ addresses NOTIFY listeningChanged)
    Q_PROPERTY(int port READ port CONSTANT)
    Q_PROPERTY(QString certDir READ certDir CONSTANT)
    Q_PROPERTY(QString certBackupDir READ certBackupDir CONSTANT)
    Q_PROPERTY(bool customCert READ customCert NOTIFY listeningChanged)
    Q_PROPERTY(QString certWarning READ certWarning NOTIFY certWarningChanged)
    Q_PROPERTY(QStringList logLines READ logLines NOTIFY logChanged)
    Q_PROPERTY(double fps READ fps NOTIFY statsChanged)
    Q_PROPERTY(double kbps READ kbps NOTIFY statsChanged)
    Q_PROPERTY(bool usbActive READ usbActive NOTIFY listeningChanged)
    Q_PROPERTY(QString traceDir READ traceDir NOTIFY statusChanged)
    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(bool soundToCar READ soundToCar WRITE setSoundToCar NOTIFY soundToCarChanged)
    Q_PROPERTY(bool autostart READ autostart WRITE setAutostart NOTIFY autostartChanged)
    Q_PROPERTY(bool notifyToCar READ notifyToCar WRITE setNotifyToCar NOTIFY notifyToCarChanged)
    // Where the car was parked (last car GPS fix when the connection ended)
    Q_PROPERTY(bool parkedValid READ parkedValid NOTIFY parkedChanged)
    Q_PROPERTY(double parkedLat READ parkedLat NOTIFY parkedChanged)
    Q_PROPERTY(double parkedLon READ parkedLon NOTIFY parkedChanged)
    Q_PROPERTY(double parkedAccuracy READ parkedAccuracy NOTIFY parkedChanged)
    Q_PROPERTY(QString parkedTime READ parkedTime NOTIFY parkedChanged)
    // Navigation destinations (phone page "Ziele")
    Q_PROPERTY(QString homeAddress READ homeAddress WRITE setHomeAddress NOTIFY destinationsChanged)
    Q_PROPERTY(QString workAddress READ workAddress WRITE setWorkAddress NOTIFY destinationsChanged)
    // Live map on the car's navigation page (optional, experimental)
    Q_PROPERTY(bool mapEnabled READ mapEnabled WRITE setMapEnabled NOTIFY mapChanged)
    Q_PROPERTY(QString mapUrl READ mapUrl WRITE setMapUrl NOTIFY mapChanged)
    Q_PROPERTY(bool weatherEnabled READ weatherEnabled WRITE setWeatherEnabled NOTIFY weatherChanged)
    // true: SailAuto navigates itself; false: Pure Maps
    Q_PROPERTY(bool ownNavigation READ ownNavigation WRITE setOwnNavigation NOTIFY ownNavigationChanged)
    Q_PROPERTY(bool closeIdlePlayers READ closeIdlePlayers WRITE setCloseIdlePlayers NOTIFY closeIdleChanged)

public:
    explicit Controller(QObject *parent = nullptr);
    ~Controller() override;

    Q_INVOKABLE bool startListening();
    Q_INVOKABLE void stopListening();
    Q_INVOKABLE void disconnectHeadUnit();
    Q_INVOKABLE void clearLog();
    Q_INVOKABLE QString ytDlpInfo(); // for the services page
    // Earlier logs: [{path, label}] newest first; lines of one file
    Q_INVOKABLE QVariantList logFiles() const;
    Q_INVOKABLE QStringList readLogFile(const QString &path) const;
    // Trip log for the phone page "Fahrten"
    Q_INVOKABLE QVariantList trips() const { return m_tripLog.trips(); }
    Q_INVOKABLE QString exportTrips();
    Q_INVOKABLE void clearTrips() { m_tripLog.clear(); }
    // Dienste page: outside servers and links to other apps
    Q_INVOKABLE QVariantList services() const;
    // Statistics page
    Q_INVOKABLE QVariantList carSamples(int days) const { return m_tripLog.samples(days); }
    Q_INVOKABLE QVariantList carValues() const;   // all current car values (ExLAP)
    Q_INVOKABLE QVariantList infoRows() const;    // as on the car's Info page
    Q_INVOKABLE QVariantMap funStats() const;
    // Tankbuch (refuels found from the tank level)
    Q_INVOKABLE QVariantList fuelLogEntries() const { return m_fuelLog.entries(); }
    Q_INVOKABLE QVariantMap fuelLogSummary() const { return m_fuelLog.summary(); }
    Q_INVOKABLE bool removeFuelEntry(double t) { return m_fuelLog.remove(qint64(t)); }
    // Favourite destinations {name, address, lat, lon}
    Q_INVOKABLE QVariantList favorites() const;
    Q_INVOKABLE void addFavorite(const QString &name, const QString &address);
    Q_INVOKABLE void removeFavorite(int index);
    Q_INVOKABLE bool addCurrentDestinationAsFavorite(const QString &name = QString()); // name empty: the destination's own
    Q_INVOKABLE void renameFavorite(int index, const QString &name);
    Q_INVOKABLE QString currentDestination() const; // empty without a route     // month, records, style, when you drive, forecasts
    Q_INVOKABLE void testService(const QString &key);
    Q_INVOKABLE void testAllServices();
    Q_INVOKABLE QVariantList dependencies() const;
    // Simple settings for the settings page (stored in QSettings, applied at once):
    // map/marker see nav/vehicles.cpp (0 car 1 arrow), map/range -1 near 0 normal 1 far, map/smooth, power/save
    Q_INVOKABLE QVariant setting(const QString &key, const QVariant &fallback) const;
    Q_INVOKABLE void setSetting(const QString &key, const QVariant &value);
    Q_INVOKABLE int trafficRequests() const { return m_traffic.requestsThisMonth(); }
    // Sound test: "media" (melody, 60 s or until stopped) or "guidance" (3 beeps).
    Q_INVOKABLE void soundTest(const QString &kind);
    Q_INVOKABLE void stopSoundTest();
    // USB: Android Open Accessory via /dev/usb_accessory (needs tools/aoa-gadget.sh on).
    Q_INVOKABLE bool startUsb();
    Q_INVOKABLE void stopUsb();
    // Like re-plugging the cable (car stays silent on a reused connection).
    Q_INVOKABLE void replugUsb();
    // Phone silent after SailAuto? Move streams stuck on the silent sink back.
    Q_INVOKABLE void repairAudio();
    // App was launched by the autostart watcher (argument --autostart).
    void startedByCar();
    // Apps for the car screen (phone page "Apps fürs Auto")
    Q_INVOKABLE QVariantList installedApps();
    Q_INVOKABLE void setCarApp(const QString &id, bool on);

    bool listening() const { return m_server.isListening(); }
    bool usbActive() const { return m_usbWanted; }
    QString traceDir() const { return m_lastTraceDir; }
    bool soundToCar() const { return m_soundToCar; }
    QString version() const { return QStringLiteral(APP_VERSION); }
    void setSoundToCar(bool on);
    bool autostart() const { return m_autostart; }
    void setAutostart(bool on);
    bool notifyToCar() const { return m_notifyToCar; }
    bool parkedValid() const { return m_parked.valid; }
    double parkedLat() const { return m_parked.lat; }
    double parkedLon() const { return m_parked.lon; }
    double parkedAccuracy() const { return m_parked.acc; }
    QString parkedTime() const;
    Q_INVOKABLE QString vehicleName(int kind) const { return kind < Vehicles::count() ? Vehicles::name(kind) : QString(); }
    QString homeAddress() const { return m_home; }
    QString workAddress() const { return m_work; }
    void setHomeAddress(const QString &a);
    void setWorkAddress(const QString &a);
    bool mapEnabled() const { return m_mapEnabled; }
    void setMapEnabled(bool on);
    QString mapUrl() const { return m_map.tileUrl(); }
    void setMapUrl(const QString &u);
    bool weatherEnabled() const { return m_weatherEnabled; }
    bool ownNavigation() const { return m_ownNavEnabled; }
    void setOwnNavigation(bool on);
    void setWeatherEnabled(bool on);
    bool closeIdlePlayers() const { return m_closeIdle; }
    void setCloseIdlePlayers(bool on);
    void setNotifyToCar(bool on);
    bool connected() const { return m_session != nullptr; }
    bool streaming() const { return m_encoder.running(); }
    QString status() const { return m_status; }
    QString headUnit() const { return m_session ? m_session->headUnitName() : QString(); }
    QStringList addresses() const;
    int port() const { return m_port; }
    QString certDir() const { return m_certDir; }
    bool customCert() const;
    QString certBackupDir() const { return m_certBackupDir; }
    QString certSourceDir() const; // folder with cert.pem + key.pem, else m_certDir
    QStringList logLines() const { return m_log; }
    double fps() const { return m_fps; }
    double kbps() const { return m_kbps; }

signals:
    void ytDlpInfoChanged();
    void tripsChanged();
    void serviceTested(const QString &key, bool ok, const QString &text);
    void selfTestDone(const QString &summary);
    void listeningChanged();
    void certWarningChanged();
    void statusChanged();
    void logChanged();
    void statsChanged();
    void soundToCarChanged();
    void autostartChanged();
    void notifyToCarChanged();
    void parkedChanged();
    void destinationsChanged();
    void mapChanged();
    void weatherChanged();
    void ownNavigationChanged();
    void closeIdleChanged();

private:
    void onNewConnection();
    void attachTransport(QIODevice *io, const QString &label);
    void tryOpenUsb();
    bool requestAoa(const QString &cmd);
    QString aoaState() const;
    QString phoneBluetoothAddress(QString *why = nullptr) const;
    void fetchBluetoothAddress();
    QString m_btAddress, m_btWhy; // from BlueZ; why it has none
    void onSessionState(aap::Session::State s);
    void onVideoStart(const aap::VideoConfig &cfg);
    void onVideoStop();
    void onEncoded(const QByteArray &data, quint64 ts, bool config);
    void onSessionClosed(const QString &reason);
    void logBalance();
    QMap<QString, int> m_endings; // reason -> times since the app started
    void tick();
    void flush();
    void appendLog(const QString &line);
    void setStatus(const QString &s);

    struct Packet { QByteArray data; quint64 ts; bool config; };

    QTcpServer m_server;
    QPointer<QIODevice> m_socket; // TCP socket or USB accessory device
    bool m_usbWanted = false;
    QTimer m_usbRetry;
    bool m_aoaRequested = false;
    bool m_aoaReported = false;
    QElapsedTimer m_aoaWait;
    QTimer m_usbKick;          // car silent after USB open -> replug
    QElapsedTimer m_lastReplug;
    int m_autoReplugs = 0;
    void logOutage();
    QElapsedTimer m_lostClock; // since a running connection broke
    int m_lostTries = 0;       // tries since then the car did not answer
    bool m_replugOnClose = false; // car went silent: fresh USB enumeration after close
    QString m_lastUdcState;    // /sys/class/udc/*/state seen last
    QDateTime m_usbStartedAt;  // root state older than this is stale
    // Autostart
    bool m_autostart = false;
    QTimer m_carPoll;          // /run/harbour-sailauto/car written by the watcher
    QDateTime m_lastCarSeen;
    void checkCarSignal();
    void rememberCar(const QString &mac);
    aap::Session *m_session = nullptr;
    aap::Trace *m_trace = nullptr;
    QString m_traceBase, m_lastTraceDir;
    CarScreen m_screen;
    H264Encoder m_encoder;
    void watchPicture();
    QElapsedTimer m_lastSent; // last picture for the car
    bool m_pictureStuck = false;
    aap::VideoConfig m_videoCfg;
    QTimer m_frameTimer;
    AudioTest m_audioTest;
    AudioTest m_beeper;            // warning beeps (speed camera, too fast), music keeps going
    void playVehicleSound(const QString &why, double maxSecs = 0, int tries = 5);
    void warnBeep(int count, double hz);
    void fuelLogged(double litres, double odo, double price, const QString &station);
    QElapsedTimer m_overClock;     // over the limit since
    bool m_overArmed = true;       // beep again only after being under the limit
    int m_overLimit = 0;
    void checkOverspeed(double kmh);
    // Phone sound -> car media channel
    AudioRouter m_router;
    MprisClient m_mpris;
    PhoneStatus m_phoneStatus;
    AppCatalog m_apps;
    NotificationWatcher m_notify;
    PureMapsClient m_nav;
    MapView m_map;
    GeoSearch m_geo, m_homeGeo; // the second only looks up home, work and favourites for the map
    QString m_geoText;          // what m_geoResults belong to
    void updatePlaces();
    void keepPlace(const QString &address, double lat, double lon);
    void keepMarker();
    int m_mapPictures = 0; // how long the map takes to draw, for the log
    double m_mapMs = 0, m_mapMaxMs = 0;
    QSet<QString> m_placeUnknown; // addresses the search does not know, not asked again
    Navigator m_ownNav;
    bool m_ownNavEnabled = true;
    void pushNav();
    void positionForNav(double lat, double lon, double bearing, double speed);
    // Phone GPS: for the map/weather when the car sends no (fresh) position
    class QGeoPositionInfoSource *m_phonePos = nullptr;
    QElapsedTimer m_carFixClock;
    bool m_phonePosLogged = false;
    int m_posSourceIndex = 0;     // 0 = default source, then availableSources()[i-1]
    QTimer m_posSilence;
    void startPhonePosition();
    void stopPhonePosition();
    QVector<GeoResult> m_geoResults;
    GeoResult m_pendingPoi;
    WeatherClient m_weather;
    bool m_closeIdle = true;
    QTimer m_idleTimer;
    QElapsedTimer m_navUsed;   // Pure Maps last had a route
    bool m_weatherEnabled = true;
    bool m_mapEnabled = false;
    // Podcast player without a length (Sailcast): length from the feed's itunes:duration
    bool m_pcLookupOnly = false, m_pcLookupAsked = false;
    QElapsedTimer m_pcRetryClock; // feeds came without episodes: ask again, not too often
    QString m_pcLenTitle;
    qint64 m_pcLenMs = 0;
    qint64 podcastLengthMs(const QString &title);
    void pushNowPlaying();
    // Day / night: the car's night signal (only trusted once it has switched in
    // this session) and the sun at the current position
    bool m_carNight = false, m_carNightKnown = false;
    bool m_carNightStable = false;   // car signal after it stayed the same a while
    QTimer m_carNightTimer;          // debounce of the car signal
    int m_carNightChanges = 0;
    bool m_exlapNightKnown = false;  // the car's display design via ExLAP (light sensor), beats the AA signal
    void carNightSignal(bool night, bool fromExlap);
    double m_sunLat = 999, m_sunLon = 0;
    int m_sunNight = -1;             // with hysteresis: -1 unknown
    int m_shownNight = -1;
    int m_appliedTheme = -1;
    int m_pendingDark = -1;          // waits for the map to have its new colours
    QElapsedTimer m_darkSwitchClock; // the screen switched last (no flicker)
    QElapsedTimer m_darkWaitClock;
    QTimer m_darkSyncTimer;
    QString m_darkWhy;
    QTimer m_dayNightTimer;
    QTimer m_wxRouteTimer;   // weather along the route
    void updateRouteWeather();
    QTimer m_carDataTimer;   // car data (ExLAP) into trips + history
    void refreshTripStats();
    void showTripSummary(const QString &why);
    bool m_summaryShown = false;
    int m_pendingFav = -1; // search for a favourite running: its pick gives it coordinates
    void saveFavorites(const QVariantList &l);
    void updateDayNight();
    bool m_darkRecheck = false;
    SelfTest *m_selfTest = nullptr;
    SelfTest *selfTest();
    static bool linkOn(const char *app); // link to another app allowed (Dienste page)
    QString servicesSummary() const;
    static double sunElevation(double lat, double lon, const QDateTime &utc);
    QString m_home, m_work, m_pendingSearch;
    QStringList m_recentDest;
    void pushDestinations();
    void onNavSearch(const QString &text);
    void sendToPureMaps(const QString &text);
    QVector<MprisClient::Entry> m_browse;
    QString m_browseOf;        // the player these lists are from
    bool m_rootShown = false;  // the first page of the music list is on screen
    // Music list in the car: own sources (radio, files) + the player's lists
    OwnPlayer m_own;
    AppSources m_appSources;
    TripLog m_tripLog;
    Exlap m_exlap;
    Obd m_obd;            // ELM327 adapter on the diagnostic port (optional)
    void startObd();
    FuelPrices m_fuel;
    FuelPrices m_fuelMap;          // stations on the map while the range is low (own requests: the list stays)
    QElapsedTimer m_fuelMapClock;
    double m_fuelMapLat = 0, m_fuelMapLon = 0;
    bool m_fuelMapOn = false;
    void updateFuelMap();
    // Speed cameras (OSM): QSettings cams/mode 0 off, 1 on the map, 2 map + warning
    SpeedCams m_cams;
    CarWatch m_carWatch;            // ice, break, doors / tyres / service
    FuelLog m_fuelLog;              // Tankbuch
    FuelPrices m_fuelLogPrices;     // price at the station after a refuel
    double m_lastKmh = -1;
    bool m_commuteChecked = false;
    QVariantMap m_commute;          // the offered usual destination
    void suggestCommute(double lat, double lon);
    QSet<qint64> m_camWarned;
    qint64 m_camAlert = 0;
    bool m_camShown = false;
    void updateSpeedCams();
    // Notifications read aloud (Speech Note)
    Speaker m_speaker;
    // Notification history for the car ("Nachrichten"): only in memory, newest first
    QVector<CarScreen::Note> m_notes;
    int m_noteSeq = 0;
    SmsSender m_sms;
    // Video test app (Piped): only while standing
    PipedClient m_piped;
    VideoPlayer m_video;
    QVector<VideoItem> m_videoItems;
    quint64 m_videoSerial = 0;
    bool m_videoWanted = false; // opened while driving: starts once standing
    VideoStream m_videoPending;
    void pushVideoState();
    void pushVideoThumbs();
    // Favourites and own playlists (QSettings video/favorites, video/lists)
    QVector<VideoItem> m_videoFavs;
    QVector<QPair<QString, QVector<VideoItem>>> m_videoLists; // last changed first
    QVector<VideoItem> m_videoQueue;                          // playing list (favourites / a playlist)
    int m_videoQueuePos = -1;
    VideoItem m_videoCurrent;
    int m_videoSource = 0; // list shown: 0 trends/search, 1 favourites, 2 own lists, 3 one own list, 4 YouTube playlist, 5 playlist search
    QString m_videoListName;
    void loadVideoLibrary();
    void saveVideoLibrary();
    void showVideoSource();
    void playVideoItem(const VideoItem &v);
    // yt-dlp: second way when Piped fails (QSettings video/source: 0 automatic, 1 only Piped, 2 only yt-dlp)
    YtDlp m_ytdlp;
    RadioArt m_radioArt; // cover / station logo for the Autoradio
    RadioNow m_radioNow; // song from the station's internet stream when the radio text has none
    int videoWay() const;
    bool ytDlpFirst() const;
    void updateVideoHold();
    bool m_videoHeld = false, m_videoTraffic = false, m_videoCarBreak = false;
    QString m_videoHoldWhy;          // why the video has to wait right now ("" = it may play)
    bool m_videoTriedSingle = false; // this video: after a playback error once more as one 360p stream
    QElapsedTimer m_videoAsk; // runs while the address of a video is looked up
    // Too slow for this size: a smaller one is fetched while the old one still runs
    void askVideoStream();
    void watchVideoStall();
    bool videoWaits() const;
    bool videoSmaller(const QString &why);
    bool m_videoSwitching = false, m_videoSmallest = false, m_videoStallCounted = false;
    int m_videoHeight = 0, m_videoWant = 0; // lines: running now, asked for
    int m_videoLimit = 0;                   // for the next videos too, for 10 minutes
    QElapsedTimer m_videoLimitClock, m_videoStall;
    QElapsedTimer m_videoMoved;             // since the last new picture
    QVector<qint64> m_videoStalls;          // times of the last interruptions
    qint64 m_videoWaited = 0, m_videoStallMs = 0; // waiting in all (fades while it runs), this time
    qint64 m_videoPos = 0;                  // where it was, to go on there
    bool m_videoTriedOther = false, m_videoListTriedPiped = false; // this video/list: the other way (Piped / yt-dlp) was tried
    QString m_videoLastSearch, m_videoLastPlaylist; // repeated with yt-dlp if Piped fails
    void onVideoList(const QVector<VideoItem> &items, const QString &err, bool viaYtDlp);
    void onVideoStream(const VideoStream &st, const QString &err, bool viaYtDlp);
    // The speed has the last word: status and gear come late or not at all in some cars
    bool standing() const { return !(m_lastKmh >= 6 && (m_exlap.speedKmh() < 0 || m_exlap.speedKmh() >= 6)) && (m_drivingStatus == 0 || m_gear == 101); }
    bool m_wasStanding = false;
    QString smsNumberFor(const QString &app, const QString &title, const QString &category) const;
    QStringList quickReplies() const;
    void pushNotes();
    CarScreen::Note *findNote(int id);
    struct Unread { QString app, title, body; };
    QVector<Unread> m_unread;
    bool m_readPausedMusic = false;
    bool readAloudOn() const;
    void readUnread();
    void updateUnreadUi();
    bool m_fuelWarned = false;     // low-fuel banner shown on this drive
    bool m_fuelForBanner = false;  // the running search is for that banner
    void searchFuel(bool forBanner);
    void checkFuel();
    bool currentPosition(double *lat, double *lon);
    void refreshCarSettings();
    void refreshCarInfo();
    void pushCarRadio(); // car radio text -> music page
    QString carRadioUrl(const QString &cmd) const;
    // Station list: the car sends none, so SailAuto keeps the stations it has
    // heard (a name that stayed 30 s). Tuning steps "next" until the name shows.
    QStringList m_radioStations;
    QString m_radioHeld;           // station name seen, since m_radioHeldClock
    QElapsedTimer m_radioHeldClock;
    QString m_radioTarget;         // station being searched ("" none)
    qint64 m_radioTargetFreq = 0;  // its frequency when it came from the car's list
    int m_radioTuneSteps = 0;
    QElapsedTimer m_radioTuneClock, m_radioStepClock;
    QTimer m_radioTuneTimer;
    QTimer m_ambienceTimer;   // phone ambience colour (dconf), read every 30 s
    QColor m_ambience;
    bool m_ambienceRead = false;
    void readAmbience();
    void setAmbienceText(QString v);
    void radioTune(const QString &name, qint64 freq = 0);
    void radioTuneStep();
    void pushRadioStations();
    QHash<qint64, QString> m_radioNames; // station -> full name from the radio text ("HITRADIO OE3"), for logos
    // PI code (as a negative number) when known: frequencies belong to other stations elsewhere
    static qint64 radioNameKey(const Exlap::FmStation &st) { return st.pi > 0 ? -qint64(st.pi) : st.freq; }
    RadioArt::Station radioStation(const Exlap::FmStation &st) const;
    TuneBridgeSource m_tb;
    // Hearted radio songs: "artist\ttitle\t0|1" (1: seen in TuneBridge's favourites)
    void likeRadioSong();
    void sendLikes();
    bool inTuneBridgeFavs(const QString &artist, const QString &title) const;
    int likeIndex(const QString &artist, const QString &title) const;
    QStringList m_liked;
    QString m_nowArtist, m_nowTitle;  // the radio song shown
    QSet<QString> m_likeSent;         // asked TuneBridge since the last tap
    QTimer m_likeTimer;
    QElapsedTimer m_likeClock;
    QVector<QueueItem> m_tbQueue;   // shown TuneBridge songs (playable ones)
    QString m_tbListName;
    bool m_kbForTuneBridge = false; // music keyboard searches TuneBridge, not radio
    void showTuneBridgeSongs(const QVector<TuneBridgeSource::Track> &tracks, const QString &name, const QString &note);
    // TuneBridge with car control: it plays lists / searches itself (MPRIS OpenUri "tunebridge:")
    QString tuneBridgeControl() const; // its MPRIS service if it takes "tunebridge:" URIs, else empty
    QString m_tbUriBase;               // "tunebridge:list?kind=..&id=.." or "tunebridge:play?source=search"
    QTimer *m_tbSearchPoll = nullptr;
    // List not on the phone yet: TuneBridge loads it (tunebridge:fetch), we wait for its file
    QTimer *m_tbListPoll = nullptr;
    QString m_tbWaitKind, m_tbWaitId, m_tbWaitName;
    qint64 m_tbWaitSince = 0;
    bool m_tbLoadOffered = false;
    QString m_tbSearchQuery;
    // SailAuto does not play TuneBridge songs itself: TuneBridge does, through
    // its car extension (docs/tunebridge-carlink.md). withTuneBridge() runs fn
    // with TuneBridge's MPRIS service; it starts TuneBridge first if needed and
    // explains on the car screen when the extension is missing.
    void withTuneBridge(std::function<void(const QString &svc)> fn);
    void tuneBridgeMissing(const QString &why);
    void tuneBridgeSearch(const QString &text);
    void tuneBridgeOnlineSearch(const QString &svc, const QString &text);
    void tuneBridgeFetch(const QString &svc, const QString &kind, const QString &id, const QString &title);
    std::function<void(const QString &)> m_tbPending;
    qint64 m_tbSeenAt = 0; // TuneBridge's player first seen while waiting
    QTimer *m_tbStartPoll = nullptr;
    QElapsedTimer m_tbStartClock;
    qint64 m_tbSearchSince = 0;
    struct BrowseItem { QString kind, value, title, sub; };
    QVector<BrowseItem> m_items;                 // shown list
    QVector<QVector<BrowseItem>> m_itemStack;    // for "Zurück"
    QVector<RadioStation> m_stations;
    QString m_stationsSource;                   // where m_stations came from (SailWave, Favoriten, Radio)
    QVector<QPair<int, int>> m_pcNew;           // "Neueste Folgen": podcast, episode
    QElapsedTimer m_pcListClock;                // feeds read for the list
    QVector<BrowseItem> podcastRootItems() const;
    static QString episodeStatus(const Episode &e);
    void playEpisodeList(const QVector<QPair<int, int>> &list, int index);
    void showItems(const QVector<BrowseItem> &items, bool push);
    void showBrowseRoot(bool askPlayer = true);
    void openFolder(const QString &dir);
    void onBrowsePick(int i);
    // Calls
    CallMonitor m_calls;
    PhoneBook m_phonebook;
    CallInfo m_lastCall;
    bool m_callSilenced = false;
    bool m_pausedForCall = false;   // we paused the player; resume when the call is over
    bool m_callHandled = false;     // answered/declined by us (else: missed)
    void onCallChanged();
    void onCallAction(const QString &action);
    bool callBlocksAudio() const;
    bool m_routerPausedForCall = false;
    bool m_routerRetrying = false;
    void restartRouterAfterCall(int attempt);
    int m_pausedForFocus = 0;      // focus state that made us pause (5 = transient)
    QElapsedTimer m_pausedForFocusClock;
    // volume diagnosis: last audio focus from the car, last beep
    int m_lastFocus = 0;
    bool m_lastFocusUnsolicited = false;
    QElapsedTimer m_lastFocusClock, m_lastBeepClock;
    QString m_volSource;
    void syncRouterForCall();
    bool m_notifyToCar = true;
    int m_drivingStatus = -1;
    int m_gear = -1;
    void updateParked();
    // Car GPS / parked position
    struct Fix { bool valid = false; double lat = 0, lon = 0, acc = -1; QDateTime time; };
    Fix m_carFix;           // latest from the car this session
    Fix m_parked;           // saved (QSettings "parked/...")
    QElapsedTimer m_fixSaved;
    void onCarLocation(double lat, double lon, double acc, double bearing, double speed);
    void saveParked(const Fix &f, bool final);
    void pushAppsToScreen();
    void onCarKey(int code, bool pressed, bool longPress);
    void onMediaCommand(const QString &cmd);
    // Spulen: hold NEXT/PREVIOUS (or REWIND/FAST_FORWARD) -> seek in steps.
    QTimer m_holdTimer;   // short press vs. hold on NEXT/PREVIOUS
    QTimer m_seekTimer;   // repeats the seek step while held
    int m_heldKey = 0;
    int m_seekDir = 0;
    int m_seekSteps = 0;
    void startSeeking(int dir);
    bool m_soundToCar = true;
    bool m_carAudioOn = false;
    int m_carAudioChannel = -1;
    qint64 m_carFrames = 0;
    int m_silentMs = 0;
    int m_droppedChunks = 0;
    void startRouter();
    void stopRouter();
    void onPhoneAudio(const QByteArray &pcm);
    void stopCarAudio(const QString &why, bool releaseFocus = true);
    QElapsedTimer m_clock;
    QQueue<Packet> m_queue;

    int m_port = 5277;
    QString certWarning() const { return m_certWarning; }
    void certRejected();                           // car refused the authentication
    void notifyPhone(const QString &summary, const QString &body);
    QString m_certWarning;                         // shown on the phone page
    qint64 m_certNotifiedMs = 0;
    QString m_certDir;
    QString m_certBackupDir; // second place for cert.pem/key.pem (Documents/SailAuto)
    QString m_status;
    QStringList m_log;
    // Every line also goes to a file per app start (~/Documents/SailAuto/Protokolle)
    class QFile *m_logFile = nullptr;
    void openLogFile();

    int m_statFrames = 0;
    // Power save: skip unchanged pictures
    QImage m_lastFrame;
    QElapsedTimer m_lastFrameClock, m_lastTouch;
    int m_staticTicks = 0, m_skipTicks = 0;
    bool m_powerSave = true;
    QTimer *m_drTimer = nullptr;
    bool m_satsLogged = false;
    TrafficService m_traffic;
    SpeedLimit m_speedLimit;
    QSet<QString> m_trafficAnnounced; // incidents already shown as a banner
    void pushTraffic();
    void applySettings();
    qint64 m_statBytes = 0;
    QElapsedTimer m_statClock;
    double m_fps = 0, m_kbps = 0;
};
