// Small helpers that watch the car while driving and parking:
//  - ice: outside temperature at or below 3 °C -> one warning (again after > 5 °C)
//  - break: after "warn/pauseMin" minutes of driving (a stop of 15 min resets,
//    also across connections) -> reminder with the nearest rest area (OSM)
//  - car check: tyre warning, open doors / hood / boot while driving, and at
//    "P" a short check (service due, tyres, boot) - from the car's ExLAP data
//    (doorState, tyreStates, serviceOil, serviceInspection). Windows are not
//    in ExLAP, the car's own light warning is better than a guess here.
#pragma once

#include <QDate>
#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantMap>

class QNetworkAccessManager;

class CarWatch : public QObject
{
    Q_OBJECT
public:
    explicit CarWatch(QObject *parent = nullptr);

    void attach();   // car connected
    void detach();   // car gone: keep the driving time
    // about once a second; kmh < 0 unknown, lat/lon 0 unknown, bearing in degrees or < 0
    void update(const QVariantMap &vals, double outsideC, double kmh, double lat, double lon, double bearing);
    void parked(const QVariantMap &vals); // gear P

    int drivenMinutes() const { return int(m_driveMs / 60000); }

signals:
    void alert(const QString &head, const QString &text, int beeps); // beeps: 0 none
    void log(const QString &line);

private:
    void checkIce(double outsideC);
    void checkBreak(double kmh, double lat, double lon, double bearing);
    void checkDriving(const QVariantMap &vals, double kmh);
    void findRestArea(double lat, double lon, double bearing);
    void saveDrive();
    static QStringList openParts(const QVariantMap &vals);
    static QStringList tyreIssues(const QVariantMap &vals);
    static QString serviceDue(const QVariantMap &vals, const QString &url, const QString &name);

    bool m_iceArmed = true;
    qint64 m_driveMs = 0;       // driving time of this block (no 15 min stop)
    qint64 m_lastMove = 0;      // epoch ms of the last movement
    qint64 m_lastTick = 0;
    qint64 m_warnedAtMs = 0;    // m_driveMs when the last break reminder came
    qint64 m_savedAt = 0;
    QSet<QString> m_openShown;  // doors already warned about this drive
    QString m_tyreShown;
    bool m_restBusy = false;
    QNetworkAccessManager *m_net = nullptr;
};
