// OBD2 over an ELM327 adapter (the cheap plug for the diagnostic port).
// Two ways in: WLAN adapters (TCP, usually 192.168.0.10:35000) and
// Bluetooth adapters (classic SPP / RFCOMM; pair it first in the phone's
// Bluetooth settings, PIN mostly 1234 or 0000).
//
// Only standard OBD2 (SAE J1979) is read: mode 01 live data for the PIDs
// the car says it supports, mode 03 stored fault codes. Nothing is written
// to the car, fault codes are never cleared from here.
//
// Bluetooth needs no QtBluetooth: a plain RFCOMM socket is enough.
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

class QSocketNotifier;
class QTcpSocket;

class Obd : public QObject
{
    Q_OBJECT
public:
    enum Mode { Off = 0, Wlan = 1, Bluetooth = 2 };
    explicit Obd(QObject *parent = nullptr);
    ~Obd() override;

    // target: "host:port" for WLAN, "AA:BB:CC:DD:EE:FF" (optionally ":channel") for Bluetooth
    void start(Mode mode, const QString &target);
    void stop();

    bool active() const { return m_state == Polling; }
    QString status() const { return m_status; }
    // key -> number, keys see kPids in obd.cpp ("rpm", "coolant", ...)
    QVariantMap values() const { return m_values; }
    double value(const QString &key, double fallback = -999) const { return m_values.value(key, fallback).toDouble(); }
    QStringList faultCodes() const { return m_dtcs; }
    // for the statistics page: German name, formatted value
    QVariantList rows() const;

signals:
    void changed();
    void statusChanged();
    void log(const QString &line);

private:
    enum State { Idle, Connecting, Init, Probe, Polling };
    void connectNow();
    void disconnectNow(const QString &why);
    void send(const QString &cmd);
    void onData(const QByteArray &data);
    void onAnswer(const QString &cmd, const QStringList &lines);
    void next();
    void setStatus(const QString &s);
    bool writeRaw(const QByteArray &b);
    void readFd();

    Mode m_mode = Off;
    QString m_target;
    State m_state = Idle;
    QString m_status;
    QPointer<QTcpSocket> m_tcp;
    int m_fd = -1;
    QSocketNotifier *m_readN = nullptr, *m_writeN = nullptr;
    QByteArray m_buf;
    QString m_pending;          // command waiting for its '>' prompt
    QTimer m_timeout, m_retry, m_pace;
    QStringList m_initCmds;
    QVector<int> m_supported;   // mode 01 PIDs the car has
    int m_probeBase = 0;
    bool m_can = false;
    int m_cycle = 0, m_pos = 0;
    int m_noData = 0;
    QElapsedTimer m_dtcAge;
    QVariantMap m_values;
    QStringList m_dtcs;
    bool m_loggedPolling = false;
};
