// Sends a short SMS the way the Sailfish Messages app does: through
// Telepathy (telepathy-ring) on the session bus. The channel goes through
// the channel dispatcher, so commhistoryd sees it and the reply shows up in
// the Messages conversation like one typed on the phone.
//
// Steps: AccountManager (ring account) -> ChannelDispatcher.EnsureChannel
// (text channel to the number) -> ChannelRequest.Proceed -> SucceededWithChannel
// -> Channel.Interface.Messages.SendMessage.
#pragma once

#include <QDBusObjectPath>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

class SmsSender : public QObject
{
    Q_OBJECT
public:
    explicit SmsSender(QObject *parent = nullptr);
    // One at a time; a second send while one is running fails at once.
    void send(const QString &number, const QString &text);
    bool busy() const { return !m_number.isEmpty(); }

signals:
    void done(const QString &number, bool ok, const QString &error);
    void log(const QString &line);

private slots:
    void onSucceeded(const QDBusObjectPath &connection, const QVariantMap &connProps,
                     const QDBusObjectPath &channel, const QVariantMap &chanProps);
    void onFailed(const QString &error, const QString &message);

private:
    void nextAccount(QStringList accounts); // finds the SIM's account, then sends
    void sendWith(const QString &account);
    void finish(bool ok, const QString &error);
    void sendOn(const QString &connection, const QString &channel);
    QString m_number, m_text, m_request;
};
