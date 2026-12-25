#pragma once

#include <QDBusConnection>
#include <QString>

// Switches the mobile network of one modem off and on again: like a short flight mode, but Wi-Fi
// and Bluetooth stay on. Refuses while there is network or a call. Blocks for some seconds.
namespace ModemReset {

enum Result { Done = 0, Failed = 1, NotNeeded = 2, Call = 3, Denied = 4 };
Result run(QDBusConnection bus, const QString &path, int pauseMs);

} // namespace ModemReset
