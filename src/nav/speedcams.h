// Fixed speed cameras from OpenStreetMap (Overpass): nodes
// highway=speed_camera and the devices of enforcement relations (maxspeed,
// average speed). Fetched for about 30 x 30 km around the car, again after
// 10 km. Only what volunteers mapped: mobile checks are not in it.
//
// Using such warnings while driving is forbidden in some countries
// (Germany, Switzerland, ...): off by default, the driver decides.
#pragma once

#include "../net/services.h"

#include <QObject>
#include <QVector>

class QNetworkAccessManager;

struct SpeedCam {
    qint64 id = 0;
    double lat = 0, lon = 0;
    int maxspeed = 0;        // km/h, 0 = not mapped
    bool average = false;    // section control (start / end)
};

class SpeedCams : public QObject
{
    Q_OBJECT
public:
    explicit SpeedCams(QObject *parent = nullptr);
    void update(double lat, double lon);       // fetches when needed
    const QVector<SpeedCam> &cams() const { return m_cams; }

signals:
    void changed();
    void log(const QString &line);

private:
    QNetworkAccessManager *m_net = nullptr;
    QVector<SpeedCam> m_cams;
    double m_lat = 1000, m_lon = 1000;
    bool m_busy = false;
    Services::Pause m_pause;
};
