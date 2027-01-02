#include "ausfaelle.h"
#include "meter.h"
#include "modemreset.h"
#include "waechter.h"

#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QQmlContext>
#include <QQuickView>
#include <QScopedPointer>
#include <QSettings>
#include <QSocketNotifier>
#include <csignal>
#include <cstring>
#include <keepalive/backgroundactivity.h>
#include <sailfishapp.h>
#include <unistd.h>

namespace {
int s_pipe[2];

void setNames(QCoreApplication *app)
{
    app->setOrganizationName(QStringLiteral("org.roterfux"));
    app->setApplicationName(QStringLiteral("harbour-netzmesser"));
}

void restartModem(const QString &path, QObject *parent, const std::function<void(int)> &done)
{
    auto *p = new QProcess(parent);
    QObject::connect(p, static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), parent, [p, done](int code, QProcess::ExitStatus s) {
        p->deleteLater();
        done(s == QProcess::NormalExit ? code : int(ModemReset::Failed));
    });
    QObject::connect(p, &QProcess::errorOccurred, parent, [p, done](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        p->deleteLater();
        done(ModemReset::Failed);
    });
    p->start(QStringLiteral("/usr/libexec/harbour-netzmesser-modemneustart"), {path});
}

// The background service (harbour-netzmesser-protokoll.service): no window
int watch(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    setNames(&app);
    Watcher watcher(QDBusConnection::systemBus(), OutageLog::defaultFile());
    watcher.setResetAllowed([]() { QSettings s; s.sync(); return s.value(QStringLiteral("autoReset"), false).toBool(); });
    watcher.setResetter([&app](const QString &path, const std::function<void(int)> &done) { restartModem(path, &app, done); });

    // Timers stand still while the phone sleeps; this wakes it, and only during an outage
    BackgroundActivity activity;
    QObject::connect(&activity, &BackgroundActivity::running, &watcher, &Watcher::look);
    QObject::connect(&watcher, &Watcher::wake, &activity, [&activity](int seconds) {
        const bool blocked = activity.blockSignals(true); // run() must not call look() again
        if (seconds == 0) activity.run();
        else if (seconds < 0) activity.stop();
        else activity.wait(seconds, seconds + 30);
        activity.blockSignals(blocked);
    });

    // SIGHUP: the app has changed a setting
    if (pipe(s_pipe) == 0) {
        auto *n = new QSocketNotifier(s_pipe[0], QSocketNotifier::Read, &app);
        QObject::connect(n, &QSocketNotifier::activated, &watcher, [&watcher]() {
            char c;
            if (read(s_pipe[0], &c, 1) == 1) watcher.look();
        });
        std::signal(SIGHUP, [](int) { const char c = 1; if (write(s_pipe[1], &c, 1) != 1) {} });
    }

    QFile boot(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    boot.open(QIODevice::ReadOnly);
    watcher.start(QString::fromLatin1(boot.readAll().trimmed()));
    return app.exec();
}
} // namespace

int main(int argc, char *argv[])
{
    if (argc > 1 && !std::strcmp(argv[1], "--protokoll")) return watch(argc, argv);

    QScopedPointer<QGuiApplication> app(SailfishApp::application(argc, argv));
    setNames(app.data());
    Meter meter(QDBusConnection::systemBus());
    Outages outages(OutageLog::defaultFile());
    outages.check();
    QScopedPointer<QQuickView> view(SailfishApp::createView());
    view->rootContext()->setContextProperty(QStringLiteral("meter"), &meter);
    view->rootContext()->setContextProperty(QStringLiteral("outages"), &outages);
    view->setSource(SailfishApp::pathToMainQml());
    view->show();
    return app->exec();
}
