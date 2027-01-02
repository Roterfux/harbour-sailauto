// Runs with the group sailfish-radio (setgid), because oFono lets nobody else switch a modem.
// So it does only this one thing, takes only the modem's path and ignores the environment.
#include "../src/modemreset.h"

#include <QCoreApplication>
#include <cstdlib>

int main(int argc, char **argv)
{
    clearenv();
    QCoreApplication app(argc, argv);
    if (argc != 2) return ModemReset::Failed;
    return ModemReset::run(QDBusConnection::systemBus(), QString::fromLocal8Bit(argv[1]), 3000);
}
