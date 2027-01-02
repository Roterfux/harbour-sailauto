#pragma once

#include "signalwerte.h"

#include <QObject>
#include <QVariantMap>
#include <functional>

class QDBusMessage;

// Which way the phone goes to the internet, and whether that way works.

// From ConnMan's GetServices
struct Link {
    QString via;                 // "wifi", "cellular", "vpn", ...: what the default route uses; empty: offline
    bool online = false;         // ConnMan's own internet check has passed
    bool wifi = false, mobile = false; // connected at all
    int wifiDbm = Signal::kNone;
    int wifiMhz = 0;
    QString wifiName;            // shown only; never stored or shared (gives the location away)

    static Link fromConnman(const QDBusMessage &getServices);
    static int wifiLevel(int dbm);
    static QString wifiBand(int mhz);
    static QString viaText(const QString &via);
    QVariantMap toMap() const;
};

// One connection attempt over the default route. No content is transferred.
struct Probe {
    enum Result { NotDone, Ok, NoName, NoAnswer };
    Result result = NotDone;
    int ms = 0; // time until the other side has answered (one round trip)

    static void start(const QString &host, quint16 port, int timeoutMs, QObject *context,
                      const std::function<void(const Probe &)> &done);
};
