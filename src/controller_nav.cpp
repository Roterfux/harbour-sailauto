// Controller: position, navigation, destinations, fuel, speed cameras
#include "controller.h"
#include "net/services.h"

#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QGeoCoordinate>
#include <QGeoPositionInfo>
#include <QGeoPositionInfoSource>
#include <QLocale>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <QtMath>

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
    m_map.setBlink(m_ownNav.active() ? m_ownNav.state().blink : 0);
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
    updatePlaces();
    pushDestinations();
    emit destinationsChanged();
}

// Where home, work and the favourites lie on the map: every address is looked up
// once and kept (nav/places); a result picked in the car (navPick) is better.
void Controller::updatePlaces()
{
    QSettings st;
    const QVariantMap old = st.value(QStringLiteral("nav/places")).toMap();
    QVariantMap known;
    QString ask;
    auto where = [&](const QString &address) {
        QVariant v = old.value(address);
        if (!v.isValid() && !address.isEmpty() && st.value(QStringLiteral("nav/homeFor")).toString() == address) // kept by 0.94 to 0.96
            v = QVariantList{st.value(QStringLiteral("nav/homeLat")), st.value(QStringLiteral("nav/homeLon"))};
        const QVariantList at = v.toList();
        if (at.size() == 2) {
            known.insert(address, at);
            return QPointF(at[0].toDouble(), at[1].toDouble());
        }
        if (ask.isEmpty() && !m_placeUnknown.contains(address)) ask = address;
        return QPointF();
    };
    const QPointF home = where(m_home), work = where(m_work);
    QVector<QPointF> favs;
    for (const QVariant &v : favorites().mid(0, 50)) {
        const QVariantMap f = v.toMap();
        QPointF at(f.value(QStringLiteral("lat")).toDouble(), f.value(QStringLiteral("lon")).toDouble());
        if (at.isNull()) at = where(f.value(QStringLiteral("address")).toString());
        if (!at.isNull()) favs.append(at);
    }
    m_map.setHome(home.x(), home.y());
    m_map.setWork(work.x(), work.y());
    m_map.setFavorites(favs);
    if (known != old) st.setValue(QStringLiteral("nav/places"), known); // also forgets deleted addresses
    if (ask.isEmpty() || !m_session || !m_mapEnabled) return; // asked when the car is there
    if (m_carFix.valid) m_homeGeo.setBias(m_carFix.lat, m_carFix.lon);
    else if (m_parked.valid) m_homeGeo.setBias(m_parked.lat, m_parked.lon);
    m_homeGeo.search(ask);
}

void Controller::keepPlace(const QString &address, double lat, double lon)
{
    if (address.isEmpty() || (lat == 0 && lon == 0)) return;
    QString what = address == m_home ? QStringLiteral("Zuhause") : address == m_work ? QStringLiteral("Arbeit") : QString();
    for (const QVariant &v : favorites())
        if (what.isEmpty() && v.toMap().value(QStringLiteral("address")).toString() == address) what = QStringLiteral("Favorit");
    if (what.isEmpty()) return;
    QSettings st;
    QVariantMap known = st.value(QStringLiteral("nav/places")).toMap();
    if (!known.contains(address)) appendLog(QStringLiteral("Karte: %1 wird markiert").arg(what));
    known.insert(address, QVariantList{lat, lon});
    st.setValue(QStringLiteral("nav/places"), known);
    updatePlaces();
}

void Controller::setWorkAddress(const QString &a)
{
    if (a == m_work) return;
    m_work = a.trimmed();
    QSettings().setValue(QStringLiteral("nav/work"), m_work);
    updatePlaces();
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

QVariantList Controller::favorites() const
{
    return QSettings().value(QStringLiteral("nav/favorites")).toList();
}

void Controller::saveFavorites(const QVariantList &l)
{
    QSettings().setValue(QStringLiteral("nav/favorites"), l);
    updatePlaces();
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
