// Controller: USB cable and the root helper for it
#include "controller.h"
#include "net/services.h"
#include "aap/usbaccessory.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QLatin1Char>
#include <QLatin1String>
#include <QRegularExpression>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTimer>

namespace {
const char kAoaRequest[] = "/run/harbour-sailauto-req/request";
const char kAoaState[] = "/run/harbour-sailauto/state";
const char kAoaLog[] = "/run/harbour-sailauto/last.log";
}

bool Controller::requestAoa(const QString &cmd)
{
    QFile f(QString::fromLatin1(kAoaRequest));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        appendLog(QStringLiteral("USB: Root-Dienst nicht erreichbar (%1). Manuell: devel-su sh "
                                 "/usr/share/harbour-sailauto/aoa-gadget.sh %2")
                      .arg(f.errorString(), cmd));
        return false;
    }
    f.write(cmd.toLatin1() + '\n');
    return true;
}

QString Controller::aoaState() const
{
    QFile f(QString::fromLatin1(kAoaState));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromLatin1(f.readAll()).trimmed();
}

bool Controller::startUsb()
{
    m_usbWanted = true;
    emit listeningChanged();
    setStatus(QStringLiteral("USB wird umgeschaltet"));
    m_aoaRequested = requestAoa(QStringLiteral("on"));
    m_aoaWait.start();
    m_aoaReported = false;
    m_autoReplugs = 0;
    m_usbStartedAt = QDateTime::currentDateTime();
    appendLog(QStringLiteral("USB: schalte auf Android-Accessory-Modus"));
    m_usbRetry.start(500);
    return true;
}

void Controller::stopUsb()
{
    const bool was = m_usbWanted;
    m_usbWanted = false;
    m_usbRetry.stop();
    m_usbKick.stop();
    if (m_session && qobject_cast<UsbAccessoryDevice *>(m_socket.data()))
        disconnectHeadUnit();
    if (was && m_aoaRequested) {
        requestAoa(QStringLiteral("off"));
        appendLog(QStringLiteral("USB: zurück auf normalen Modus"));
    }
    m_aoaRequested = false;
    emit listeningChanged();
    setStatus(listening() ? QStringLiteral("Warte auf Head Unit") : QStringLiteral("Bereit"));
}

void Controller::setAutostart(bool on)
{
    if (on == m_autostart) return;
    m_autostart = on;
    QSettings().setValue(QStringLiteral("autostart"), on);
    emit autostartChanged();
    if (on) m_carPoll.start(); else m_carPoll.stop();
    appendLog(on ? QStringLiteral("Autostart: an (Root-Dienst wird eingeschaltet)")
                 : QStringLiteral("Autostart: aus"));
    if (!requestAoa(on ? QStringLiteral("autoon") : QStringLiteral("autooff"))) return;
    QTimer::singleShot(4000, this, [this, on]() {
        QFile f(QStringLiteral("/run/harbour-sailauto/autostart"));
        const QString st = f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
        if (st == (on ? QLatin1String("on") : QLatin1String("off"))) {
            QFile c(m_certDir + QStringLiteral("/cars"));
            const QString cars = c.open(QIODevice::ReadOnly)
                ? QString::fromLatin1(c.readAll()).trimmed().replace(QLatin1Char('\n'), QLatin1Char(' ')) : QString();
            appendLog(!on ? QStringLiteral("Autostart: Root-Dienst aus")
                          : QStringLiteral("Autostart: Root-Dienst läuft. Bekannte Autos (Bluetooth): %1")
                                .arg(cars.isEmpty() ? QStringLiteral("noch keins – einmal per USB verbinden") : cars));
        } else {
            QFile l(QStringLiteral("/run/harbour-sailauto/last.log"));
            l.open(QIODevice::ReadOnly);
            appendLog(QStringLiteral("Autostart: Root-Dienst meldet \"%1\" %2").arg(st, QString::fromUtf8(l.readAll()).trimmed()));
        }
    });
}

void Controller::startedByCar()
{
    appendLog(QStringLiteral("Autostart: vom Auto gestartet"));
    if (!m_usbWanted) startUsb();
}

void Controller::checkCarSignal()
{
    const QDateTime t = QFileInfo(QStringLiteral("/run/harbour-sailauto/car")).lastModified();
    if (!t.isValid() || t == m_lastCarSeen) return;
    m_lastCarSeen = t;
    if (m_usbWanted) return;
    appendLog(QStringLiteral("Autostart: Auto erkannt, schalte USB ein"));
    startUsb();
}

void Controller::rememberCar(const QString &mac)
{
    const QString m = mac.trimmed().toUpper();
    if (!QRegularExpression(QStringLiteral("^([0-9A-F]{2}:){5}[0-9A-F]{2}$")).match(m).hasMatch()) return;
    const QString path = m_certDir + QStringLiteral("/cars");
    QFile f(path);
    QStringList cars;
    if (f.open(QIODevice::ReadOnly)) {
        cars = QString::fromLatin1(f.readAll()).split(QLatin1Char('\n'), QString::SkipEmptyParts);
        f.close();
    }
    if (cars.contains(m)) return;
    cars << m;
    QDir().mkpath(m_certDir);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(cars.join(QLatin1Char('\n')).toLatin1() + '\n');
        appendLog(QStringLiteral("Autostart: Auto-Bluetooth %1 gemerkt (startet SailAuto, wenn sich das Telefon "
                                 "damit verbindet)").arg(m));
    }
}

void Controller::replugUsb()
{
    if (!m_usbWanted || !m_aoaRequested) {
        appendLog(QStringLiteral("USB: neu verbinden geht nur, wenn der USB-Schalter an ist"));
        return;
    }
    m_lastReplug.start();
    m_usbKick.stop();
    appendLog(QStringLiteral("USB: verbinde neu (Gerät kurz ab- und wieder anmelden)"));
    if (!requestAoa(QStringLiteral("replug"))) return;
    // The open session gets a read error ("USB getrennt"), then tryOpenUsb reopens.
    m_usbRetry.start(2000);
}

void Controller::tryOpenUsb()
{
    if (!m_usbWanted || m_session) return;
    // Autostart watcher switched USB back to normal (car gone for 60 s).
    if (m_aoaRequested && m_aoaReported && aoaState() == QLatin1String("off")
        && QFileInfo(QString::fromLatin1(kAoaState)).lastModified() > m_usbStartedAt) {
        appendLog(QStringLiteral("USB: Auto weg, Root-Dienst hat USB auf normal gestellt"));
        m_usbWanted = false;
        m_aoaRequested = false;
        m_usbRetry.stop();
        m_usbKick.stop();
        emit listeningChanged();
        setStatus(QStringLiteral("Bereit"));
        return;
    }
    if (m_aoaRequested && !m_aoaReported) {
        const QString st = aoaState();
        if (st == QLatin1String("error")) {
            QFile f(QString::fromLatin1(kAoaLog));
            f.open(QIODevice::ReadOnly);
            appendLog(QStringLiteral("USB-Umschaltung fehlgeschlagen: ") + QString::fromUtf8(f.readAll()).trimmed());
            m_aoaReported = true;
            stopUsb();
            return;
        }
        if (st != QLatin1String("on")) {
            if (m_aoaWait.elapsed() < 6000) return; // keep waiting for the root service
            appendLog(QStringLiteral("USB: Root-Dienst meldet nichts (Status \"%1\"). Versuche trotzdem. "
                                     "Manuell: devel-su sh /usr/share/harbour-sailauto/aoa-gadget.sh on").arg(st));
        } else {
            appendLog(QStringLiteral("USB: Accessory-Modus an (18d1:2d00). Kabel ans Auto / an den PC."));
        }
        m_aoaReported = true;
        m_usbRetry.setInterval(2000);
        setStatus(QStringLiteral("Warte auf USB"));
    }
    QString path = QString::fromLocal8Bit(qgetenv("SAILAUTO_USB_DEVICE"));
    if (path.isEmpty()) path = QStringLiteral("/dev/usb_accessory");
    // Open only once the car has (re)configured the USB port. Opening while
    // the cable is out gives a stale connection the car never talks to
    // (reconnect took 15+ s). The UDC state is world-readable.
    if (qEnvironmentVariableIsEmpty("SAILAUTO_USB_DEVICE")) {
        const QDir udc(QStringLiteral("/sys/class/udc"));
        const QStringList ctrls = udc.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System);
        if (!ctrls.isEmpty()) {
            QFile st(udc.filePath(ctrls.first() + QStringLiteral("/state")));
            const QString state = st.open(QIODevice::ReadOnly) ? QString::fromLatin1(st.readAll()).trimmed() : QString();
            if (!state.isEmpty() && state != QLatin1String("configured")) {
                if (state != m_lastUdcState) {
                    m_lastUdcState = state;
                    appendLog(QStringLiteral("USB: warte auf das Auto (Anschluss: %1)").arg(state));
                    setStatus(QStringLiteral("Warte auf Kabel/Auto"));
                }
                m_usbRetry.start(1000);
                return;
            }
            if (!m_lastUdcState.isEmpty() && state != m_lastUdcState)
                appendLog(QStringLiteral("USB: Auto verbunden (Anschluss: %1)").arg(state));
            m_lastUdcState = state;
        }
    }
    auto *dev = new UsbAccessoryDevice(path, this);
    if (!dev->open(QIODevice::ReadWrite)) {
        static QString lastError;
        if (dev->errorString() != lastError) {
            lastError = dev->errorString();
            QString who;
            if (dev->errorString().contains(QStringLiteral("busy"), Qt::CaseInsensitive)) {
                // Who holds it? (only our own user's processes are visible)
                const QDir proc(QStringLiteral("/proc"));
                for (const QString &pid : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                    bool num = false;
                    pid.toInt(&num);
                    if (!num || pid.toLongLong() == QCoreApplication::applicationPid()) continue;
                    const QDir fds(proc.filePath(pid + QStringLiteral("/fd")));
                    for (const QString &fd : fds.entryList(QDir::System | QDir::NoDotAndDotDot)) {
                        if (QFile::symLinkTarget(fds.filePath(fd)) != path) continue;
                        QFile cmd(proc.filePath(pid + QStringLiteral("/cmdline")));
                        cmd.open(QIODevice::ReadOnly);
                        who += QStringLiteral(" PID %1 (%2)").arg(pid, QString::fromLocal8Bit(cmd.readAll()).replace(QLatin1Char('\0'), QLatin1Char(' ')).trimmed());
                    }
                }
                if (who.isEmpty()) who = QStringLiteral(" (unbekannt; Root- oder fremder Prozess, oder alte Instanz hängt)");
            }
            appendLog(who.isEmpty()
                          ? QStringLiteral("USB: /dev/usb_accessory nicht offen (%1). Ist aoa-gadget.sh on gelaufen?").arg(lastError)
                          : QStringLiteral("USB: /dev/usb_accessory ist belegt von%1. Andere SailAuto-Instanz schließen "
                                           "oder Telefon neu starten.").arg(who));
        }
        delete dev;
        m_usbRetry.start();
        return;
    }
    m_usbRetry.stop();
    connect(dev, &UsbAccessoryDevice::disconnected, this, [this](int error) {
        if (!m_session) return;
        const UsbAccessoryDevice::Line now = UsbAccessoryDevice::line();
        const bool replugged = m_lastReplug.isValid() && m_lastReplug.elapsed() < 5000; // our own doing
        onSessionClosed(QStringLiteral("USB getrennt"));
        appendLog(QStringLiteral("USB: beim Abbruch %1, Lesefehler %2").arg(UsbAccessoryDevice::describe(now)).arg(error));
        // the root service re-registers USB too, when the car asks for it
        for (const char *n : {"watch.log", "autostart.log"}) {
            QFile f(QStringLiteral("/run/harbour-sailauto/") + QLatin1String(n));
            if (QFileInfo(f).lastModified().secsTo(QDateTime::currentDateTime()) > 15 || !f.open(QIODevice::ReadOnly)) continue;
            appendLog(QStringLiteral("USB: Root-Dienst kurz davor: ") + QString::fromUtf8(f.readAll()).trimmed().section(QLatin1Char('\n'), -2).right(200));
        }
        if (replugged) return;
        QTimer::singleShot(700, this, [this]() { // the first look can be too early
            const UsbAccessoryDevice::Line l = UsbAccessoryDevice::line();
            appendLog(QStringLiteral("USB: 0,7 s danach %1%2").arg(UsbAccessoryDevice::describe(l),
                l.power == 0 ? QStringLiteral(" -> Strom weg: Kabel oder Buchse ohne Kontakt, oder das Auto hat die Buchse abgeschaltet")
                : l.power == 1 ? QStringLiteral(" -> Strom noch da: nur die Daten sind weg (Datenadern im Kabel, oder das Auto hat neu gestartet)")
                               : QString()));
        });
    });
    attachTransport(dev, QStringLiteral("USB-Accessory geöffnet, warte auf Head Unit"));
    // Just lost while running: the car normally talks at once, so do not wait as long
    if (m_session) m_usbKick.start(m_lostClock.isValid() && m_lostClock.elapsed() < 120000 ? 6000 : 12000);
}
