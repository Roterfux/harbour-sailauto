// Live map for the car's navigation page, tilted 3D view, heading up, car at
// the bottom centre. Self-drawn from vector tiles (OSM Scout Server offline,
// OpenFreeMap online), names placed upright on top (see VectorMap); raster
// tiles only with an own tile URL or when no vector tiles can be had.
// Position comes from the car's GPS (AAP LOCATION sensor), extrapolated
// between fixes with speed and bearing so the map moves smoothly.
// Drawn with QPainter (projective transform), no OpenGL needed.
#pragma once

#include "festive.h"
#include "vehicles.h"
#include "../net/services.h"

#include <QColor>
#include <QDate>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointF>
#include <QSet>
#include <QString>
#include <QVector>

#include "vectormap.h"

class QNetworkAccessManager;
class QNetworkReply;
class QPainter;
class QTransform;

class MapView : public QObject
{
    Q_OBJECT
public:
    explicit MapView(QObject *parent = nullptr);

    // {z} {x} {y} {daylight} are replaced.
    void setTileUrl(const QString &url);
    QString tileUrl() const { return m_url; }
    void setNight(bool night);
    // Car GPS: degrees; bearing in degrees (<0 unknown); speed in m/s (<0 unknown)
    void updateFix(double lat, double lon, double bearing, double speed);
    // Car's speed sensor (m/s): used to move on without GPS (tunnel)
    void setCarSpeed(double mps) { m_carSpeed = mps; m_carSpeedAge.start(); }
    // Car's gyroscope, turn rate around the vertical axis (rad/s, z up)
    void setGyro(double zRadPerSec);
    // Car's GPS: satellites in use / in view (-1 unknown)
    void setSatellites(int inUse, int inView) { m_satsInUse = inUse; m_satsInView = inView; m_satsAge.start(); }
    // Estimated position now: last fix moved on with speed and heading; without
    // GPS (tunnel) along the route, else straight on. True while estimating
    // without GPS (dead reckoning).
    bool estimate(double *lat, double *lon, double *bearing, double *speed);
    // Draws the map into r (cached, redrawn at most ~15 times a second).
    void paint(QPainter &p, const QRect &r);
    // Route line (lat, lon); empty = none
    void setRoute(const QVector<QPointF> &latlon);
    // Traffic on the route: lines (lat, lon) with colour; one point = warning sign
    struct Mark { QVector<QPointF> line; QColor color; };
    void setTraffic(const QVector<Mark> &marks);
    // Look of the speed box: the same as the car screen's cards on the map
    void setCardStyle(const QColor &card, const QColor &text, const QColor &dim, int pad, int height, int lift)
    { m_card = card; m_cardText = text; m_cardDim = dim; m_cardPad = pad; m_cardH = height; m_cardLift = lift; }
    void setSpeedLimit(int kmh) { m_speedLimit = kmh; } // 0 = unknown
    // Eco trainer above the speed: consumption now (value < 0 hides it),
    // ratio against the usual one (colour), gear hint like "↑4"
    void setEco(double value, bool perHour, double ratio, const QString &gear)
    { m_ecoValue = value; m_ecoPerHour = perHour; m_ecoRatio = ratio; m_ecoGear = gear; }
    // Petrol stations shown on the map (low range); the cheapest one green
    struct FuelMark { double lat = 0, lon = 0, price = 0; bool cheapest = false; };
    void setFuelMarks(const QVector<FuelMark> &marks) { m_fuelMarks = marks; }
    // Speed cameras; "alert": the one warned about (red, bigger)
    struct CamMark { double lat = 0, lon = 0; int maxspeed = 0; bool alert = false; };
    void setCamMarks(const QVector<CamMark> &marks) { m_camMarks = marks; }
    // Load the map along the route ahead of time and keep it on the phone
    void prefetchRoute(const QVector<QPointF> &latlon);
    void setPrefetch(bool on) { m_prefetchOn = on; }
    // Hill shading from elevation tiles (online, kept in the cache)
    void setHillshade(bool on) { if (on != m_hillshade) { m_hillshade = on; m_canvasDirty = true; } }
    // Buildings as blocks near the car (slow driving, close zoom)
    void setBuildings3d(bool on) { m_buildings3d = on; }
    static QImage hillshade(const QImage &terrarium, int z, int y);
    // 0 automatic (phone first, then internet), 1 phone only, 2 internet only
    void setSourceMode(int mode);
    // The picture on screen already has the current day/night colours
    bool nightReady() const;
    // Destination and home (0, 0 = none): the house itself, or the spot on the
    // ground, in a strong colour - also with buildings and details switched off
    void setDestination(double lat, double lon) { m_destPlace = Landmark(lat, lon); }
    void setHome(double lat, double lon) { m_homePlace = Landmark(lat, lon); }
    void setWork(double lat, double lon) { m_workPlace = Landmark(lat, lon); }
    void setFavorites(const QVector<QPointF> &latLon);
    // Decorations by date: snow and fairy lights (1 December to 6 January),
    // fireworks at the destination (31 December, 1 January)
    enum Festive { Plain = 0, Snow = 1, Fireworks = 2 };
    static int festive(const QDate &day);
    void setFestive(bool on) { m_festiveOn = on; }
    QString greeting() { return dayInfo().text; } // empty = an ordinary day
    void celebrate() { m_party.start(); } // arrived: fireworks around the car
    // The own vehicle answers to these
    void setBlink(int side) { m_motion.blink = side; }                        // -1 left, 1 right, 0 off
    // Where the own car is drawn (map coordinates), a bit bigger: easy to hit
    QRectF carArea() const { return m_carArea; }
    // Settings: marker = kind of vehicle (nav/vehicles.h), 0 = car, 1 = arrow; range -1 near, 0 normal, 1 far;
    // smooth: redraw every video frame (else ~15/s)
    void setMarker(int m) { m_marker = m; }
    int marker() const; // the vehicle on the map: the own one, around feasts that of the season
    QString seasonId() const { return m_festiveOn ? seasonVehicle(today()).id : QString(); }
    void setKeepMarker(const QString &season) { m_keepMarker = season; } // picked by hand in this season: stays
    void setRange(int r) { if (r != m_range) { m_range = r; m_canvasDirty = true; updateZoom(true); } }
    void setSmooth(bool on) { m_smooth = on; }
    void setAnisotropic(bool on) { m_anisoOn = on; }
    void setMinimal(bool on) { if (on != m_vm.minimal()) { m_vm.setMinimal(on); m_canvasDirty = true; } }
    // Areas covered by buttons/cards (map coordinates): no names there
    void setCovered(const QVector<QRectF> &rects) { m_covered = rects; }

signals:
    void log(const QString &line);

private:
    QColor m_card = QColor(8, 10, 16, 215), m_cardText = Qt::white, m_cardDim = Qt::gray;
    int m_cardPad = 16, m_cardH = 78, m_cardLift = 15; // lift: room for the credits below
    QPointF worldPixel(double lat, double lon, int z) const;
    void request(int z, int x, int y);
    void onReply(QNetworkReply *reply);
    void rebuildCanvas(int z, int cx, int cy);
    void renderLayer(QPainter &p, const QSize &size);
    double m_viewW = 800;
    QString tileKey(int z, int x, int y) const;

    QNetworkAccessManager *m_net = nullptr;
    QString m_url;
    bool m_night = false;
    // Offline server unreachable -> openstreetmap.org tiles (only with the default URL)
    bool m_online = false;
    bool m_customUrl = false;
    QString tileTemplate() const;
    // Vector tiles: 0 = OSM Scout Server, 1 = OpenFreeMap (online), 2 = none (raster)
    int m_vtSource = 0;
    int m_srcMode = 0;
    bool m_hillshade = false;
    bool m_buildings3d = false;
    bool m_3dLogged = false;
    bool m_3dShown = false;            // with hysteresis on speed (no flicker at the limit)
    // Buildings around the car with their heights worked out; refreshed when
    // the car moved a bit or after a second, not every frame
    QVector<VectorMap::Building> m_bCache;
    QPointF m_bCacheCar;
    int m_bCacheCz = -1, m_bCacheReal = 0;
    QElapsedTimer m_bCacheClock;
    double m_turnRate = 0;             // degrees/s the map turns right now
    double m_tiltF = 0;                // 0 = gentle tilt (slow) .. 1 = strong (fast), eased
    void drawBuildings3d(QPainter &p, const QTransform &canvasToDevice, const QPointF &origin, int cz,
                         const QPointF &carWorld, const QRectF &clipDevice); // carWorld: world px at cz
    bool m_shadeLogged = false, m_shadeAsked = false;
    QHash<QString, QImage> m_shade;   // "z/x/y" -> shade picture
    void addShade(VectorMap::Job &job, int z, int x0, int y0);
    void requestShade(int z, int x, int y);
    bool m_canvasNight = false;
    QString m_vtOnline;            // tile URL template from the OpenFreeMap TileJSON
    bool m_tilejsonBusy = false;
    int m_vtFails = 0, m_vtOk = 0;
    int m_vtNetOk = 0;    // tiles the server sent (not from the phone's store)
    int m_vtRefused = 0;  // server refused in a row (OSM Scout Server quit)
    VectorMap m_vm;
    bool vectorMode() const { return !m_customUrl && m_vtSource < 2; }
    void requestVector(int z, int x, int y);
    void onVectorReply(QNetworkReply *reply, const QString &key);
    void fetchTileJson();
    // Place names overlay (OpenStreetMap via Overpass)
    struct Place { QString name; double lat, lon; int rank; };
    QVector<Place> m_places;
    QNetworkAccessManager *m_placesNet = nullptr;
    double m_placesLat = 1000, m_placesLon = 1000;
    bool m_placesBusy = false, m_placesLogged = false;
    Services::Pause m_placesPause;           // after an error
    void fetchPlaces(double lat, double lon);
    void drawPlaceNames(QPainter &p, const QTransform &canvasToScreen, int z, double w, double h, double horizon);

    // Position
    bool m_haveFix = false;
    double m_lat = 0, m_lon = 0, m_bearing = 0, m_speed = 0;
    QElapsedTimer m_fixAge;
    // Smooth motion between GPS fixes without the car's gyroscope:
    double m_yawRate = 0;         // deg/s from the last bearings, carries a turn on between fixes
    QPointF m_corr;               // z20 px: where the picture was minus the new fix, fades out
    QElapsedTimer m_corrClock;
    QElapsedTimer m_frameClock;   // time-based easing of the rotation
    double m_prevLat = 0, m_prevLon = 0;
    double m_shownBearing = 0;

    // Tiles
    QHash<QString, QImage> m_tiles;          // key -> 256 px tile
    QSet<QString> m_pending;
    QVector<QVector<int>> m_missing;         // data tiles the last canvas lacked
    QElapsedTimer m_missingClock;           // re-asks for them now and then
    int m_texFails = 0;                     // GPU texture uploads that went wrong in a row
    // Tiles from the internet: true when others go first now (asked again in a second)
    bool tilesWait();
    bool m_comeBack = false;
    QHash<QString, qint64> m_failed;          // key -> ms when failed
    int m_zoom = 16;
    QString m_lastError;
    int m_okCount = 0;

    // Canvas: 5x5 tiles around the centre tile, north up
    QImage m_canvas;
    int m_canvasZ = -1, m_canvasX = 0, m_canvasY = 0; // top-left tile
    bool m_canvasDirty = true;
    bool m_canvasBusy = false;   // vector canvas being drawn in the background
    int m_canvasGen = 0;         // results of an abandoned (stuck) drawing are dropped
    QElapsedTimer m_canvasBusyClock, m_missingSince, m_missingLogClock;
    void drawMapStatus(QPainter &p, double w, double h);
    void drawFuel(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon);
    QVector<FuelMark> m_fuelMarks;
    void drawCams(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon);
    QVector<CamMark> m_camMarks;

    QVector<QPointF> m_route;
    QVector<QRectF> m_covered;
    QVector<Mark> m_traffic;
    QVector<QVector<QPointF>> m_traffic20; // the same in world pixels
    static QVector<QPolygonF> linesIn(const QVector<QPointF> &world20, int z, const QPointF &origin, const QRectF &area);
    // GPU drawing of the canvas (mipmaps + anisotropic filtering)
    bool drawCanvasGL(QPainter &p, const QTransform &m, const QRectF &clipDevice);
    class QOpenGLTexture *m_tex = nullptr;
    class QOpenGLShaderProgram *m_prog = nullptr;
    class QOpenGLContext *m_glCtx = nullptr;
    qint64 m_texKey = -1;
    bool m_anisoOn = true, m_glFailed = false, m_anisoLogged = false;
    int m_speedLimit = 0;
    double m_ecoValue = -1, m_ecoRatio = 1;
    bool m_ecoPerHour = false;
    QString m_ecoGear;
    // Tile store on the phone (vector tiles, zoom 14) and route prefetch
    static QString storePath(int z, int x, int y);
    static void saveTile(int z, int x, int y, const QByteArray &data);
    void startPrefetch();
    void trimStore();
    QNetworkAccessManager *m_prefetchNet = nullptr;
    QVector<QPoint> m_prefetch;
    int m_prefetchRunning = 0, m_prefetchDone = 0;
    bool m_prefetchOn = true;
    // Dead reckoning (world pixels at zoom 20)
    double m_carSpeed = -1;
    QElapsedTimer m_carSpeedAge, m_drClock, m_drLogClock;
    bool m_drLogged = false;
    bool m_dr = false;
    QPointF m_drPos;
    double m_drBearing = 0;
    int m_drSeg = 0;
    QVector<QPointF> m_route20;          // route in world pixels at zoom 20
    // Gyroscope: heading change since the last fix (clockwise degrees). The
    // sign of the car's z axis is learned against the GPS bearing.
    double m_gyroRate = 0, m_gyroSinceFix = 0, m_rawSinceFix = 0;
    int m_gyroSign = 1, m_signVotes = 0;
    bool m_gyroLogged = false;
    QElapsedTimer m_gyroClock, m_gyroAge;
    bool gyroFresh() const { return m_gyroAge.isValid() && m_gyroAge.elapsed() < 1000; }
    int m_satsInUse = -1, m_satsInView = -1;
    QElapsedTimer m_satsAge;
    double speedNow() const;
    QPointF estimate20(double *bearing);
    QPointF currentCorrection() const;
    static void latLonOf(const QPointF &world20, double *lat, double *lon);
    QString m_keepMarker;
    int m_marker = 0, m_range = 0;
    bool m_smooth = true;
    void updateZoom(bool force);
    QRectF m_carArea;
    Vehicles::Motion m_motion;
    QVector<QPair<qint64, double>> m_speeds; // ms, m/s: the last second
    void updateMotion(double dt);
    struct Landmark {
        Landmark(double la = 0, double lo = 0) : lat(la), lon(lo) {}
        bool set() const { return lat != 0 || lon != 0; }
        double lat, lon;
        QPolygonF ring; // the house in world pixels at VectorMap::kMaxDataZoom, empty = open ground
        float height = 8;
        QPointF pin; // where the flag stands on the screen
        QElapsedTimer looked;
    };
    enum PlaceKind { Destination, Home, Work, Favorite };
    Landmark m_destPlace, m_homePlace, m_workPlace;
    QVector<Landmark> m_favPlaces;
    bool same(const Landmark &a, const Landmark &b) const;
    bool goingHome() const { return same(m_homePlace, m_destPlace); }
    bool m_festiveOn = true;
    QDate m_day; // for tests, else today
    QElapsedTimer m_party;
    QDate today() const;
    int decoration() const { return m_festiveOn ? festive(today()) : 0; }
    FestiveDay m_dayInfo;
    QDate m_dayInfoFor;
    const FestiveDay &dayInfo(); // nothing when switched off
    void drawDay(QPainter &p, double w, double h);
    void drawSnow(QPainter &p, double w, double h);
    void drawFireworks(QPainter &p, const QPointF &over, double size, double t);
    void findHouse(Landmark &pl);
    void drawPlace(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon, Landmark &pl, PlaceKind kind, bool dest);
    void drawPlaces(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon);
    double animSeconds() const; // 0 while standing: a picture at rest saves power
    double targetZoom() const;
    double m_zoomF = 16.5;           // smooth zoom (speed), the canvas uses floor()
    void drawDestination(QPainter &p, const QTransform &canvasToScreen, int z, double h, double horizon);
    void drawSpeed(QPainter &p, double w, double h);

    // Rendered layer (rate limited)
    QImage m_layer;
    QElapsedTimer m_layerClock;
};
