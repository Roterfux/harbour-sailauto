// The UI shown on the car display. Rendered with QPainter into a QImage,
// which then goes to the H.264 encoder. Deliberately simple for the MVP;
// later this becomes an offscreen QML scene (QQuickRenderControl).
#pragma once
#include "themes.h"

#include <QDateTime>
#include <QHash>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QVariant>
#include <QVector>

#include "../phone/phonestatus.h"
#include "../nav/puremaps.h"
#include "../nav/mapview.h"
#include "../nav/geosearch.h"
#include "../weather/weather.h"
#include "../media/piped.h"
#include "../phone/callmonitor.h"
#include "../phone/phonebook.h"
#include "../games/minigames.h"

class CarScreen : public QObject
{
    Q_OBJECT
public:
    explicit CarScreen(QObject *parent = nullptr);

    void setGeometry(int width, int height, int marginWidth, int marginHeight);
    void setNight(bool night);
    // 0 automatic (light by day, dark at night), 1 always light, 2 always dark
    void setNightReason(const QString &why) { m_nightWhy = why; }
    void setServicesInfo(const QString &s) { m_servicesInfo = s; }
    // "Aussehen" setting (0 auto, 1 light, 2 dark, 3 sun only, 4 car only) for the Info page switch
    void setThemeChoice(int t) { m_themeChoice = t; }
    void setCarInfo(const QString &s) { m_carInfo = s; }
    void infoLines(QStringList *keys, QStringList *vals) const; // the Info page rows
    // Statistics tab: consumption of the last trips (label, l/100 km)
    void setTripStats(const QVector<QPair<QString, double>> &t) { m_tripStats = t; }
    void setStatsLine(const QString &s) { m_statsLine = s; }
    // Car's proximity sensor at the display: hand near -> controls shown
    void setHandNear(bool near) { if (!m_handKnown || near != m_handNear) { m_handKnown = true; m_handNear = near; m_handClock.start(); } }
    void setHideControls(bool on) { m_hideControls = on; }
    void setHideRail(bool on) { m_hideRail = on; } // side bar only when a hand comes near
    // Bar position: 0 left, 1 bottom, 2 top
    void setBarPos(int pos) { if (pos != m_barPos) { m_barPos = pos; m_bottomBar = pos != 0; layout(); } }
    // Unread notifications to read aloud (0 = no bell); reading: bell shows "stop"
    void setUnread(int n, bool reading) { m_unread = n; m_reading = reading; }
    // Trip summary on arrival (tap or 45 s closes it); score < 0 = none
    void showSummary(const QString &title, const QStringList &lines, int score, const QString &tip);
    // Settings shown in the car (Info page, tab "Einstellungen")
    struct SettingRow { QString key, label, icon; QStringList options; QVariantList values; int current = 0; };
    void setSettingRows(const QVector<SettingRow> &rows) { m_settingRows = rows; }
    // Draw with the GPU (OpenGL framebuffer); falls back to software by itself
    void setGpu(bool on) { m_gpuWanted = on; }
    bool lightUi() const { return !m_night; } // m_night: the dark look is on
    void setInfo(const QString &headUnit, const QString &encoder);
    void setStats(double fps, double kbps);
    void setVersion(const QString &v) { m_version = v; }
    void setPhoneState(const PhoneState &s) { m_phone = s; }
    struct CarApp { QString id, name; QImage icon; bool media; };
    void setApps(const QVector<CarApp> &apps);
    void showMusic() { m_page = Music; }
    // Banner for a phone notification (8 s, tap closes). Text only when parked.
    void showNotification(const QString &app, const QString &title, const QString &body, const QString &action = QString());
    // Fuel stations: navigation page, result list (filled with setSearchResults)
    void openFuel();
    // Notification history ("Nachrichten" app) with quick replies by SMS
    struct Note {
        int id = 0;
        QString app, title, body, number, status; // number: reply/call possible; status: "gesendet …"
        QDateTime time;
        bool read = false;
    };
    void setNotes(const QVector<Note> &notes, bool canSpeak);
    void setQuickReplies(const QStringList &r) { m_quickReplies = r; }
    void openNotes(int id = -1); // the list, or one note
    // Video test app (Piped): list, keyboard, player
    struct VideoState {
        bool active = false, playing = false, buffering = false;
        qint64 posMs = 0, durMs = 0;
        QString title;
        int delayMs = 0;
        bool fill = true;                  // covers the screen (else black bars)
        QString wait;                      // what it is waiting for; empty: nothing
        int waitPercent = -1;              // how far that is, -1 = not known
        QString hold;                      // paused by itself: "Anruf", "Verkehrsfunk"
        bool fav = false, hasNext = false; // current video: favourite? next one in the playing list?
        QStringList lists, inLists;        // own playlists; those holding the current video
    };
    void openVideo();
    void setVideoList(const QVector<VideoItem> &items, const QString &note, bool loading);
    void setVideoThumb(const QString &url, const QImage &img) { m_videoThumbs.insert(url, img); }
    void setVideoFrame(const QImage &img) { m_videoFrame = img; }
    void setVideoState(const VideoState &s);
    void closeVideoPlayer() { m_videoView = 0; m_videoFrame = QImage(); m_videoPick = false; } // ended / failed: back to the list
    bool videoShowing() const { return m_page == VideoPage && m_videoView == 1; }
    bool videoFullscreen() const { return videoShowing() && m_videoFull && !m_videoKb && !handAtVideo(); }
    // A hand near the display (car's sensor) leaves full screen: side bar and controls; back 3 s after it is gone
    bool handAtVideo() const { return m_handKnown && (m_handNear || m_handClock.elapsed() < 3000); }
    void setParked(bool parked) { m_parked = parked; }
    // Car's own radio (ExLAP radio text): shown on the music page while the phone plays nothing
    void setCarRadioLiked(bool on) { m_radioLiked = on; }
    void setCarRadio(const QString &station, const QString &artist, const QString &title, const QString &extra)
    { m_radioStation = station; m_radioArtist = artist; m_radioSong = title; m_radioExtra = extra; }
    // commands the car takes: previous next seekback seekfwd volup voldown mute
    void setCarRadioCmds(const QStringList &cmds) { m_radioCmds = cmds; m_radioControls = cmds.contains(QStringLiteral("next")); }
    void setCarRadioVolume(int volume, int maxVolume, bool muted) { m_radioVol = volume; m_radioVolMax = maxVolume; m_radioMuted = muted; }
    void openCarRadio() { m_page = CarRadioPage; }
    void setCarRadioArt(const QImage &img, const QString &kind)
    {
        m_radioArt = img;
        m_radioArtKind = kind;
        m_radioAccent = kind == QLatin1String("logo") ? Themes::logoColor(img) : QColor();
    }
    void setLook(int look) { m_look = look; }
    void setAmbience(const QColor &c) { m_ambience = c; }
    void setCarRadioLogos(const QList<QImage> &logos) { m_radioLogos = logos; }
    void setCarRadioSource(const QString &source, bool traffic) { m_radioSource = source; m_radioTraffic = traffic; }
    // song progress estimate: ms since the song started (-1 unknown), length from the cover search (0 unknown)
    void setCarRadioProgress(qint64 songMs, qint64 lengthMs)
    {
        m_radioSongMs = songMs; m_radioSongLen = lengthMs; m_radioSongClock.start();
    }
    // station list: names, second line (MHz), keys for carRadioCommand("tune:<key>"), current / searched key
    void setCarRadioStations(const QStringList &names, const QStringList &subs, const QStringList &keys, const QString &current,
                             const QString &searching, bool fromCar)
    {
        m_radioStations = names; m_radioStationSubs = subs; m_radioStationKeys = keys;
        m_radioStationCur = current; m_radioSearching = searching; m_radioListFromCar = fromCar;
    }
    // Pure Maps navigation; icon may be null (own arrow is drawn then).
    void setNav(const NavState &s, const QImage &icon);
    // Traffic warning on the route (empty title = none); severe: red, else orange
    void setTrafficWarning(const QString &title, const QString &sub, bool severe)
    { m_trafficTitle = title; m_trafficSub = sub; m_trafficSevere = severe; }
    // Live map behind the navigation page (nullptr = off)
    void setMap(MapView *map) { m_map = map; m_navChoosing = false; }
    // Weather (top bar + weather page)
    void setWeather(const WeatherData &w) { m_weather = w; if (w.warnings.isEmpty()) m_wxWarnOpen = false; }
    void setRouteWeather(const RouteWeather &r) { m_routeWx = r; }
    void openWeather(int tab = 0); // the weather app, at that tab
    // Mini games (parked only)
    void openGames() { m_page = GamesPage; m_games.back(); }
    void rotary(int delta) { if (m_page == GamesPage) m_games.rotary(delta); }
    MiniGames *games() { return &m_games; }
    // Destination search results (searching = still waiting; note = shown when empty)
    void setSearchResults(const QVector<GeoResult> &r, bool searching, const QString &note)
    { m_results = r; m_searching = searching; m_resultNote = note; m_resultPage = 0; }
    // Loading screen while a phone app starts (hidden by hideLoading or after 15 s)
    void showLoading(const QString &name, const QImage &icon);
    void hideLoading() { m_loadingName.clear(); }
    // Short volume bar (percent), ~2 s
    void showVolume(int percent) { m_volume = percent; m_volumeClock.start(); }
    // Destinations for the navigation page (home/work from the phone settings).
    // Music page list (playlists/tracks of the player), shown after "Liste".
    // tile: shown as a small icon in the app strip on top (switch/close app); image: app icon
    struct ListItem { QString title, sub; bool playlist; QString icon; bool tile = false; QImage image; };
    void setMusicList(const QVector<ListItem> &items) { m_musicList = items; m_musicListOn = true; m_musicListPage = 0; m_musicKb = false; }
    bool musicListOpen() const { return m_musicListOn; }
    void closeMusicList() { m_musicListOn = false; m_musicKb = false; }
    int currentPage() const { return m_page; }
    // Keyboard on the music page (radio search), parked only
    void openMusicKeyboard(const QString &hint = QStringLiteral("Sender suchen")) { m_musicKb = true; m_kbHint = hint; m_navInput.clear(); }
    void setDestinations(const QString &home, const QString &work, const QStringList &recent)
    { m_home = home; m_work = work; m_recentDest = recent; }
    // Favourites (name, address) on the "Ziel wählen" page, above the recent ones
    void setFavorites(const QVector<QPair<QString, QString>> &f) { m_favorites = f; }
    void setNavDestTitle(const QString &t) { m_navDestTitle = t; } // the route's destination, empty without one
    void closeNavChooser() { m_navView = 0; m_navChoosing = false; m_navSearchSent = true; }
    // Phone call: ringing = full screen with 4 buttons; silenced/active = strip at the bottom.
    void setCall(const CallInfo &c, bool silenced);
    // Address book for the phone page.
    void setContacts(const QVector<PhoneContact> &contacts);
    void setRecentCalls(const QVector<RecentCall> &calls) { m_recent = calls; }

    QSize size() const { return m_image.size(); }
    // Draws the next frame and returns it (RGB32).
    const QImage &render();

    // What the phone's music player is doing (MPRIS).
    void setNowPlaying(bool hasPlayer, const QString &player, const QString &title, const QString &artist,
                       const QString &album, const QImage &art, bool playing, qint64 posMs, qint64 lenMs);

    // Length only estimated (podcast feed): remaining time with "≈"
    void setLengthEstimated(bool on) { m_lenEstimated = on; }

    // action: 0 press, 1 release, 2 drag (AAP TouchAction)
    void touch(int action, int x, int y);

signals:
    void tapped(const QString &what);
    // "playpause", "next", "previous" from the music page buttons
    void mediaCommand(const QString &cmd);
    // Car radio card: "previous" / "next" station
    void carRadioCommand(const QString &cmd);
    // Tap on the progress bar: jump to that point (0..1).
    void mediaSeek(double fraction);
    // Apps page: start this phone app (desktop id)
    void launchApp(const QString &id);
    // "answer", "decline", "silence", "silence_music", "hangup"
    void callAction(const QString &action);
    // Phone page: call this number
    void dial(const QString &number, const QString &name, const QImage &photo);
    // Navigation page: search this destination in Pure Maps / start the route
    void navSearch(const QString &text);
    void navStart();
    void navPick(int index); // a search result
    void navStop();
    void navFuel();  // "Tanken": fuel stations around, cheapest first
    void navFavorite(int index);          // a favourite tapped
    void navSaveDest();                   // "save the current destination" tapped
    void navVia(int index);               // a result as a stop on the way (route keeps its destination)
    void readRequested();                 // bell: read the notifications aloud (or stop)
    void readOne(const QString &app, const QString &title, const QString &body); // banner tapped
    void bannerAction(const QString &action); // banner with action "emit:<action>" tapped
    void noteOpened(int id);
    void noteSpeak(int id);
    void noteReply(int id, const QString &text);
    void noteCall(int id);
    void notesCleared();
    void videoSearch(const QString &text);
    void videoOpen(const QString &id, const QString &title);
    void videoCommand(const QString &cmd); // toggle, back, fwd, next, close, delay+/-, trending, favorites, lists, fav, addto:, newlist:, list:pl:|yt:
    // Music page: "Liste" tapped / an entry picked
    void musicListRequested();
    void musicListPicked(int index);
    void musicListBack();                 // "Zurück" inside the list
    void radioSearch(const QString &text);
    void gpuStatus(const QString &line); // GPU drawing on / off (log)
    void settingPicked(const QString &key, const QVariant &value); // Info page, tab Einstellungen

public:
    enum Page { Home, Navigation, Music, Apps, Phone, Info, WeatherPage, NotesPage, VideoPage, GamesPage, CarRadioPage };
    // rail button that stands for a page: app pages light Apps, the car radio lights Musik
    static Page railPage(Page pg)
    {
        if (pg == CarRadioPage) return Music;
        if (pg == Info || pg == WeatherPage || pg == NotesPage || pg == VideoPage || pg == GamesPage) return Apps;
        return pg;
    }

private:
    struct Tile { QRect rect; Page page; QString title; QString glyph; };

    void layout();
    void drawHome(QPainter &p);
    void drawPage(QPainter &p);
    // Strip on the left (driver side): clock, status, the pages, and a small
    // box with what the current page does not show (next turn / music / weather).
    void drawRail(QPainter &p);
    void drawRailStatus(QPainter &p, const QRect &r);
    int padding() const { return qMax(10, m_safe.height() / 30); }
    // Inside a page (list, keyboard, contact): a back button is shown
    bool subLevel() const;
    QString subTitle() const;
    void leaveSubLevel();

    QImage m_image;
    QRect m_safe;
    QRect m_rail, m_area, m_body; // strip, everything right of it, area with padding
    struct RailItem { QRect rect; Page page; };
    QVector<RailItem> m_railItems;
    QRect m_statusRect;           // clock + status: opens Info
    QRect m_ctxRect;              // the small box at the bottom of the strip
    int m_ctxKind = 0;            // 0 none, 1 next turn, 2 music, 3 weather
    QElapsedTimer m_pressClock;
    QRect m_subBack;              // back button inside a page
    // Home with the map: map left, cards right (music, destination, weather)
    struct HomeButton { QRect rect; QString action; };
    QVector<HomeButton> m_homeButtons;
    void drawHomeSplit(QPainter &p);
    void homeAction(const QString &action);
    bool m_night = false;
    int m_look = 0;
    QColor m_ambience, m_radioAccent;
    Palette pal() const;
    Palette radioPal() const; // pal() with the accent of the station logo
    QString m_nightWhy, m_servicesInfo;
    int m_themeChoice = 0;
    QString m_carInfo;            // car data (ExLAP) for the Info page
    int m_infoTab = 0;            // 0 Info, 1 Einstellungen, 2 Statistik
    QVector<QPair<QString, double>> m_tripStats;
    QString m_statsLine;
    int m_unread = 0;
    bool m_reading = false;
    QRect m_bellRect;
    // the common look of everything on the map
    QColor mapGlass(QColor c = QColor()) const;
    void mapCard(QPainter &p, const QRect &r, const QColor &colour = QColor());
    void styleMap();
    int mapCardHeight() const { return m_safe.height() / 8 * 13 / 10; }
    int uiGap() const { return m_safe.height() / 48; }
    void drawBell(QPainter &p);
    bool m_handKnown = false, m_handNear = false, m_hideControls = true, m_hideRail = false;
    double m_railFrac = 1.0;       // side bar shown 0..1 (slides)
    bool m_bottomBar = false;      // horizontal bar (bottom or top)
    int m_barPos = 0;
    int barSize() const;           // full width (left) or height (bottom) of the bar
    void drawBottomBar(QPainter &p);
    double m_layoutFrac = 1.0;
    QElapsedTimer m_railClock, m_lastPress;
    void updateRail();
    int m_railBlocked = 0;         // press swallowed (it only brought the bar)
    QElapsedTimer m_handClock;
    double controlsOpacity() const;
    struct Summary { QString title, tip; QStringList lines; int score = -1; };
    Summary m_summary;
    QElapsedTimer m_summaryClock;
    QRect m_summaryRect;
    void drawSummary(QPainter &p);
    QRect m_infoTabs[3];
    QVector<SettingRow> m_settingRows;
    struct SettingSeg { QRect rect; QString key; QVariant value; };
    QVector<SettingSeg> m_settingSegs;
    int m_settingsPage = 0;
    QRect m_setUp, m_setDown;
    // GPU drawing
    bool m_gpuWanted = true, m_gpuFailed = false, m_gpuActive = false;
    int m_gpuChecks = 0;
    class QOpenGLContext *m_glCtx = nullptr;
    class QOffscreenSurface *m_glSurface = nullptr;
    class QOpenGLFramebufferObject *m_fbo = nullptr;
    bool initGpu();
    void drawLanes(QPainter &p, const QRect &r, const QString &lanes);
    QRect pagerColumn(const QRect &area, QRect *up, QRect *down) const;
    QColor onAccent() const;
    void drawEmpty(QPainter &p, const QRect &r, const QString &text);
    void drawPager(QPainter &p, const QRect &r, bool up, bool enabled);
    void paintFrame(QPainter &p);
    QString m_trafficTitle, m_trafficSub;
    bool m_trafficSevere = false;
    Page m_page = Home;
    QVector<Tile> m_tiles;
    QRect m_playButton, m_prevButton, m_nextButton;
    QRect m_progressRect; // set while drawing the music page
    // Apps page: grid of 4x2, paged
    QVector<CarApp> m_apps;
    QVector<QRect> m_appRects;  // rects of the visible page, same order
    int m_appPage = 0;
    QRect m_appPrev, m_appNext;
    int m_pressedApp = -1;
    void layoutApps();
    // Notification banner
    struct Banner { QString app, title, body, action; }; // action: "fuel" = tap opens the stations
    QVector<Banner> m_banners;    // queue, front is shown
    QElapsedTimer m_bannerClock;
    QRect m_bannerRect;
    bool m_parked = false;
    void drawBanner(QPainter &p);
    // Navigation
    NavState m_nav;
    QImage m_navIcon;
    QRect m_navStartButton;
    void drawNavPage(QPainter &p, const QRect &body);
    // Destination entry (navigation page without a running route)
    struct NavButton { QRect rect; QString kind, value; };
    QVector<NavButton> m_navButtons;
    bool m_fuelList = false;     // the result list holds fuel stations
    int m_navView = 0;           // 0 choose, 1 keyboard, 2 contacts with address, 3 search results, 4 vehicles
    int m_vehiclePage = 0;
    QVector<GeoResult> m_results;
    bool m_searching = false;
    QString m_resultNote;
    int m_resultPage = 0;
    QString m_navInput;
    int m_navContactPage = 0;
    QString m_home, m_work;
    QStringList m_recentDest;
    QVector<QPair<QString, QString>> m_favorites;
    QString m_navDestTitle;
    bool m_navSearchSent = false;
    MapView *m_map = nullptr;
    MiniGames m_games;
    bool m_gameTouch = false; // this touch went down on the game
    bool m_navChoosing = false;  // map on: destination choice shown instead of the map
    void drawNavOnMap(QPainter &p, const QRect &body);
    void drawMiniPlayer(QPainter &p, const QRect &r);      // on the map: song + buttons
    void drawMusicNav(QPainter &p, const QRect &r);        // on the music page: next turn
    void drawRailBadge(QPainter &p, const QRect &item, int index, bool on);
    bool miniPlayerWanted() const;
    bool m_miniPlayerShown = false, m_musicNavShown = false;
    QRect m_musicNavRect;
    QElapsedTimer m_navOffClock;      // since the route stopped (reroute gap)
    void drawVehicles(QPainter &p, const QRect &body);
    void drawNavChoose(QPainter &p, const QRect &body);
    QVector<ListItem> m_musicList;
    bool m_musicListOn = false;
    bool m_musicKb = false;
    QString m_kbHint;
    int m_musicListPage = 0;
    QRect m_listButton, m_mlUp, m_mlDown;
    QVector<QPair<QRect, int>> m_musicRows;
    void drawMusicPage(QPainter &p, const QRect &body);
    void drawMusicList(QPainter &p, const QRect &body);
    WeatherData m_weather;
    RouteWeather m_routeWx;
    int m_wxTab = 0;
    QRect m_wxTabs[4];
    QRect m_wxWarnRect;
    bool m_wxWarnOpen = false;
    void drawWeatherIcon(QPainter &p, const QRectF &r, int code, bool day) const;
    void drawWeatherPage(QPainter &p, const QRect &body);
    void drawNotesPage(QPainter &p, const QRect &body);
    void drawVideoPage(QPainter &p, const QRect &body);
    QVector<VideoItem> m_videoItems;
    QHash<QString, QImage> m_videoThumbs;
    QString m_videoNote;
    bool m_videoLoading = false, m_videoKb = false;
    int m_videoView = 0, m_videoListPage = 0; // view: 0 list, 1 player
    int m_videoTab = 0;                       // 0 trends / search, 1 favourites, 2 playlists
    int m_videoKbMode = 0;                    // keyboard for: 0 search, 1 new playlist name
    bool m_videoFull = false, m_videoPick = false; // full screen; playlist picker over the player
    void videoTap();
    bool m_videoInList = false;               // inside one playlist (back: the overview)
    QString m_videoListTitle;
    QImage m_videoFrame;
    VideoState m_videoState;
    QElapsedTimer m_videoTouch;               // controls show for a few seconds after a touch
    QVector<QPair<QRect, QString>> m_videoBtns;
    void noteAction(const QString &a);
    QVector<Note> m_notes;          // newest first
    bool m_notesSpeak = false;
    QStringList m_quickReplies;
    int m_noteOpen = -1;            // id of the open note, -1: list
    bool m_noteReplying = false;
    int m_notePage = 0;
    QVector<QPair<QRect, QString>> m_noteBtns;
    const Note *openNote() const;
    QString m_loadingName;
    QImage m_loadingIcon;
    QElapsedTimer m_loadingClock;
    void drawLoading(QPainter &p);
    int m_volume = -1;
    QElapsedTimer m_volumeClock;
    void drawVolume(QPainter &p);
    QVector<QPair<QRect, QString>> m_musicAppButtons; // empty music page: start an app
    void navButtonTapped(const NavButton &b);
    void drawManeuver(QPainter &p, const QRect &r, bool small);
    // Call
    CallInfo m_call;
    bool m_callSilenced = false;
    struct CallButton { QRect rect; QString action, label; QColor color; };
    QVector<CallButton> m_callButtons;
    void drawCall(QPainter &p);
    bool callFullScreen() const { return m_call.state == CallInfo::Incoming && !m_callSilenced; }
    // Phone page (address book)
    QVector<PhoneContact> m_contacts;
    int m_phoneTab = 0;          // 0 favorites, 1 all, 2 recent calls
    QVector<RecentCall> m_recent;
    int contactForNumber(const QString &number) const;
    int m_phoneScroll = 0;       // pixels
    int m_phoneDetail = -1;      // index into m_contacts, -1 = list
    struct Row { QRect rect; int contact; };
    QVector<Row> m_phoneRows;
    QRect m_phoneTabs[3], m_phoneUp, m_phoneDown, m_phoneList;
    struct DialButton { QRect rect; QString number; };
    QVector<DialButton> m_dialButtons;
    int m_dragStartY = 0, m_dragStartScroll = 0;
    bool m_dragMoved = false;
    QVector<int> phoneVisible() const;
    int phoneRowHeight() const { return qMax(48, m_phoneList.height() / 5); }
    int m_favPage = 0;           // favorites: big tiles, 6 per page
    void drawPhonePage(QPainter &p, const QRect &body);
    void phoneTap(const QPoint &pt);
    bool m_hasPlayer = false, m_mediaPlaying = false;
    QString m_radioStation, m_radioArtist, m_radioSong, m_radioExtra; // m_radioSong: title
    bool m_radioControls = false;
    QRect m_radioPrev, m_radioNext, m_radioCard;
    QStringList m_radioCmds;
    int m_radioVol = -1, m_radioVolMax = 30;
    bool m_radioMuted = false;
    QImage m_radioArt;     // song cover or station logo, may be null
    QStringList m_radioStations; // heard stations (the car sends no list)
    QString m_radioSearching;    // key of the station being searched by stepping
    QStringList m_radioStationSubs, m_radioStationKeys;
    QString m_radioStationCur;
    bool m_radioListFromCar = false;
    int m_radioListPage = 0;
    QList<QImage> m_radioLogos;
    QString m_radioSource; // what the car plays (System_activeSource), "radio" or else
    bool m_radioTraffic = false;
    bool m_radioLiked = false;
    qint64 m_radioSongMs = -1, m_radioSongLen = 0;
    QElapsedTimer m_radioSongClock;
    qint64 radioSongNow() const // -1 unknown
    {
        if (m_radioSongMs < 0 || m_radioSong.isEmpty()) return -1;
        const qint64 t = m_radioSongMs + (m_radioSongClock.isValid() ? m_radioSongClock.elapsed() : 0);
        return m_radioSongLen > 0 && t > m_radioSongLen + 60000 ? -1 : t; // long over: the text is stale
    }
    bool m_radioListOn = false;
    void drawCarRadioList(QPainter &p, const QRect &body);
    QString m_radioArtKind; // "cover" / "logo"
    // no phone music, but the car radio says something: mini player and strip show the radio
    bool radioMini() const { return !(m_hasPlayer && !m_title.isEmpty()) && (!m_radioStation.isEmpty() || !m_radioSong.isEmpty()); }
    QVector<QPair<QRect, QString>> m_radioBtns; // Autoradio page: button -> command
    void drawCarRadioPage(QPainter &p, const QRect &body);
    void drawRadioThumb(QPainter &p, const QRect &r, const QColor &back, const QColor &accent);
    QString m_player, m_title, m_artist, m_album;
    QImage m_art;
    qint64 m_posMs = 0, m_lenMs = 0;
    bool m_lenEstimated = false;
    QElapsedTimer m_posClock;
    bool m_playing = false;
    int m_pressedTile = -1;
    QPoint m_touch;
    QString m_headUnit, m_encoder, m_version;
    double m_fps = 0, m_kbps = 0;
    PhoneState m_phone;
    quint64 m_frame = 0;
};
