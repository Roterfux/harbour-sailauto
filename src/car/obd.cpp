#include "obd.h"

#include <QLocale>
#include <QSocketNotifier>
#include <QTcpSocket>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

// Bluetooth RFCOMM without the BlueZ headers (they are not in every SDK target)
const int kAfBluetooth = 31;
const int kBtProtoRfcomm = 3;
struct SockaddrRc {
    unsigned short family;
    unsigned char bdaddr[6]; // little endian: reversed against "AA:BB:..."
    unsigned char channel;
};

struct Pid {
    int pid;
    const char *key;
    const char *name;   // German, for the phone
    const char *unit;
    int decimals;
    bool fast;          // every cycle; the others one at a time in between
    double (*calc)(const QByteArray &d);
};

double A(const QByteArray &d) { return d.size() > 0 ? quint8(d[0]) : 0; }
double AB(const QByteArray &d) { return d.size() > 1 ? quint8(d[0]) * 256.0 + quint8(d[1]) : 0; }

const Pid kPids[] = {
    {0x0C, "rpm", "Drehzahl", "U/min", 0, true, [](const QByteArray &d) { return AB(d) / 4; }},
    {0x0D, "speed", "Tempo (OBD)", "km/h", 0, true, [](const QByteArray &d) { return A(d); }},
    {0x04, "load", "Motorlast", "%", 0, true, [](const QByteArray &d) { return A(d) * 100 / 255; }},
    {0x11, "throttle", "Drosselklappe", "%", 0, true, [](const QByteArray &d) { return A(d) * 100 / 255; }},
    {0x49, "pedal", "Gaspedal", "%", 0, true, [](const QByteArray &d) { return A(d) * 100 / 255; }},
    {0x10, "maf", "Luftmasse", "g/s", 1, true, [](const QByteArray &d) { return AB(d) / 100; }},
    {0x5E, "fuelRate", "Verbrauch jetzt", "l/h", 1, true, [](const QByteArray &d) { return AB(d) / 20; }},
    {0x62, "torquePct", "Drehmoment", "%", 0, true, [](const QByteArray &d) { return A(d) - 125; }},
    {0x05, "coolant", "Kühlmittel", "°C", 0, false, [](const QByteArray &d) { return A(d) - 40; }},
    {0x5C, "oil", "Öltemperatur", "°C", 0, false, [](const QByteArray &d) { return A(d) - 40; }},
    {0x0F, "intake", "Ansaugluft", "°C", 0, false, [](const QByteArray &d) { return A(d) - 40; }},
    {0x46, "ambient", "Außentemperatur (OBD)", "°C", 0, false, [](const QByteArray &d) { return A(d) - 40; }},
    {0x0B, "map", "Ladedruck absolut", "kPa", 0, false, [](const QByteArray &d) { return A(d); }},
    {0x33, "baro", "Luftdruck", "kPa", 0, false, [](const QByteArray &d) { return A(d); }},
    {0x2F, "fuelLevel", "Tank (OBD)", "%", 0, false, [](const QByteArray &d) { return A(d) * 100 / 255; }},
    {0x42, "voltage", "Bordspannung", "V", 1, false, [](const QByteArray &d) { return AB(d) / 1000; }},
    {0x1F, "runtime", "Motor läuft seit", "s", 0, false, [](const QByteArray &d) { return AB(d); }},
    {0x31, "kmSinceClear", "km seit Fehlerspeicher leer", "km", 0, false, [](const QByteArray &d) { return AB(d); }},
    {0x21, "kmWithMil", "km mit Motorkontrollleuchte", "km", 0, false, [](const QByteArray &d) { return AB(d); }},
    {0x63, "torqueRef", "Bezugs-Drehmoment", "Nm", 0, false, [](const QByteArray &d) { return AB(d); }},
    {0xA6, "odometer", "Kilometerstand (OBD)", "km", 0, false, [](const QByteArray &d) {
         return d.size() > 3 ? (quint32(quint8(d[0])) << 24 | quint32(quint8(d[1])) << 16 | quint32(quint8(d[2])) << 8 | quint8(d[3])) / 10.0 : 0; }},
    {0x01, "milStatus", "Motorkontrollleuchte", "", 0, false, [](const QByteArray &d) { return A(d); }},
};

const Pid *pidInfo(int pid)
{
    for (const Pid &p : kPids)
        if (p.pid == pid) return &p;
    return nullptr;
}

QString hex2(int v) { return QStringLiteral("%1").arg(v, 2, 16, QLatin1Char('0')).toUpper(); }

bool isError(const QString &l)
{
    static const char *const errs[] = {"NODATA", "UNABLETOCONNECT", "CANERROR", "BUSERROR", "BUSINIT:ERROR", "STOPPED",
                                       "ERROR", "?", "FBERROR", "DATAERROR", "BUFFERFULL", "LVRESET"};
    for (const char *e : errs)
        if (l.startsWith(QLatin1String(e))) return true;
    return false;
}

} // namespace

Obd::Obd(QObject *parent) : QObject(parent)
{
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this]() {
        if (m_state == Connecting) { disconnectNow(QStringLiteral("Adapter antwortet nicht")); return; }
        const QString cmd = m_pending;
        m_pending.clear();
        m_buf.clear();
        if (++m_noData >= 3) { disconnectNow(QStringLiteral("keine Antwort mehr")); return; }
        onAnswer(cmd, QStringList() << QStringLiteral("TIMEOUT"));
    });
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &Obd::connectNow);
    m_pace.setSingleShot(true);
    connect(&m_pace, &QTimer::timeout, this, &Obd::next);
}

Obd::~Obd() { stop(); }

void Obd::start(Mode mode, const QString &target)
{
    stop();
    m_mode = mode;
    m_target = target.trimmed();
    if (m_mode == Off || m_target.isEmpty()) { setStatus(QStringLiteral("aus")); return; }
    connectNow();
}

void Obd::stop()
{
    m_mode = Off;
    m_retry.stop();
    disconnectNow(QString());
    setStatus(QStringLiteral("aus"));
}

void Obd::setStatus(const QString &s)
{
    if (s == m_status) return;
    m_status = s;
    emit statusChanged();
}

void Obd::connectNow()
{
    if (m_mode == Off) return;
    m_buf.clear();
    m_pending.clear();
    m_noData = 0;
    m_state = Connecting;
    setStatus(QStringLiteral("verbinde …"));
    m_timeout.start(10000);
    if (m_mode == Wlan) {
        const int colon = m_target.lastIndexOf(QLatin1Char(':'));
        const QString host = colon > 0 ? m_target.left(colon) : m_target;
        const quint16 port = colon > 0 ? quint16(m_target.mid(colon + 1).toUInt()) : 35000;
        QTcpSocket *s = new QTcpSocket(this);
        m_tcp = s;
        connect(s, &QTcpSocket::connected, this, [this]() {
            m_timeout.stop();
            emit log(QStringLiteral("OBD: mit WLAN-Adapter verbunden"));
            m_state = Init;
            m_initCmds = QStringList() << QStringLiteral("ATZ") << QStringLiteral("ATE0") << QStringLiteral("ATL0")
                                       << QStringLiteral("ATS0") << QStringLiteral("ATH0") << QStringLiteral("ATAT1")
                                       << QStringLiteral("ATSP0");
            next();
        });
        connect(s, &QTcpSocket::readyRead, this, [this, s]() { onData(s->readAll()); });
        connect(s, &QTcpSocket::disconnected, this, [this]() { disconnectNow(QStringLiteral("Adapter getrennt")); });
        connect(s, static_cast<void (QAbstractSocket::*)(QAbstractSocket::SocketError)>(&QAbstractSocket::error), this,
                [this](QAbstractSocket::SocketError) { disconnectNow(QStringLiteral("WLAN-Adapter nicht erreichbar")); });
        s->connectToHost(host, port);
        return;
    }
    // Bluetooth RFCOMM
    const QStringList p = m_target.split(QLatin1Char(':'));
    if (p.size() < 6) { disconnectNow(QStringLiteral("Bluetooth-Adresse ungültig")); return; }
    SockaddrRc addr;
    std::memset(&addr, 0, sizeof addr);
    addr.family = kAfBluetooth;
    for (int i = 0; i < 6; ++i) addr.bdaddr[5 - i] = quint8(p[i].toUInt(nullptr, 16));
    addr.channel = quint8(p.size() > 6 ? qBound(1u, p[6].toUInt(), 30u) : 1);
    m_fd = ::socket(kAfBluetooth, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, kBtProtoRfcomm);
    if (m_fd < 0) { disconnectNow(QStringLiteral("kein Bluetooth (%1)").arg(QString::fromLocal8Bit(std::strerror(errno)))); return; }
    if (::connect(m_fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) < 0 && errno != EINPROGRESS) {
        disconnectNow(QStringLiteral("Bluetooth-Adapter nicht erreichbar (%1)").arg(QString::fromLocal8Bit(std::strerror(errno))));
        return;
    }
    m_writeN = new QSocketNotifier(m_fd, QSocketNotifier::Write, this);
    connect(m_writeN, &QSocketNotifier::activated, this, [this]() {
        int err = 0;
        socklen_t len = sizeof err;
        ::getsockopt(m_fd, SOL_SOCKET, SO_ERROR, &err, &len);
        m_writeN->deleteLater();
        m_writeN = nullptr;
        if (err) { disconnectNow(QStringLiteral("Bluetooth-Adapter nicht erreichbar (%1)").arg(QString::fromLocal8Bit(std::strerror(err)))); return; }
        m_timeout.stop();
        emit log(QStringLiteral("OBD: mit Bluetooth-Adapter verbunden"));
        m_readN = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
        connect(m_readN, &QSocketNotifier::activated, this, &Obd::readFd);
        m_state = Init;
        m_initCmds = QStringList() << QStringLiteral("ATZ") << QStringLiteral("ATE0") << QStringLiteral("ATL0")
                                   << QStringLiteral("ATS0") << QStringLiteral("ATH0") << QStringLiteral("ATAT1")
                                   << QStringLiteral("ATSP0");
        next();
    });
}

void Obd::readFd()
{
    char b[512];
    const ssize_t n = ::read(m_fd, b, sizeof b);
    if (n > 0) { onData(QByteArray(b, int(n))); return; }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    disconnectNow(QStringLiteral("Adapter getrennt"));
}

void Obd::disconnectNow(const QString &why)
{
    const bool was = m_state != Idle;
    m_timeout.stop();
    m_pace.stop();
    if (m_tcp) {
        QTcpSocket *s = m_tcp;
        m_tcp = nullptr;
        s->disconnect(this);
        s->abort();
        s->deleteLater();
    }
    // may run inside the notifier's own signal: never delete it right away
    for (QSocketNotifier *n : {m_readN, m_writeN})
        if (n) { n->setEnabled(false); n->disconnect(this); n->deleteLater(); }
    m_readN = m_writeN = nullptr;
    if (m_fd >= 0) { ::close(m_fd); m_fd = -1; }
    m_state = Idle;
    m_pending.clear();
    m_buf.clear();
    m_loggedPolling = false;
    if (!m_values.isEmpty()) { m_values.clear(); emit changed(); }
    if (!why.isEmpty() && was) {
        emit log(QStringLiteral("OBD: %1, neuer Versuch in 30 s").arg(why));
        setStatus(why);
    }
    if (m_mode != Off && !why.isEmpty()) m_retry.start(30000);
}

bool Obd::writeRaw(const QByteArray &b)
{
    if (m_tcp) return m_tcp->write(b) == b.size();
    if (m_fd >= 0) return ::write(m_fd, b.constData(), size_t(b.size())) == b.size();
    return false;
}

void Obd::send(const QString &cmd)
{
    m_pending = cmd;
    m_buf.clear();
    // the first real request searches the protocol: that can take long
    m_timeout.start(cmd == QLatin1String("0100") ? 15000 : cmd == QLatin1String("ATZ") ? 5000 : 4000);
    if (!writeRaw(cmd.toLatin1() + '\r')) disconnectNow(QStringLiteral("Senden fehlgeschlagen"));
}

void Obd::onData(const QByteArray &data)
{
    m_buf += data;
    if (m_buf.size() > 8192) m_buf = m_buf.right(4096);
    const int prompt = m_buf.indexOf('>');
    if (prompt < 0 || m_pending.isEmpty()) return;
    const QString text = QString::fromLatin1(m_buf.left(prompt));
    m_buf = m_buf.mid(prompt + 1);
    // a prompt left over from before the reset: wait for the banner (it keeps us in step)
    if (m_pending == QLatin1String("ATZ") && !text.contains(QLatin1String("ELM"), Qt::CaseInsensitive)) return;
    m_timeout.stop();
    const QString cmd = m_pending;
    m_pending.clear();
    QStringList lines;
    const QString echo = QString(cmd).remove(QLatin1Char(' '));
    for (QString l : text.split(QRegExp(QStringLiteral("[\\r\\n]+")), QString::SkipEmptyParts)) {
        l = l.remove(QLatin1Char(' ')).remove(QLatin1Char('\t')).toUpper();
        if (l.isEmpty() || l == echo || l.startsWith(QLatin1String("SEARCHING")) || l == QLatin1String("BUSINIT:...")
            || l == QLatin1String("BUSINIT:") || l == QLatin1String("OK")) continue;
        lines << l;
    }
    onAnswer(cmd, lines);
}

void Obd::onAnswer(const QString &cmd, const QStringList &lines)
{
    const bool err = lines.isEmpty() ? false : isError(lines.first()) || lines.first() == QLatin1String("TIMEOUT");
    if (!err && cmd != QLatin1String("TIMEOUT")) m_noData = 0;
    if (m_state == Init) {
        if (cmd == QLatin1String("ATZ") && !lines.isEmpty() && lines.first().startsWith(QLatin1String("ELM")))
            emit log(QStringLiteral("OBD: Adapter %1").arg(lines.first().left(20)));
        if (cmd == QLatin1String("0100")) {
            if (err || lines.isEmpty()) {
                emit log(QStringLiteral("OBD: Auto antwortet nicht (%1) – Zündung an?").arg(lines.value(0).left(20)));
                disconnectNow(QStringLiteral("Auto antwortet nicht – Zündung an?"));
                return;
            }
            m_state = Probe;
            m_supported.clear();
            m_probeBase = 0;
            onAnswer(QStringLiteral("probe"), lines); // read the bitmask below
            return;
        }
        next();
        return;
    }
    if (m_state == Probe) {
        // "4100BE3FA813": PIDs base+1 .. base+32, the last bit says the next block exists
        quint32 mask = 0;
        const QString head = QStringLiteral("41") + hex2(m_probeBase);
        for (const QString &l : lines) // several ECUs: take all of them
            if (l.startsWith(head) && l.size() >= 12) mask |= l.mid(4, 8).toUInt(nullptr, 16);
        for (int i = 0; i < 32; ++i)
            if (mask & (0x80000000u >> i)) {
                const int pid = m_probeBase + i + 1;
                if (pid % 0x20 && !m_supported.contains(pid)) m_supported.append(pid);
            }
        if ((mask & 1) && m_probeBase < 0xA0) {
            m_probeBase += 0x20;
            send(QStringLiteral("01") + hex2(m_probeBase));
            return;
        }
        int known = 0;
        for (int p : m_supported) known += pidInfo(p) ? 1 : 0;
        emit log(QStringLiteral("OBD: Auto liefert %1 Messwerte, davon %2 bekannt").arg(m_supported.size()).arg(known));
        m_state = Polling;
        m_cycle = m_pos = 0;
        m_dtcAge.invalidate();
        m_dtcs.clear();
        setStatus(QStringLiteral("aktiv, %1 Werte").arg(known));
        send(QStringLiteral("ATDPN"));
        return;
    }
    if (m_state != Polling) return;
    if (cmd == QLatin1String("ATDPN")) {
        const QString p = lines.value(0).remove(QLatin1Char('A'));
        m_can = p.size() == 1 && p[0] >= QLatin1Char('6') && p[0] <= QLatin1Char('9');
        emit log(QStringLiteral("OBD: Protokoll %1 (%2)").arg(p, m_can ? QStringLiteral("CAN") : QStringLiteral("kein CAN")));
        send(QStringLiteral("03"));
        return;
    }
    if (cmd == QLatin1String("03")) {
        // CAN: "43" count, then 2 bytes per code; multi-frame lines start with "0:", "1:"
        // older buses: "43" + 3 codes per line, 0000 = empty
        QString all;
        for (QString l : lines) {
            if (isError(l)) continue;
            if (l.size() > 2 && l[1] == QLatin1Char(':')) l = l.mid(2);
            else if (m_can && l.size() == 3) continue; // byte count of a multi-frame answer
            all += l;
        }
        QStringList codes;
        int at = all.indexOf(QLatin1String("43"));
        while (at >= 0) {
            int i = at + 2 + (m_can ? 2 : 0);
            const int end = m_can ? qMin(all.size(), i + 4 * all.mid(at + 2, 2).toInt(nullptr, 16)) : qMin(all.size(), i + 12);
            for (; i + 4 <= end; i += 4) {
                const int v = all.mid(i, 4).toInt(nullptr, 16);
                if (!v) continue;
                static const char kind[] = {'P', 'C', 'B', 'U'};
                const QString c = QLatin1Char(kind[v >> 14]) + QString::number((v >> 12) & 3)
                                  + QStringLiteral("%1").arg(v & 0xFFF, 3, 16, QLatin1Char('0')).toUpper();
                if (!codes.contains(c)) codes << c;
            }
            at = all.indexOf(QLatin1String("43"), qMax(end, at + 2));
        }
        if (codes != m_dtcs || !m_dtcAge.isValid())
            emit log(codes.isEmpty() ? QStringLiteral("OBD: keine Fehlercodes gespeichert")
                                     : QStringLiteral("OBD: %1 Fehlercode(s): %2").arg(codes.size()).arg(codes.join(QStringLiteral(", "))));
        m_dtcs = codes;
        m_dtcAge.start();
        m_pace.start(50);
        return;
    }
    if (cmd.startsWith(QLatin1String("01")) && cmd.size() == 4) {
        const int pid = cmd.mid(2).toInt(nullptr, 16);
        const QString head = QStringLiteral("41") + cmd.mid(2);
        for (const QString &l : lines) {
            if (!l.startsWith(head)) continue;
            const Pid *p = pidInfo(pid);
            if (!p) break;
            const QByteArray d = QByteArray::fromHex(l.mid(4).toLatin1());
            const double v = p->calc(d);
            const QString key = QLatin1String(p->key);
            if (m_values.value(key).toDouble() != v || !m_values.contains(key)) {
                m_values.insert(key, v);
                emit changed();
            }
            break;
        }
        if (!m_loggedPolling && !m_values.isEmpty()) {
            m_loggedPolling = true;
            emit log(QStringLiteral("OBD: Messwerte kommen"));
        }
    }
    m_pace.start(50);
}

void Obd::next()
{
    if (m_state == Init) {
        if (!m_initCmds.isEmpty()) { send(m_initCmds.takeFirst()); return; }
        send(QStringLiteral("0100"));
        return;
    }
    if (m_state != Polling || !m_pending.isEmpty()) return;
    // fault codes again every 10 minutes
    if (m_dtcAge.isValid() && m_dtcAge.elapsed() > 600000) { send(QStringLiteral("03")); return; }
    // one round: all fast PIDs, then one slow PID
    QVector<int> fast, slow;
    for (const Pid &p : kPids)
        if (m_supported.contains(p.pid)) (p.fast ? fast : slow).append(p.pid);
    if (fast.isEmpty() && slow.isEmpty()) { m_pace.start(5000); return; }
    int pid;
    if (m_pos < fast.size()) {
        pid = fast[m_pos++];
    } else {
        m_pos = 0;
        if (slow.isEmpty()) { pid = fast.value(0); m_pos = 1; }
        else pid = slow[m_cycle++ % slow.size()];
    }
    send(QStringLiteral("01") + hex2(pid));
}

QVariantList Obd::rows() const
{
    QVariantList out;
    const QLocale de(QLocale::German);
    for (const Pid &p : kPids) {
        if (!m_values.contains(QLatin1String(p.key))) continue;
        const double v = m_values.value(QLatin1String(p.key)).toDouble();
        QString text;
        if (p.pid == 0x01) text = (int(v) & 0x80) ? QStringLiteral("an") : QStringLiteral("aus");
        else if (p.pid == 0x1F) text = QStringLiteral("%1:%2 min").arg(int(v) / 60).arg(int(v) % 60, 2, 10, QLatin1Char('0'));
        else text = de.toString(v, 'f', p.decimals) + (*p.unit ? QStringLiteral(" ") + QString::fromUtf8(p.unit) : QString());
        QVariantMap m;
        m.insert(QStringLiteral("key"), QStringLiteral("OBD ") + QString::fromUtf8(p.name));
        m.insert(QStringLiteral("value"), text);
        out.append(m);
    }
    if (m_dtcAge.isValid()) {
        QVariantMap m;
        m.insert(QStringLiteral("key"), QStringLiteral("OBD Fehlercodes"));
        m.insert(QStringLiteral("value"), m_dtcs.isEmpty() ? QStringLiteral("keine") : m_dtcs.join(QStringLiteral(", ")));
        out.append(m);
    }
    return out;
}
