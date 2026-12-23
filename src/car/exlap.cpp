#include <algorithm>
#include "exlap.h"

#include "../aap/session.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>
#include <cmath>
#include <random>

namespace {
// The logins MIB2 head units accept (public: aa-proxy-rs / exlap crate). Each
// one sees a different set of addresses; index 2 the most.
const char *const kUsers[4] = {"Test_TB-105000", "RSE_L-CA2000", "RSE_3-DE1400", "ML_74-125000"};
const char *const kPass[4] = {
    "s4T2K6BAv0a7LQvrv3vdaUl17xEl2WJOpTmAThpRZe0==",
    "T53Facvq51jO8vQJrBNx3MqLWmPcHf/hkow7yLu7SuA==",
    "KozPo8iE0j72pkbWXKcP0QihpxgML3Opp8fNJZ0wN24==",
    "Fo7arEpPhAgMMznzxRlV8B7eeZgNDIYQcy0Gr7Ad1Fg==",
};
const int kOrder[4] = {2, 1, 3, 0};
const int kIvalMs = 3000; // never "every change": that floods the channel

int g_reqId = 99; // request ids for all sessions (answers are told apart by id)

QString attr(const QString &xml, const QString &tag, const QString &name)
{
    const int t = xml.indexOf(QLatin1Char('<') + tag);
    if (t < 0) return QString();
    const int end = xml.indexOf(QLatin1Char('>'), t);
    const QString el = xml.mid(t, end < 0 ? -1 : end - t);
    const QRegularExpression re(QStringLiteral("\\b%1=\"([^\"]*)\"").arg(name));
    const QRegularExpressionMatch m = re.match(el);
    return m.hasMatch() ? m.captured(1) : QString();
}

QString rootTag(const QString &xml)
{
    const QRegularExpression re(QStringLiteral("<([A-Za-z_][A-Za-z0-9_]*)"));
    const QRegularExpressionMatch m = re.match(xml);
    return m.hasMatch() ? m.captured(1) : QString();
}

QString innerOf(const QString &xml)
{
    const int open = xml.indexOf(QLatin1String("<ExlapStatement"));
    if (open < 0) return xml;
    const int gt = xml.indexOf(QLatin1Char('>'), open);
    const int close = xml.lastIndexOf(QLatin1String("</ExlapStatement>"));
    if (gt < 0) return xml;
    return xml.mid(gt + 1, close > gt ? close - gt - 1 : -1);
}

QString esc(const QString &s)
{
    QString o = s;
    o.replace(QLatin1Char('&'), QLatin1String("&amp;")).replace(QLatin1Char('"'), QLatin1String("&quot;"))
        .replace(QLatin1Char('<'), QLatin1String("&lt;"));
    return o;
}
} // namespace

Exlap::Exlap(QObject *parent) : QObject(parent)
{
    m_callTimer.setSingleShot(true);
    connect(&m_callTimer, &QTimer::timeout, this, &Exlap::pumpCalls);
    m_subTimer.setInterval(250);
    connect(&m_subTimer, &QTimer::timeout, this, &Exlap::pumpSubs);
    // What the car obeyed last time goes first. A Touran says "ok" to 1 and 2 and stays where it is.
    m_tuneGood = QSettings().value(QStringLiteral("carradio/tuneVariant"), 3).toInt();
    m_tuneWaitTimer.setSingleShot(true);
    connect(&m_tuneWaitTimer, &QTimer::timeout, this, &Exlap::tuneWaited);
    m_tuneCheckTimer.setSingleShot(true);
    connect(&m_tuneCheckTimer, &QTimer::timeout, this, [this] {
        emit log(QStringLiteral("ExLAP: Auto nahm die Senderwahl an, der Tuner blieb aber auf %1 MHz")
                     .arg(m_tunerHz / 1e6, 0, 'f', 1));
        tuneNext();
    });
    m_probe.setSingleShot(true);
    connect(&m_probe, &QTimer::timeout, this, [this]() {
        if (m_framing >= 0 || !m_session || !m_session->vendorOpen()) return;
        // The car sent no beacon: try plain XML, then with a message id
        ++m_probeStep;
        if (m_probeStep > 2) {
            // the car's data service can start late (car just started, MIB still booting):
            // keep asking every 20 s, both formats in turn, for about 10 minutes
            if (m_probeStep == 3) {
                setStatus(QStringLiteral("keine Antwort vom Auto"));
                emit log(QStringLiteral("ExLAP: das Auto antwortet nicht (beide Formate versucht), frage alle 20 s weiter"));
            }
            if (m_probeStep > 32) {
                emit log(QStringLiteral("ExLAP: gebe auf, das Auto antwortet nicht"));
                return;
            }
            resetSessions();
            startNext();
            m_probe.start(20000);
            return;
        }
        emit log(QStringLiteral("ExLAP: kein Signal vom Auto, versuche %1")
                     .arg(m_probeStep == 1 ? QStringLiteral("reines XML") : QStringLiteral("XML mit Nachrichtennummer")));
        resetSessions();
        startNext();
        m_probe.start(8000);
    });
}

QString Exlap::digest(const QString &user, const QString &pass, const QString &nonce, const QString &cnonce)
{
    const QString in = user.left(44) + QLatin1Char(':') + pass.left(44) + QLatin1Char(':') + nonce.left(44)
                       + QLatin1Char(':') + cnonce.left(44);
    return QString::fromLatin1(QCryptographicHash::hash(in.toUtf8(), QCryptographicHash::Sha256).toBase64());
}

void Exlap::attach(aap::Session *session)
{
    detach();
    m_session = session;
    if (!session) return;
    m_framing = -1;
    m_badFrames = 0;
    m_probeStep = 0;
    m_ready = 0;
    m_subscribed.clear();
    m_asked.clear();
    m_lastRaw.clear();
    m_seenUrls.clear();
    m_functions.clear();
    m_calls.clear();
    m_nightDesign = -1;
    m_callQueue.clear();
    m_callParams.clear();
    m_tuneTries.clear();
    m_tuneWaitingSet = false;
    m_tuneWaitTimer.stop();
    m_tuneCheckTimer.stop();
    m_tuneTarget = 0;
    m_tunerHz = 0;
    m_tuneCurUrl.clear();
    m_tuneCurParams.clear();
    m_inParams.clear();
    m_subQueue.clear();
    m_subPending.clear();
    m_subSentAt.clear();
    m_subTimer.stop();
    m_subOk = m_subFail = m_subLost = 0;
    m_subLogged = 0;
    if (!m_radio.station.isEmpty() || !m_radio.title.isEmpty() || !m_radio.extra.isEmpty()) {
        m_radio = CarRadio();
        emit radioChanged();
    }
    m_partial.clear();
    m_closedCount = 0;
    m_drive = DriveStats();
    m_connLogged = m_stepLogged = m_initLogged = m_capsLogged = m_oddLogged = false;
    resetSessions();
    setStatus(QStringLiteral("wartet auf den Kanal"));
    connect(session, &aap::Session::vendorOpened, this, &Exlap::onOpened);
    connect(session, &aap::Session::vendorData, this, &Exlap::onData);
}

void Exlap::detach()
{
    if (m_session) disconnect(m_session, nullptr, this, nullptr);
    m_session = nullptr;
    m_probe.stop();
    if (m_file.isOpen()) m_file.close();
    m_ready = 0;
}

void Exlap::setStatus(const QString &s)
{
    if (s == m_status) return;
    m_status = s;
    emit changed();
}

void Exlap::openDump()
{
    if (m_file.isOpen()) return;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SailAuto/Fahrzeugdaten");
    QDir().mkpath(dir);
    // keep the newest 20 recordings
    QDir d(dir);
    const QStringList old = d.entryList({QStringLiteral("exlap-*.log")}, QDir::Files, QDir::Name);
    for (int i = 0; i + 19 < old.size(); ++i) d.remove(old[i]);
    m_file.setFileName(dir + QStringLiteral("/exlap-%1.log").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))));
    if (m_file.open(QIODevice::WriteOnly | QIODevice::Text))
        emit log(QStringLiteral("ExLAP: zeichne Fahrzeugdaten auf in %1").arg(m_file.fileName()));
}

void Exlap::dump(const QString &dir, const QString &text)
{
    openDump();
    if (!m_file.isOpen()) return;
    QTextStream ts(&m_file);
    ts.setCodec("UTF-8");
    ts << QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz")) << ' ' << dir << ' ' << text << '\n';
    ts.flush();
}

void Exlap::onOpened(const QString &name)
{
    emit log(QStringLiteral("ExLAP: Kanal \"%1\" offen, warte auf das Auto").arg(name));
    setStatus(QStringLiteral("Kanal offen"));
    openDump();
    dump(QStringLiteral("--"), QStringLiteral("Kanal offen: ") + name);
    // The car normally sends <ExlapBeacon/> every few seconds; if not, probe.
    m_probe.start(8000);
}

void Exlap::onData(const QByteArray &msg)
{
    QByteArray body = msg;
    if (!msg.isEmpty() && msg.at(0) == '<') {
        if (m_framing != 0) { m_framing = 0; emit log(QStringLiteral("ExLAP: Auto sendet reines XML")); }
    } else if (msg.size() > 2 && msg.at(2) == '<') {
        if (m_framing != 1) {
            m_framing = 1;
            m_frameId = quint16((quint8(msg.at(0)) << 8) | quint8(msg.at(1)));
            emit log(QStringLiteral("ExLAP: Auto sendet XML mit Nachrichtennummer 0x%1").arg(m_frameId, 4, 16, QLatin1Char('0')));
        }
        body = msg.mid(2);
    } else if (!m_partial.isEmpty()) {
        // continuation of a long message
    } else {
        if (++m_badFrames <= 5) {
            emit log(QStringLiteral("ExLAP: unbekanntes Format (%1 B): %2").arg(msg.size()).arg(QString::fromLatin1(msg.left(24).toHex())));
            dump(QStringLiteral("<?"), QString::fromLatin1(msg.toHex()));
        }
        return;
    }
    m_probe.stop();
    QString xml = m_partial + QString::fromUtf8(body);
    // incomplete element (split message): wait for the rest, at most 256 KB
    const QString root = rootTag(xml);
    if (!root.isEmpty() && !xml.trimmed().endsWith(QLatin1String("/>"))
        && !xml.contains(QStringLiteral("</") + root + QLatin1Char('>')) && xml.size() < 262144) {
        m_partial = xml;
        return;
    }
    m_partial.clear();
    handleXml(xml.trimmed());
}

void Exlap::sendXml(const QString &xml)
{
    if (!m_session) return;
    dump(QStringLiteral(">>"), xml);
    // until the car showed its format: the one being probed (1 = plain first)
    const bool prefixed = m_framing == 1 || (m_framing < 0 && m_probeStep >= 2 && m_probeStep % 2 == 0);
    m_session->sendVendor(xml.toUtf8(), prefixed, m_frameId);
}

int Exlap::request(int idx, const QString &body)
{
    if (++g_reqId > 999999998) g_reqId = 1;
    const int id = g_reqId;
    sendXml(QStringLiteral("<ExlapStatement session_id=\"%1\"><Req id=\"%2\">%3</Req></ExlapStatement>")
                .arg(m_sess[idx].sid).arg(id).arg(body));
    return id;
}

void Exlap::resetSessions()
{
    m_sess.clear();
    // new logins = new session ids: everything has to be subscribed again
    m_subscribed.clear();
    m_subQueue.clear();
    m_subPending.clear();
    m_subSentAt.clear();
    m_subTimer.stop();
    m_subOk = m_subFail = m_subLost = 0;
    m_subLogged = 0;
    for (int c : kOrder) {
        Sess s;
        s.cred = c;
        m_sess.append(s);
    }
    m_ready = 0;
}

void Exlap::startNext()
{
    for (const Sess &s : m_sess)
        if (s.st == WaitConn) return; // one connection request at a time
    for (Sess &s : m_sess) {
        if (s.st != Pending) continue;
        QByteArray rnd(16, 0);
        std::random_device rd;
        for (char &c : rnd) c = char(rd() & 0xff);
        s.sid = QString::fromLatin1(rnd.toHex());
        s.st = WaitConn;
        sendXml(QStringLiteral("<ExlapConnectionRequest session_id=\"%1\"/>").arg(s.sid));
        return;
    }
}

void Exlap::handleXml(const QString &xml)
{
    if (!xml.contains(QLatin1String("<Dat "))) dump(QStringLiteral("<<"), xml); // data: only changes (handleDat)
    const QString root = rootTag(xml);
    if (root == QLatin1String("ExlapBeacon")) {
        startNext();
    } else if (root == QLatin1String("ExlapConnectionClosed")) {
        if (++m_closedCount <= 3 || m_closedCount % 20 == 0)
            emit log(QStringLiteral("ExLAP: Auto hat die Verbindung geschlossen (%1×), neu").arg(m_closedCount));
        resetSessions();
        startNext();
    } else if (root == QLatin1String("ExlapConnectionReturn")) {
        for (int i = 0; i < m_sess.size(); ++i) {
            if (m_sess[i].st != WaitConn) continue;
            if (attr(xml, QStringLiteral("ExlapConnectionReturn"), QStringLiteral("connected")) == QLatin1String("true")) {
                m_sess[i].st = WaitInit;
                setStatus(QStringLiteral("verbunden, melde an"));
                if (!m_connLogged) {
                    m_connLogged = true;
                    emit log(QStringLiteral("ExLAP: Auto nimmt die Verbindung an, melde mich an"));
                }
            } else {
                m_sess[i].st = Pending; // server not ready yet: next beacon
            }
            break;
        }
    } else if (root == QLatin1String("ExlapStatement")) {
        const QString sid = attr(xml, QStringLiteral("ExlapStatement"), QStringLiteral("session_id"));
        const QString inner = innerOf(xml);
        for (int i = 0; i < m_sess.size(); ++i)
            if (!sid.isEmpty() && m_sess[i].sid == sid) { feed(i, inner); return; }
        if (inner.contains(QLatin1String("<Dat "))) handleDat(inner); // another client's data: still useful
    } else if (root == QLatin1String("Status")) {
        // Without a session id (the car sends Init and Alive like this, too)
        if (xml.contains(QLatin1String("Alive"))) {
            for (int i = 0; i < m_sess.size(); ++i)
                if (m_sess[i].st >= Caps && m_sess[i].st <= Ready) request(i, QStringLiteral("<Alive/>"));
        } else if (xml.contains(QLatin1String("Bye"))) {
            emit log(QStringLiteral("ExLAP: Auto beendet alle Sitzungen"));
            resetSessions();
            startNext();
        } else if (xml.contains(QLatin1String("Init"))) {
            // the session waiting for Init; if the car was faster than its
            // ConnectionReturn: the one still waiting for that
            int pick = -1;
            for (int i = 0; i < m_sess.size() && pick < 0; ++i) if (m_sess[i].st == WaitInit) pick = i;
            for (int i = 0; i < m_sess.size() && pick < 0; ++i) if (m_sess[i].st == WaitConn) pick = i;
            if (pick >= 0) feed(pick, xml);
            else if (!m_oddLogged) { m_oddLogged = true; emit log(QStringLiteral("ExLAP: Init ohne wartende Sitzung")); }
        }
    } else if (root == QLatin1String("Dat")) {
        handleDat(xml);
    }
}

void Exlap::feed(int idx, const QString &innerRaw)
{
    Sess &s = m_sess[idx];
    const QString user = QString::fromLatin1(kUsers[s.cred]);
    QString inner = innerRaw.trimmed();
    if (inner.startsWith(QLatin1String("<?xml"))) inner = inner.mid(inner.indexOf(QLatin1String("?>")) + 2).trimmed();
    if (inner.startsWith(QLatin1String("<Status"))) {
        if (inner.contains(QLatin1String("Alive"))) { request(idx, QStringLiteral("<Alive/>")); return; }
        if (inner.contains(QLatin1String("Bye"))) { s.st = Failed; return; }
        if (inner.contains(QLatin1String("Init")) && (s.st == WaitInit || s.st == WaitConn)) {
            request(idx, QStringLiteral("<Protocol version=\"1\" returnCapabilities=\"true\"/>"));
            s.st = Caps;
            if (!m_initLogged) {
                m_initLogged = true;
                emit log(QStringLiteral("ExLAP: Auto ist bereit (Init), frage das Protokoll ab"));
            }
        }
        return;
    }
    if (!m_subPending.isEmpty() && inner.contains(QLatin1String("<Rsp"))) { // answer to a subscribe
        const int id = attr(inner, QStringLiteral("Rsp"), QStringLiteral("id")).toInt();
        if (m_subPending.contains(id)) {
            const SubReq r = m_subPending.take(id);
            m_subSentAt.remove(id);
            const QString st = attr(inner, QStringLiteral("Rsp"), QStringLiteral("status"));
            if (st.isEmpty() || st == QLatin1String("ok")) ++m_subOk;
            else if (st.contains(QLatin1String("fast")) || attr(inner, QStringLiteral("Rsp"), QStringLiteral("msg")).contains(QLatin1String("too_fast"))) {
                if (r.tries < 3) m_subQueue.append(r); else ++m_subLost;
            } else {
                ++m_subFail;
                dump(QStringLiteral("--"), QStringLiteral("Abo %1 abgelehnt: %2").arg(r.url, st));
            }
            pumpSubs();
            return;
        }
    }
    if (!m_calls.isEmpty() && inner.contains(QLatin1String("<Rsp"))) { // answer to one of our commands
        const int id = attr(inner, QStringLiteral("Rsp"), QStringLiteral("id")).toInt();
        if (m_calls.contains(id)) {
            const QString url = m_calls.take(id);
            const QString st = attr(inner, QStringLiteral("Rsp"), QStringLiteral("status"));
            const QString msg = attr(inner, QStringLiteral("Rsp"), QStringLiteral("msg"));
            emit log(st.isEmpty() || st == QLatin1String("ok")
                         ? QStringLiteral("ExLAP: Befehl %1 angenommen").arg(url)
                         : QStringLiteral("ExLAP: Befehl %1 abgelehnt (%2%3)").arg(url, st, msg.isEmpty() ? QString() : QStringLiteral(": ") + msg.left(80)));
            const bool ok = st.isEmpty() || st == QLatin1String("ok");
            const QPair<QString, QString> sent = m_callParams.take(id);
            const bool wasResent = m_callResent.remove(id);
            const bool again = !ok && msg.contains(QLatin1String("too_fast")) && !wasResent && !sent.first.isEmpty();
            if (again) {
                m_callQueue.prepend(qMakePair(QLatin1Char('!') + sent.first, sent.second)); // once more, a bit later
                m_callTimer.start(500);
            }
            if (url.startsWith(QLatin1String("Radio_Tune")) && !again && url == m_tuneCurUrl && sent.second == m_tuneCurParams) {
                m_tuneCurUrl.clear();
                m_tuneCurParams.clear();
                if (!ok) tuneNext();
                else if (!m_seenUrls.contains(QStringLiteral("Radio_Tuner")) || qAbs(m_tunerHz - m_tuneTarget) < 60000) tuneDone();
                else m_tuneCheckTimer.start(3000); // wait for the tuner to show it (takes up to 1 s)
            }
            if (inner.contains(QLatin1String("<Dat "))) handleDat(inner);
            return;
        }
    }
    if (inner.contains(QLatin1String("<Function "))) parseFunctions(inner);
    if (inner.contains(QLatin1String("<Dat "))) { handleDat(inner); return; }
    if (s.st == Caps && !m_capsLogged) {
        m_capsLogged = true;
        emit log(QStringLiteral("ExLAP: Protokoll-Antwort: %1").arg(inner.left(160)));
    }
    switch (s.st) {
    case Caps:
        request(idx, QStringLiteral("<Authenticate phase=\"challenge\" useHash=\"sha256\"/>"));
        s.st = Challenge;
        break;
    case Challenge: {
        const QString nonce = attr(inner, QStringLiteral("Challenge"), QStringLiteral("nonce"));
        if (!m_stepLogged) {
            m_stepLogged = true;
            emit log(QStringLiteral("ExLAP: Anmelde-Aufgabe erhalten"));
        }
        if (nonce.isEmpty()) {
            emit log(QStringLiteral("ExLAP: %1 – keine Anmelde-Aufgabe: %2").arg(user, inner.left(200)));
            s.st = Failed;
            startNext();
            return;
        }
        QByteArray rnd(16, 0);
        std::random_device rd;
        for (char &c : rnd) c = char(rd() & 0xff);
        const QString cn = QString::fromLatin1(rnd.toBase64());
        request(idx, QStringLiteral("<Authenticate phase=\"response\" user=\"%1\" cnonce=\"%2\" digest=\"%3\"/>")
                         .arg(user, cn, digest(user, QString::fromLatin1(kPass[s.cred]), nonce, cn)));
        s.st = AuthResult;
        break;
    }
    case AuthResult: {
        const QString st = attr(inner, QStringLiteral("Rsp"), QStringLiteral("status"));
        if (!st.isEmpty() && st != QLatin1String("ok")) {
            emit log(QStringLiteral("ExLAP: Anmeldung %1 abgelehnt (%2)").arg(user, st));
            s.st = Failed;
            startNext();
            return;
        }
        request(idx, QStringLiteral("<Heartbeat ival=\"10\"/>"));
        s.dirReq = request(idx, QStringLiteral("<Dir urlPattern=\"*\" fromEntry=\"1\" numOfEntries=\"999999999\"/>"));
        s.st = Directory;
        break;
    }
    case Directory: {
        if (attr(inner, QStringLiteral("Rsp"), QStringLiteral("id")).toInt() != s.dirReq) return;
        QStringList urls;
        int functions = 0;
        const QRegularExpression re(QStringLiteral("<Match\\b[^>]*>"));
        auto it = re.globalMatch(inner);
        while (it.hasNext()) {
            const QString m = it.next().captured(0);
            const QString u = attr(m, QStringLiteral("Match"), QStringLiteral("url"));
            if (u.isEmpty()) continue;
            if (attr(m, QStringLiteral("Match"), QStringLiteral("type")) == QLatin1String("function")) {
                ++functions; // commands, not data. For the car's own navigation (dashboard arrows)
                // and the radio: ask how they are called (read-only; the answer goes to the recording)
                if (!m_functions.contains(u)) m_functions.insert(u, idx);
                if ((u.startsWith(QLatin1String("Nav_")) || u.startsWith(QLatin1String("Radio_"))
                     || u.startsWith(QLatin1String("Sound_")) || u.startsWith(QLatin1String("Media_"))) && !m_asked.contains(u)) {
                    m_asked.insert(u);
                    request(idx, QStringLiteral("<Interface url=\"%1\"/>").arg(esc(u)));
                }
                continue;
            }
            urls << u;
        }
        s.urls = urls.size();
        s.st = Ready;
        ++m_ready;
        int fresh = 0;
        QList<SubReq> mine;
        for (const QString &u : urls) {
            if (m_subscribed.contains(u)) continue;
            m_subscribed.insert(u);
            ++fresh;
            // driving style needs the fast signals at 0.5 s
            // (and the eco trainer: consumption now, pedal, gears)
            const bool fast = u == QLatin1String("longitudinalAcceleration") || u == QLatin1String("lateralAcceleration")
                              || u == QLatin1String("acceleratorKickDown") || u == QLatin1String("currentConsumptionPrimary")
                              || u == QLatin1String("acceleratorPosition") || u == QLatin1String("recommendedGear")
                              || u == QLatin1String("currentGear")
                              || u == QLatin1String("Sound_Volume"); // short source switches (announcements) for the log
            const bool instant = u == QLatin1String("System_ProximityRecognition"); // a hand: at once (rare events)
            mine.append(SubReq{idx, u, instant ? 100 : fast ? 500 : kIvalMs, 0});
        }
        // what the screens need first: radio, source, day/night, speed, range
        static const char *const kFirst[] = {"Radio_FMStations", "System_activeSource", "Radio_Text", "Radio_Tuner", "Radio_TA",
                                             "Radio_StationInfo", "Radio_CurrentStation", "displayNightDesign", "System_DayNight",
                                             "Sound_Volume", "vehicleSpeed", "System_ProximityRecognition", "tankLevelPrimary",
                                             "totalRangeA", "outsideTemperature", "Nav_GeoPosition", "Nav_Heading"};
        auto rank = [](const QString &u) {
            for (int i = 0; i < int(sizeof kFirst / sizeof *kFirst); ++i)
                if (u == QLatin1String(kFirst[i])) return i;
            if (u.startsWith(QLatin1String("Radio_")) || u.startsWith(QLatin1String("System_"))) return 50;
            return 100;
        };
        std::stable_sort(mine.begin(), mine.end(), [&rank](const SubReq &a, const SubReq &b) { return rank(a.url) < rank(b.url); });
        m_subQueue.append(mine);
        if (!m_subClock.isValid()) m_subClock.start();
        if (!m_subTimer.isActive()) m_subTimer.start();
        pumpSubs();
        emit log(QStringLiteral("ExLAP: angemeldet als %1, %2 Werte (%3 neu abonniert), %4 Befehle").arg(user).arg(urls.size()).arg(fresh).arg(functions));
        if (urls.contains(QStringLiteral("Radio_Text")) || urls.contains(QStringLiteral("Radio_FMStations")))
            emit log(QStringLiteral("ExLAP: Radio bei %1: Radiotext %2, Senderliste %3, Sender direkt wählen %4").arg(user)
                         .arg(urls.contains(QStringLiteral("Radio_Text")) ? QStringLiteral("ja") : QStringLiteral("nein"))
                         .arg(urls.contains(QStringLiteral("Radio_FMStations")) ? QStringLiteral("ja") : QStringLiteral("nein"))
                         .arg(m_functions.contains(QStringLiteral("Radio_TuneStation")) ? QStringLiteral("ja") : QStringLiteral("nein")));
        dump(QStringLiteral("--"), QStringLiteral("Adressen %1: %2").arg(user, urls.join(QLatin1Char(' '))));
        setStatus(QStringLiteral("aktiv, %1 Adressen").arg(m_subscribed.size()));
        startNext();
        break;
    }
    default:
        if (s.st == Ready && !inner.contains(QLatin1String("status="))) break; // answers to Subscribe/Alive
        if (!m_oddLogged) { // something the login does not expect: show it once
            m_oddLogged = true;
            emit log(QStringLiteral("ExLAP: unerwartet (Schritt %1): %2").arg(int(s.st)).arg(inner.left(200)));
        }
        break;
    }
}

// The radio text changes between the station name ("HITRADIO OE3"), the song
// ("Artist - Title") and slogans ("Online auf oe3.ORF.at"). The car sends no
// tuner data, so the station is guessed: short, no dots or slashes, and either
// in capitals (RDS name) or the first such text / one after 90 s without the old name.
void Exlap::radioText(const QString &raw)
{
    QString t = raw;
    t.replace(QLatin1String("&apos;"), QLatin1String("'")).replace(QLatin1String("&quot;"), QLatin1String("\""))
     .replace(QLatin1String("&lt;"), QLatin1String("<")).replace(QLatin1String("&gt;"), QLatin1String(">"))
     .replace(QLatin1String("&amp;"), QLatin1String("&"));
    t = t.simplified();
    if (t.isEmpty()) return;
    const CarRadio before = m_radio;
    const int dash = t.indexOf(QLatin1String(" - "));
    if (dash > 0 && dash + 3 < t.size()) {
        m_radio.artist = t.left(dash).trimmed();
        m_radio.title = t.mid(dash + 3).trimmed();
        m_radioSongClock.start();
        radioSongChanged(before.artist, before.title);
    } else {
        m_radioRecent.append(t);
        while (m_radioRecent.size() > 12) m_radioRecent.removeFirst();
        static const QRegularExpression notName(QStringLiteral("[./:@]|www|http|\\d{3,}"), QRegularExpression::CaseInsensitiveOption);
        const bool shortName = t.size() <= 24 && t.split(QLatin1Char(' '), QString::SkipEmptyParts).size() <= 4
                               && !notName.match(t).hasMatch();
        const bool capitals = t == t.toUpper() && t != t.toLower() && t.size() <= 16;
        // the station name comes back again and again, slogans and news less so
        const bool repeats = m_radioRecent.count(t) >= 2 && m_radioRecent.count(t) > m_radioRecent.count(m_radio.station);
        const bool tuned = m_radioTuned.isValid() && m_radioTuned.elapsed() < 8000;
        // Song parts come as their own texts too ("beyonce", "texas hold 'em"): a name has capitals,
        // and it is in the car's station list, all capitals, or keeps coming back
        const bool hasUpper = t != t.toLower();
        const int fm = shortName ? fmMatch(t) : -1;
        if (t == m_radio.station) {
            m_radioStationSeen.start();
            if (m_radio.freq == 0 && fm >= 0) m_radio.freq = m_fm[fm].freq;
        } else if (fm >= 0 && m_radio.freq == m_fm[fm].freq) { // same station, other wording
            if (m_radio.station == m_fm[fm].name) m_radio.station = t; // list name (own tuning) -> the radio's own name
            m_radioStationSeen.start();
        } else if (shortName && hasUpper && (fm >= 0 || (m_fm.isEmpty() && (capitals || tuned || repeats)))) {
            if (!m_radio.station.isEmpty()) { // another station: old song and text are gone
                m_radio.artist.clear();
                m_radio.title.clear();
                m_radio.extra.clear();
            }
            m_radio.station = t;
            m_radio.freq = fm >= 0 ? m_fm[fm].freq : 0;
            m_radioStationSeen.start();
            m_radioStationSince.start();
            m_radioSongStartKnown = false;
            m_radioTuned.invalidate();
            m_radioRecent.clear();
            m_radioRecent.append(t);
            m_radioExtras.clear();
        } else {
            m_radio.extra = t;
            // some stations send artist and title as two texts in turn ("beyonce", "texas hold 'em"):
            // two short texts alternating = a song; the longer one is taken as the title
            static const QRegularExpression notSong(QStringLiteral("[,.:/@!?]|www|http"), QRegularExpression::CaseInsensitiveOption);
            m_radioExtras.append(t);
            while (m_radioExtras.size() > 4) m_radioExtras.removeFirst();
            const QStringList two = QStringList(m_radioExtras).toSet().toList();
            if (m_radioExtras.size() == 4 && two.size() == 2 && m_radioExtras.count(two[0]) == 2) {
                bool ok = true;
                for (const QString &x : two)
                    ok = ok && x.size() <= 30 && x.split(QLatin1Char(' '), QString::SkipEmptyParts).size() <= 5 && !notSong.match(x).hasMatch();
                if (ok) {
                    const bool firstLonger = two[0].size() >= two[1].size();
                    m_radio.title = firstLonger ? two[0] : two[1];
                    m_radio.artist = firstLonger ? two[1] : two[0];
                    m_radio.extra.clear();
                    m_radioSongClock.start();
                    radioSongChanged(before.artist, before.title);
                }
            }
        }
    }
    if (before.station != m_radio.station || before.artist != m_radio.artist || before.title != m_radio.title
        || before.extra != m_radio.extra)
        emit radioChanged();
}

bool Exlap::call(const QString &url, const QString &params)
{
    const int idx = m_functions.value(url, -1);
    if (idx < 0 || idx >= m_sess.size() || m_sess[idx].st != Ready) return false;
    if (url.startsWith(QLatin1String("Radio_Station")) || url.startsWith(QLatin1String("Radio_Seek")) || url.startsWith(QLatin1String("Radio_Tune")))
        m_radioTuned.start();
    if (m_callQueue.isEmpty() && (!m_lastCall.isValid() || m_lastCall.elapsed() >= 400)) return sendCall(url, params, false);
    m_callQueue.append(qMakePair(url, params));
    if (!m_callTimer.isActive()) m_callTimer.start(qMax<qint64>(10, 400 - (m_lastCall.isValid() ? m_lastCall.elapsed() : 400)));
    return true;
}

void Exlap::pumpSubs()
{
    const qint64 now = m_subClock.isValid() ? m_subClock.elapsed() : 0;
    // no answer within 4 s: the car dropped it, send again (3 tries)
    for (auto it = m_subSentAt.begin(); it != m_subSentAt.end();) {
        if (now - it.value() < 4000) { ++it; continue; }
        const SubReq r = m_subPending.take(it.key());
        it = m_subSentAt.erase(it);
        if (r.tries < 3) m_subQueue.append(r); else ++m_subLost;
    }
    int sent = 0;
    while (m_subPending.size() < 4 && sent < 4 && !m_subQueue.isEmpty()) {
        SubReq r = m_subQueue.takeFirst();
        if (r.idx < 0 || r.idx >= m_sess.size() || m_sess[r.idx].st != Ready) continue;
        ++r.tries;
        const int id = request(r.idx, QStringLiteral("<Subscribe url=\"%1\" ival=\"%2\" timeStamp=\"false\"/>").arg(esc(r.url)).arg(r.ival));
        m_subPending.insert(id, r);
        m_subSentAt.insert(id, now);
        ++sent;
    }
    if (m_subQueue.isEmpty() && m_subPending.isEmpty()) {
        m_subTimer.stop();
        if (m_subOk + m_subFail + m_subLost > m_subLogged) {
            m_subLogged = m_subOk + m_subFail + m_subLost;
            emit log(QStringLiteral("ExLAP: %1 von %2 Abos bestätigt (%3 abgelehnt, %4 ohne Antwort)")
                         .arg(m_subOk).arg(m_subOk + m_subFail + m_subLost).arg(m_subFail).arg(m_subLost));
        }
    } else if (!m_subTimer.isActive()) {
        m_subTimer.start();
    }
}

void Exlap::pumpCalls()
{
    if (m_callQueue.isEmpty()) return;
    if (m_lastCall.isValid() && m_lastCall.elapsed() < 400) {
        m_callTimer.start(400 - m_lastCall.elapsed());
        return;
    }
    const QPair<QString, QString> c = m_callQueue.takeFirst();
    const bool resent = c.first.startsWith(QLatin1Char('!'));
    sendCall(resent ? c.first.mid(1) : c.first, c.second, resent);
    if (!m_callQueue.isEmpty()) m_callTimer.start(400);
}

bool Exlap::sendCall(const QString &url, const QString &params, bool resent)
{
    const int idx = m_functions.value(url, -1);
    if (idx < 0 || idx >= m_sess.size() || m_sess[idx].st != Ready) return false;
    const int id = request(idx, params.isEmpty() ? QStringLiteral("<Call url=\"%1\"/>").arg(esc(url))
                                                 : QStringLiteral("<Call url=\"%1\">%2</Call>").arg(esc(url), params));
    m_calls.insert(id, url);
    m_callParams.insert(id, qMakePair(url, params));
    if (resent) m_callResent.insert(id);
    m_lastCall.start();
    emit log(QStringLiteral("ExLAP: sende Befehl %1%2").arg(url, resent ? QStringLiteral(" (nochmal)") : QString()));
    return true;
}

// Interface answer: remember the In values of each command, in their order
void Exlap::parseFunctions(const QString &xml)
{
    static const QRegularExpression fn(QStringLiteral("<Function url=\"([^\"]+)\">(.*?)</Function>"), QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression inRe(QStringLiteral("<In>(.*?)</In>"), QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression par(QStringLiteral("<(Absolute|Relative|Activity|Enumeration|Text)\\b[^>]*\\bname=\"([^\"]+)\""));
    auto fi = fn.globalMatch(xml);
    while (fi.hasNext()) {
        const QRegularExpressionMatch f = fi.next();
        const QString in = inRe.match(f.captured(2)).captured(1);
        QVector<QPair<QString, QString>> list;
        auto pi = par.globalMatch(in);
        while (pi.hasNext()) {
            const QRegularExpressionMatch m = pi.next();
            const QString t = m.captured(1);
            const QString tag = t == QLatin1String("Absolute") ? QStringLiteral("Abs") : t == QLatin1String("Relative") ? QStringLiteral("Rel")
                              : t == QLatin1String("Activity") ? QStringLiteral("Act") : t == QLatin1String("Enumeration") ? QStringLiteral("Enm")
                              : QStringLiteral("Txt");
            list.append(qMakePair(tag, m.captured(2)));
        }
        m_inParams.insert(f.captured(1), list);
    }
}

// every In value of the command in its order; the ones not in vals (already escaped) as "no data"
QString Exlap::callXml(const QString &url, const QHash<QString, QString> &vals) const
{
    QVector<QPair<QString, QString>> in = m_inParams.value(url);
    if (in.isEmpty() && url == QLatin1String("Radio_TuneStation")) // as the Touran describes it
        in = {qMakePair(QStringLiteral("Abs"), QStringLiteral("Frequency")), qMakePair(QStringLiteral("Abs"), QStringLiteral("PICode")),
              qMakePair(QStringLiteral("Abs"), QStringLiteral("ServiceId")), qMakePair(QStringLiteral("Abs"), QStringLiteral("EnsembleId")),
              qMakePair(QStringLiteral("Abs"), QStringLiteral("ExtendedCountryCode")), qMakePair(QStringLiteral("Abs"), QStringLiteral("ServiceComponentId")),
              qMakePair(QStringLiteral("Enm"), QStringLiteral("Band")), qMakePair(QStringLiteral("Txt"), QStringLiteral("Name")),
              qMakePair(QStringLiteral("Txt"), QStringLiteral("ShortName"))};
    else if (in.isEmpty() && url == QLatin1String("Radio_TuneFrequency"))
        in = {qMakePair(QStringLiteral("Abs"), QStringLiteral("Frequency")), qMakePair(QStringLiteral("Enm"), QStringLiteral("Band")),
              qMakePair(QStringLiteral("Txt"), QStringLiteral("FrequencyLabel"))};
    QString p;
    for (const auto &e : in) {
        const auto v = vals.constFind(e.second);
        p += v == vals.constEnd() ? QStringLiteral("<%1 name=\"%2\" state=\"nodata\"/>").arg(e.first, e.second)
                                  : QStringLiteral("<%1 name=\"%2\" val=\"%3\"/>").arg(e.first, e.second, v.value());
    }
    return p;
}

bool Exlap::tuneSend(const TuneTry &t)
{
    m_tuneCur = t.variant;
    m_tuneCurUrl = t.url;
    m_tuneCurParams = t.params;
    return call(t.url, t.params);
}

void Exlap::tuneNext()
{
    m_tuneCheckTimer.stop();
    if (m_tuneTries.isEmpty()) {
        m_tuneTarget = 0;
        emit log(QStringLiteral("ExLAP: keine Variante der Senderwahl hat geklappt"));
        return;
    }
    const TuneTry t = m_tuneTries.takeFirst();
    emit log(QStringLiteral("ExLAP: versuche Senderwahl Variante %1").arg(t.variant));
    tuneSend(t);
}

void Exlap::tuneDone()
{
    m_tuneCheckTimer.stop();
    m_tuneTries.clear();
    m_tuneTarget = 0;
    if (m_tuneGood != m_tuneCur) {
        m_tuneGood = m_tuneCur;
        QSettings().setValue(QStringLiteral("carradio/tuneVariant"), m_tuneGood);
        emit log(QStringLiteral("ExLAP: Senderwahl klappt mit Variante %1").arg(m_tuneCur));
    }
}

void Exlap::tuneWaited() // the radio is the source now (or 4 s passed): send the held command
{
    if (!m_tuneWaitingSet) return;
    m_tuneWaitingSet = false;
    m_tuneWaitTimer.stop();
    if (m_radio.source != QLatin1String("radio"))
        emit log(QStringLiteral("ExLAP: Radio ist noch nicht die Quelle (%1), wähle trotzdem").arg(m_radio.source.left(20)));
    tuneSend(m_tuneWaiting);
}

bool Exlap::tuneStation(const FmStation &st)
{
    if (st.freq <= 0) return false;
    const QString ts = QStringLiteral("Radio_TuneStation"), tf = QStringLiteral("Radio_TuneFrequency");
    const QString hz = QString::number(st.freq);
    QVector<TuneTry> tries;
    if (canCall(ts)) {
        QHash<QString, QString> v = st.raw; // 1: the list values copied as they came
        v.insert(QStringLiteral("Band"), v.value(QStringLiteral("Band_Type"), QStringLiteral("FM")));
        if (!v.contains(QStringLiteral("Frequency"))) v.insert(QStringLiteral("Frequency"), hz);
        if (!v.contains(QStringLiteral("Name")) && !st.name.isEmpty()) v.insert(QStringLiteral("Name"), esc(st.name));
        tries.append({1, ts, callXml(ts, v)});
        QHash<QString, QString> w; // 2: Hz as whole number, only what we know
        w.insert(QStringLiteral("Frequency"), hz);
        if (st.pi > 0) w.insert(QStringLiteral("PICode"), QString::number(st.pi));
        w.insert(QStringLiteral("Band"), QStringLiteral("FM"));
        if (!st.name.isEmpty()) w.insert(QStringLiteral("Name"), esc(st.name));
        const QString x = callXml(ts, w);
        if (x != tries.last().params) tries.append({2, ts, x});
    }
    if (canCall(tf)) {
        QHash<QString, QString> w; // 3: just the frequency; 4: with its label ("91.2")
        w.insert(QStringLiteral("Frequency"), hz);
        w.insert(QStringLiteral("Band"), QStringLiteral("FM"));
        tries.append({3, tf, callXml(tf, w)});
        w.insert(QStringLiteral("FrequencyLabel"), QString::number(st.freq / 1e6, 'f', 1));
        tries.append({4, tf, callXml(tf, w)});
    }
    for (int i = 1; i < tries.size(); ++i)
        if (tries[i].variant == m_tuneGood) { tries.prepend(tries.takeAt(i)); break; }
    bool sent = false;
    m_tuneCheckTimer.stop();
    m_tuneWaitTimer.stop();
    m_tuneWaitingSet = false;
    if (!tries.isEmpty()) {
        const TuneTry t = tries.takeFirst();
        m_tuneTries = tries;
        m_tuneTarget = st.freq;
        const QString ab = QStringLiteral("Radio_ActivateBand");
        if (!m_radio.source.isEmpty() && m_radio.source != QLatin1String("radio") && canCall(ab)
            && call(ab, QStringLiteral("<Enm name=\"Band\" val=\"FM\"/>"))) {
            emit log(QStringLiteral("ExLAP: Quelle im Auto ist %1, schalte zuerst UKW auf").arg(m_radio.source.left(20)));
            m_tuneWaiting = t;
            m_tuneWaitingSet = true;
            m_tuneWaitTimer.start(4000);
            sent = true;
        } else {
            sent = tuneSend(t);
        }
    }
    if (sent) { // show the list name until the radio text names the station
        m_radio.station = st.name.trimmed();
        m_radio.freq = st.freq;
        m_radio.artist.clear();
        m_radio.title.clear();
        m_radio.extra.clear();
        m_radioRecent.clear();
        m_radioStationSeen.start();
        m_radioStationSince.start();
        m_radioSongStartKnown = false;
        emit radioChanged();
    }
    return sent;
}

QString Exlap::stationKey(const QString &name)
{
    QString k = name.toUpper();
    k.replace(QChar(0xD6), QLatin1String("OE")).replace(QChar(0xC4), QLatin1String("AE")).replace(QChar(0xDC), QLatin1String("UE"))
     .replace(QChar(0xDF), QLatin1String("SS"));
    QString out;
    for (const QChar ch : k)
        if ((ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) || ch.isDigit()) out += ch;
    return out;
}

int Exlap::fmMatch(const QString &text) const
{
    const QString t = stationKey(text);
    if (t.size() < 3) return -1;
    int best = -1, bestLen = 0;
    for (int i = 0; i < m_fm.size(); ++i) {
        const QString k = stationKey(m_fm[i].name);
        if (k.size() < 3) continue;
        if (t.contains(k) && k.size() > bestLen) {
            best = i;
            bestLen = k.size();
        }
    }
    return best;
}

// A new song text: its start counts as seen when the station has been on for
// 45 s already (else we came in somewhere in the middle of the song)
void Exlap::radioSongChanged(const QString &oldArtist, const QString &oldTitle)
{
    if (m_radio.title == oldTitle && m_radio.artist == oldArtist) return;
    if (m_radio.title.compare(oldArtist, Qt::CaseInsensitive) == 0 && m_radio.artist.compare(oldTitle, Qt::CaseInsensitive) == 0)
        return; // same pair, other order
    m_radioSongStart.start();
    m_radioSongStartKnown = m_radioStationSince.isValid() && m_radioStationSince.elapsed() > 45000;
}

Exlap::CarRadio Exlap::carRadio() const
{
    CarRadio r = m_radio;
    r.songMs = m_radioSongStartKnown && !r.title.isEmpty() ? m_radioSongStart.elapsed() : -1;
    if (!m_radioSongClock.isValid() || m_radioSongClock.elapsed() > 6 * 60 * 1000) { // songs end; the text may not say so
        r.artist.clear();
        r.title.clear();
    }
    return r;
}

void Exlap::handleDat(const QString &xml)
{
    const QString url = attr(xml, QStringLiteral("Dat"), QStringLiteral("url"));
    if (url.isEmpty()) return;
    if (m_lastRaw.value(url) == xml) return;
    m_lastRaw.insert(url, xml);
    if (m_file.isOpen() && m_file.size() < 30 * 1024 * 1024) dump(QStringLiteral("<<"), xml.simplified());
    // values: <Abs name="level" val="45"/>, <Rel ...>, <Act ...>, <Enm ...>, <Txt ...>
    const QRegularExpression re(QStringLiteral("<(Abs|Rel|Act|Enm|Txt)\\b([^>]*)/?>"));
    auto it = re.globalMatch(xml);
    QString unit;
    QHash<QString, QString> vals;
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString el = QStringLiteral("<x ") + m.captured(2) + QLatin1Char('>');
        const QString name = attr(el, QStringLiteral("x"), QStringLiteral("name"));
        const QString val = attr(el, QStringLiteral("x"), QStringLiteral("val"));
        const QString state = attr(el, QStringLiteral("x"), QStringLiteral("state"));
        if (val.isEmpty() || state == QLatin1String("nodata") || state == QLatin1String("error")) continue;
        if (name == QLatin1String("unit")) { unit = val; continue; }
        vals.insert(name, val);
        m_values.insert(url + QLatin1Char('/') + name, val);
    }
    if (!m_seenUrls.contains(url)) m_seenUrls.insert(url);
    if (url == QLatin1String("Radio_Text")) radioText(vals.value(QStringLiteral("Text")));
    if (url == QLatin1String("displayNightDesign") || url == QLatin1String("System_DayNight")) {
        const QString v = url == QLatin1String("System_DayNight") ? vals.value(QStringLiteral("State")) : vals.value(QStringLiteral("nightDesign"));
        const int n = v == QLatin1String("true") || v == QLatin1String("NightMode") ? 1 : v == QLatin1String("false") || v == QLatin1String("DayMode") ? 0 : -1;
        if (n >= 0 && n != m_nightDesign) {
            m_nightDesign = n;
            emit nightDesign(n == 1);
        }
    }
    if (url == QLatin1String("System_activeSource") && vals.contains(QStringLiteral("SourceContext"))) {
        const QString src = vals.value(QStringLiteral("SourceContext"));
        if (src != m_radio.source) {
            m_radio.source = src;
            emit radioChanged();
        }
        if (src == QLatin1String("radio") && m_tuneWaitingSet) QTimer::singleShot(800, this, &Exlap::tuneWaited);
    }
    if (url == QLatin1String("Radio_Tuner") && vals.contains(QStringLiteral("Frequency"))) {
        m_tunerHz = qRound64(vals.value(QStringLiteral("Frequency")).toDouble());
        if (m_tuneCheckTimer.isActive() && qAbs(m_tunerHz - m_tuneTarget) < 60000) tuneDone();
    }
    if (url == QLatin1String("Radio_TA")) {
        const bool on = vals.value(QStringLiteral("Active")) == QLatin1String("true");
        if (on != m_radio.traffic) {
            m_radio.traffic = on;
            emit radioChanged();
        }
    }
    if (url == QLatin1String("Radio_FMStations")) { // <Elem> Frequency, PICode, Name per receivable station
        QVector<FmStation> list;
        static const QRegularExpression el(QStringLiteral("<Elem>(.*?)</Elem>"), QRegularExpression::DotMatchesEverythingOption);
        static const QRegularExpression fRe(QStringLiteral("name=\"Frequency\" val=\"([^\"]+)\""));
        static const QRegularExpression pRe(QStringLiteral("name=\"PICode\" val=\"(\\d+)\""));
        static const QRegularExpression nRe(QStringLiteral("<Txt name=\"Name\" val=\"([^\"]*)\""));
        static const QRegularExpression rawRe(QStringLiteral("<(Abs|Rel|Act|Enm|Txt) name=\"([^\"]+)\" val=\"([^\"]*)\""));
        auto ei = el.globalMatch(xml);
        while (ei.hasNext()) {
            const QString e = ei.next().captured(1);
            FmStation st;
            st.freq = qRound64(fRe.match(e).captured(1).toDouble());
            st.pi = pRe.match(e).captured(1).toInt();
            st.name = nRe.match(e).captured(1);
            auto ri = rawRe.globalMatch(e);
            while (ri.hasNext()) {
                const QRegularExpressionMatch r = ri.next();
                st.raw.insert(r.captured(2), r.captured(3));
            }
            st.name.replace(QLatin1String("&apos;"), QLatin1String("'")).replace(QLatin1String("&quot;"), QLatin1String("\""))
                .replace(QLatin1String("&lt;"), QLatin1String("<")).replace(QLatin1String("&gt;"), QLatin1String(">"))
                .replace(QLatin1String("&amp;"), QLatin1String("&"));
            st.name = st.name.simplified();
            if (st.freq > 0) list.append(st);
        }
        std::sort(list.begin(), list.end(), [](const FmStation &a, const FmStation &b) { return a.freq < b.freq; });
        // count only: station names stay out of the log. While driving the list changes every
        // 15 s: once at the start, then at most every 5 minutes
        if (list.size() != m_fm.size() && (!m_fmLogged.isValid() || m_fmLogged.elapsed() > 5 * 60 * 1000)) {
            m_fmLogged.start();
            emit log(QStringLiteral("Autoradio: Senderliste vom Auto: %1 UKW-Sender").arg(list.size()));
        }
        m_fm = list;
        if (m_radio.freq == 0 && !m_radio.station.isEmpty()) { // station named before the list came
            const int i = fmMatch(m_radio.station);
            if (i >= 0) {
                m_radio.freq = m_fm[i].freq;
                emit radioChanged();
            }
        }
        emit stationsChanged();
    }
    if (url == QLatin1String("Sound_Volume"))
        emit soundVolume(vals.value(QStringLiteral("Source")), vals.value(QStringLiteral("Volume"), QStringLiteral("-1")).toInt(),
                         vals.value(QStringLiteral("EntertainmentMuted")) == QLatin1String("true"));
    if (url == QLatin1String("Sound_Volume") && vals.value(QStringLiteral("Source")) == QLatin1String("Entertainment")) {
        const int v = vals.value(QStringLiteral("Volume"), QStringLiteral("-1")).toInt();
        const bool mute = vals.value(QStringLiteral("EntertainmentMuted")) == QLatin1String("true");
        if (v != m_radio.volume || mute != m_radio.muted) {
            m_radio.volume = v;
            m_radio.muted = mute;
            emit radioChanged();
        }
    }
    if (url == QLatin1String("Sound_VolumeSetup")) { // <Elem> MinVolume, MaxVolume, Source per source
        const QRegularExpression el(QStringLiteral("<Elem>(.*?)</Elem>"));
        auto ei = el.globalMatch(xml);
        while (ei.hasNext()) {
            const QString e = ei.next().captured(1);
            static const QRegularExpression mxRe(QStringLiteral("name=\"MaxVolume\" val=\"(\\d+)\""));
            const QRegularExpressionMatch mm = mxRe.match(e);
            if (e.contains(QLatin1String("val=\"Entertainment\"")) && mm.hasMatch() && mm.captured(1).toInt() > 0)
                m_radio.maxVolume = mm.captured(1).toInt();
        }
    }
    bool known = false;
    for (auto v = vals.constBegin(); v != vals.constEnd(); ++v) {
        bool ok = false;
        const double d = v.value().toDouble(&ok);
        if (!ok) continue;
        const QString key = (url + QLatin1Char('/') + v.key()).toLower();
        if (key.contains(QLatin1String("range")) && !key.contains(QLatin1String("secondary"))
            && !key.contains(QLatin1String("radio")) && d >= 0 && d < 3000) {
            const double km = unit.contains(QLatin1String("mi"), Qt::CaseInsensitive) ? d * 1.609 : d;
            m_rangeFromCar = true;
            m_rangeEst = false;
            if (qAbs(km - m_rangeKm) >= 1) { m_rangeKm = km; known = true; }
        } else if (url == QLatin1String("longTermConsumptionPrimary") && v.key() == QLatin1String("value")) {
            if (d > 1 && d < 40 && qAbs(d - m_cons) >= 0.05) { m_cons = d; known = true; }
        } else if (url == QLatin1String("shortTermConsumptionPrimary") && v.key() == QLatin1String("value")) {
            if (d >= 0 && d < 60) m_consShort = d;
        } else if (url == QLatin1String("longitudinalAcceleration")) {
            // m/s2; a count when crossing the line, again only after calming down
            if (d < -3.0 && !m_brakeArmed) { ++m_drive.hardBrakes; m_brakeArmed = true; }
            else if (d > -1.5) m_brakeArmed = false;
            if (d > 2.5 && !m_accelArmed) { ++m_drive.hardAccels; m_accelArmed = true; }
            else if (d < 1.2) m_accelArmed = false;
            m_drive.maxBrake = qMax(m_drive.maxBrake, -d / 9.81);
        } else if (url == QLatin1String("lateralAcceleration")) {
            m_drive.maxLatG = qMax(m_drive.maxLatG, qAbs(d) / 9.81);
        } else if (url == QLatin1String("vehicleSpeed") && v.key() == QLatin1String("speed")) {
            m_kmh = d;
        } else if (url == QLatin1String("cycleConsumptionPrimary") && v.key() == QLatin1String("value")) {
            if (d > 1 && d < 40) m_consCycle = d;
        } else if (url == QLatin1String("totalDistance") && v.key() == QLatin1String("distanceValue")) {
            m_odo = d;
        } else if (url == QLatin1String("tankLevelPrimary")) {
            const double pct = d <= 1.0 ? d * 100 : d; // fraction or percent
            if (qAbs(pct - m_tankPct) >= 0.5) { m_tankPct = pct; known = true; }
        } else if (url == QLatin1String("outsideTemperature")) {
            if (qAbs(d - m_outside) >= 0.5) { m_outside = d; known = true; }
        } else if (url == QLatin1String("yawRate")) {
            m_yaw = d;
        }
    }
    if (url == QLatin1String("System_ProximityRecognition"))
        emit handNear(vals.value(QStringLiteral("InRange")) == QLatin1String("true"));
    if (url == QLatin1String("acceleratorKickDown")) {
        const bool k = vals.value(QStringLiteral("acceleratorKickDown")) == QLatin1String("true");
        if (k && !m_kickArmed) ++m_drive.kickdowns;
        m_kickArmed = k;
    }
    if (url == QLatin1String("fuelWarningPrimaryTank")) {
        const bool w = vals.value(QStringLiteral("warningPrimaryTank")) == QLatin1String("true");
        if (w != m_fuelWarn) {
            m_fuelWarn = w;
            known = true;
            if (w) emit log(QStringLiteral("ExLAP: Auto meldet Tankwarnung"));
        }
    }
    if (known && !m_rangeFromCar) estimateRange();
    if (known) {
        emit changed();
        if (!m_valueLog.isValid() || m_valueLog.elapsed() > 60000) {
            m_valueLog.start();
            QStringList parts;
            if (m_rangeKm >= 0) parts << QStringLiteral("Reichweite %1%2 km").arg(m_rangeEst ? QStringLiteral("ca. ") : QString()).arg(qRound(m_rangeKm));
            if (m_cons > 0) parts << QStringLiteral("%1 l/100 km").arg(m_cons, 0, 'f', 1);
            if (m_tankPct >= 0) parts << QStringLiteral("Tank %1 %").arg(qRound(m_tankPct));
            if (m_outside > -999) parts << QStringLiteral("außen %1 °C").arg(m_outside, 0, 'f', 1);
            emit log(QStringLiteral("ExLAP: ") + parts.join(QStringLiteral(", ")));
        }
    }
}

// The car sends no range (Touran): tank level x tank size / long-term consumption
void Exlap::estimateRange()
{
    const double cons = m_cons > 0 ? m_cons : m_consCycle;
    if (m_tankPct < 0 || cons <= 0 || m_tankLiters <= 0) return;
    m_rangeKm = m_tankPct / 100.0 * m_tankLiters / cons * 100.0;
    m_rangeEst = true;
}
