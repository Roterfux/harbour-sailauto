// ExLAP: the in-car data protocol of VW / Audi / Skoda / Seat MIB2 head units
// (fuel level, range, temperatures, ...). It runs as XML on the Android Auto
// channel "com.vwag.infotainment.gal.exlap". Several logins ("credentials")
// share that channel, each inside <ExlapStatement session_id="...">; each
// login sees a different set of data addresses (URLs).
//
// Protocol and the public logins: see the exlap crate (MIT/Apache) and the
// aa-proxy-rs project. This is an own implementation for SailAuto.
//
// Everything that comes in is written to ~/Documents/SailAuto/Fahrzeugdaten/
// for analysis; the known values (range, tank, outside temperature) are used.
#pragma once

#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

namespace aap { class Session; }

class Exlap : public QObject
{
    Q_OBJECT
public:
    explicit Exlap(QObject *parent = nullptr);

    void attach(aap::Session *session); // a new car connection
    void detach();

    bool active() const { return m_ready > 0; }
    double rangeKm() const { return m_rangeKm; }          // -1 unknown
    double tankPercent() const { return m_tankPct; }      // -1 unknown
    double outsideTemp() const { return m_outside; }      // -999 unknown
    double yawRate() const { return m_yaw; }              // deg/s, -999 unknown
    double consumption() const { return m_cons; }         // l/100 km (long term), -1 unknown
    double consumptionSinceStart() const { return m_consShort; } // l/100 km since ignition, -1 unknown
    double speedKmh() const { return m_kmh; }
    double odometerKm() const { return m_odo; }           // -1 unknown
    bool rangeEstimated() const { return m_rangeEst; }    // range from tank x size / consumption
    bool fuelWarning() const { return m_fuelWarn; }       // the car's own low-fuel warning
    void setTankLiters(double l) { m_tankLiters = l; }
    // Driving style of this connection (from the car's acceleration signals)
    struct DriveStats { int hardBrakes = 0, hardAccels = 0, kickdowns = 0; double maxLatG = 0, maxBrake = 0; };
    DriveStats driveStats() const { return m_drive; }

    QVariantMap values() const { return m_values; }       // "url/name" -> value (for the info page)
    // Car radio (from the RDS/DAB text, Radio_Text): station, "Artist - Title", other text
    struct CarRadio { QString station, artist, title, extra; int volume = -1, maxVolume = 30; bool muted = false;
                      qint64 freq = 0;      // Hz of the station when known (list match / own tuning)
                      qint64 songMs = -1;   // how long the song plays, -1: its start was not seen
                      QString source;       // System_activeSource ("radio", ...), "" unknown
                      bool traffic = false; }; // traffic announcement running (Radio_TA)
    // Stations the car can receive (Radio_FMStations): RDS name, Hz, PI code
    struct FmStation { QString name; qint64 freq = 0; int pi = 0; QHash<QString, QString> raw; }; // raw: list values as sent (escaped)
    QVector<FmStation> fmStations() const { return m_fm; }
    // Tune one of fmStations(): Radio_TuneStation, if refused Radio_TuneFrequency
    bool tuneStation(const FmStation &st);
    CarRadio carRadio() const;
    void radioText(const QString &text); // sorts one text in (public for tests)
    // Commands to the car (ExLAP functions, e.g. "Radio_StationNext"); false: not offered
    bool canCall(const QString &url) const { return m_functions.contains(url); }
    bool call(const QString &url, const QString &params = QString()); // params: <Abs name=.. val=../> ...
    QString status() const { return m_status; }
    QString dumpFile() const { return m_file.fileName(); }

    // ExLAP digest: base64(sha256(user:pass:nonce:cnonce)), each part cut to 44 characters
    static QString digest(const QString &user, const QString &pass, const QString &nonce, const QString &cnonce);

signals:
    void handNear(bool near); // car's proximity sensor at the display
    void log(const QString &line);
    void changed(); // a known value changed
    void radioChanged();
    void stationsChanged();
    void nightDesign(bool night); // the car's display design (light sensor), on change
    // Sound_Volume from the car: which source the volume knob controls now, its level
    void soundVolume(const QString &source, int volume, bool muted);

private:
    enum St { Pending, WaitConn, WaitInit, Caps, Challenge, AuthResult, Directory, Ready, Failed };
    struct Sess { int cred = 0; QString sid; St st = Pending; int dirReq = -1; int urls = 0; };

    void onOpened(const QString &name);
    void onData(const QByteArray &msg);
    void handleXml(const QString &xml);
    void feed(int idx, const QString &inner);
    void handleDat(const QString &xml);
    void startNext();
    void resetSessions();
    int request(int idx, const QString &body);
    void sendXml(const QString &xml);
    void dump(const QString &dir, const QString &text);
    void openDump();
    void setStatus(const QString &s);

    QPointer<aap::Session> m_session;
    QVector<Sess> m_sess;
    int m_framing = -1;     // -1 unknown, 0 plain XML, 1 with a 2-byte message id
    quint16 m_frameId = 0;
    int m_badFrames = 0;
    QTimer m_probe;         // no beacon from the car: try the framings ourselves
    // commands go out at most every 400 ms (the car answers "request_too_fast" otherwise)
    QList<QPair<QString, QString>> m_callQueue; // url, params
    QElapsedTimer m_lastCall;
    QTimer m_callTimer;
    QHash<int, QPair<QString, QString>> m_callParams; // request id -> url, params (resent once when too fast)
    QSet<int> m_callResent;
    bool sendCall(const QString &url, const QString &params, bool resent);
    void pumpCalls();
    // subscribes go out a few at a time: the car silently drops a burst (only 34 of 148 answered)
    struct SubReq { int idx; QString url; int ival; int tries; };
    QList<SubReq> m_subQueue;
    QHash<int, SubReq> m_subPending; // request id -> subscribe
    QHash<int, qint64> m_subSentAt;  // request id -> m_subClock ms
    QElapsedTimer m_subClock;
    QTimer m_subTimer;
    int m_subOk = 0, m_subFail = 0, m_subLost = 0;
    int m_subLogged = 0; // total already in the log
    void pumpSubs();
    int m_probeStep = 0;
    int m_ready = 0;
    QSet<QString> m_subscribed;
    QSet<QString> m_asked;     // command descriptions asked for
    QHash<QString, int> m_functions; // command -> session that offers it
    QHash<int, QString> m_calls;     // request id -> command (answer goes to the log)
    QHash<QString, QString> m_lastRaw;    // url -> last Dat (log only changes)
    QVariantMap m_values;
    CarRadio m_radio;
    QElapsedTimer m_radioStationSeen, m_radioSongClock;
    QStringList m_radioRecent;
    QElapsedTimer m_radioTuned; // station command sent: the next short name is the new station
    QVector<FmStation> m_fm;
    QElapsedTimer m_fmLogged;
    QStringList m_radioExtras;
    int m_nightDesign = -1;
    QElapsedTimer m_radioStationSince, m_radioSongStart; // song start: only when seen (station on for a while)
    bool m_radioSongStartKnown = false;
    void radioSongChanged(const QString &oldArtist, const QString &oldTitle); // last texts that were neither station nor 'Artist - Title'
    // Radio_Tune*: the car wants every In value, missing ones as state="nodata". Several ways
    // to say it are tried in turn until the car takes one; that one goes first next time
    struct TuneTry { int variant; QString url, params; };
    QVector<TuneTry> m_tuneTries;
    QString m_tuneCurUrl, m_tuneCurParams;
    int m_tuneCur = 0, m_tuneGood = 0;
    QHash<QString, QVector<QPair<QString, QString>>> m_inParams; // command -> its In values (tag, name) in order
    QString callXml(const QString &url, const QHash<QString, QString> &vals) const;
    // The car takes a tune command while another source plays, but its tuner stays put:
    // switch to FM first and hold the command until the radio is the source (4 s at most).
    // An accepted command counts once Radio_Tuner shows the frequency (6 s at most)
    TuneTry m_tuneWaiting;
    bool m_tuneWaitingSet = false;
    QTimer m_tuneWaitTimer, m_tuneCheckTimer;
    qint64 m_tuneTarget = 0, m_tunerHz = 0;
    bool tuneSend(const TuneTry &t);
    void tuneNext();
    void tuneDone();
    void tuneWaited();
    void parseFunctions(const QString &xml);
    static QString stationKey(const QString &name); // upper case letters/digits, Ö -> OE
    int fmMatch(const QString &text) const;         // index in m_fm whose name is in text, -1
    QSet<QString> m_seenUrls;
    double m_rangeKm = -1, m_tankPct = -1, m_outside = -999, m_yaw = -999;
    double m_cons = -1, m_consCycle = -1, m_consShort = -1, m_odo = -1, m_kmh = -1, m_tankLiters = 58;
    bool m_rangeEst = false, m_fuelWarn = false, m_rangeFromCar = false;
    void estimateRange();
    DriveStats m_drive;
    bool m_brakeArmed = false, m_accelArmed = false, m_kickArmed = false;
    QElapsedTimer m_valueLog;
    QString m_status;
    QFile m_file;
    QString m_partial;      // XML split over several messages
    int m_closedCount = 0;
    bool m_connLogged = false, m_stepLogged = false, m_initLogged = false, m_capsLogged = false, m_oddLogged = false;
};
