// Follows Pure Maps' navigation over its D-Bus API
// (io.github.rinigus.PureMaps, /io/github/rinigus/PureMaps/navigator) and
// provides what the car screen shows: next maneuver, distances, times.
// Polls once a second while Pure Maps runs.
#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <functional>

class QDBusMessage;

struct NavState {
    bool app = false;        // Pure Maps is running
    bool running = false;    // navigation active
    bool hasRoute = false;
    bool alongRoute = false;
    QString icon;            // maneuver icon name, e.g. "turn-left"
    QString manDist, manTime, street, narrative;
    QString destDist, destTime, destEta;
    int progress = 0;
    int roundaboutExit = 0;
    double destSeconds = 0;  // remaining time (own navigation)
    QString destDelay;       // "+7 min Stau" (traffic on the route)
    // Lanes before the next maneuver: "left,straight*,straight|right*" (* = take this lane)
    QString lanes;
    int blink = 0;           // the indicator belongs on now: -1 left, 1 right (own navigation)
    bool operator==(const NavState &o) const;
    bool operator!=(const NavState &o) const { return !(*this == o); }
};

class PureMapsClient : public QObject
{
    Q_OBJECT
public:
    explicit PureMapsClient(QObject *parent = nullptr);
    void start();
    void stop();
    const NavState &state() const { return m_state; }
    // Maneuver icon from the Pure Maps installation (white variant), cached.
    // Null image if not found; the car screen then draws its own arrow.
    QImage icon(const QString &name, int size);
    void stopNavigation();
    // Destination: Pure Maps search (shows results on the phone; pick one and
    // "Route" there).
    void search(const QString &text);
    // Start the route Pure Maps has (hasRoute && !running).
    void startNavigation();
    // Show a picked destination in Pure Maps (there: "Navigate").
    void showPoi(const QString &title, double lat, double lon);

signals:
    void changed();
    void log(const QString &line);

private:
    void poll();
    void update(const NavState &s);
    bool m_polling = false;
    void send(const char *path, const char *iface, const char *method, const QVariantList &args,
              const std::function<void(const QDBusMessage &)> &done);
    QTimer m_timer;
    NavState m_state;
    QHash<QString, QImage> m_icons;
};
