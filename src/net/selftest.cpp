#include "selftest.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSettings>
#include <QTimer>
#include <QUrl>

using namespace Services;

SelfTest::SelfTest(QObject *parent) : QObject(parent), m_net(Services::newNet(this)) {}

QString SelfTest::check(Kind k, int http, const QByteArray &body)
{
    if (http != 200) return QStringLiteral("HTTP %1").arg(http);
    if (k == Terrain) return body.startsWith("\x89PNG") ? QString() : QStringLiteral("kein Bild");
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    const QJsonObject o = doc.object();
    bool good = false;
    switch (k) {
    case Routing: good = o.contains(QStringLiteral("version")); break;
    case Search:
    case Places: good = o.value(QStringLiteral("features")).isArray(); break;
    case Map: good = !o.value(QStringLiteral("tiles")).toArray().isEmpty(); break;
    case Labels:
    case SpeedCams:
    case RestAreas: good = o.value(QStringLiteral("elements")).isArray(); break;
    case Weather: good = o.value(QStringLiteral("current")).isObject(); break;
    case Radio:
    case RadioNow: good = o.contains(QStringLiteral("stations")); break;
    case Traffic: good = o.value(QStringLiteral("incidents")).isArray(); break;
    case Fuel:
    case Video: good = doc.isArray(); break;
    case Warnings: good = o.value(QStringLiteral("properties")).isObject(); break;
    case Covers: good = o.value(QStringLiteral("results")).isArray(); break;
    default: break;
    }
    return good ? QString() : QStringLiteral("unerwartete Antwort");
}

void SelfTest::runAll()
{
    if (!m_open.isEmpty()) return; // still running
    m_ok = m_skipped = 0;
    m_bad.clear();
    for (int i = 0; i < Count; ++i) m_open << i;
    for (int i = 0; i < Count; ++i) run(Kind(i));
}

void SelfTest::run(Kind k)
{
    QString url = probeUrl(k);
    if (url.isEmpty()) {
        finishOne(k, true, QStringLiteral("ist aus"), true);
        return;
    }
    if (k == Traffic) {
        const QString apiKey = QSettings().value(QStringLiteral("traffic/key")).toString();
        if (apiKey.isEmpty()) {
            finishOne(k, true, QStringLiteral("kein TomTom-Schlüssel, nicht geprüft"), true);
            return;
        }
        url += QStringLiteral("?key=%1&bbox=16.36,48.20,16.38,48.22&fields=%7Bincidents%7Btype%7D%7D")
                   .arg(QString::fromLatin1(QUrl::toPercentEncoding(apiKey)));
    }
    QList<int> &waiting = m_waiting[url];
    const bool asked = !waiting.isEmpty(); // Overpass serves three: one question is enough (it limits)
    if (!waiting.contains(k)) waiting << k;
    if (asked) return;
    QStringList further; // the same question for the servers that stand in
    if (k == Labels || k == SpeedCams || k == RestAreas) {
        const QStringList servers = overpassServers(k);
        for (const QString &s : servers.mid(1)) further << s + url.mid(servers.first().size());
    }
    ask(url, QStringList() << url << further);
}

// first: the address the services wait under
void SelfTest::ask(const QString &first, const QStringList &urls)
{
    QNetworkRequest req{QUrl(urls.first())};
    req.setRawHeader("User-Agent", "SailAuto/" APP_VERSION " (Sailfish OS car display)");
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    QNetworkReply *r = m_net->get(req);
    QElapsedTimer clock;
    clock.start();
    QTimer::singleShot(20000, r, [r]() { if (r->isRunning()) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r, first, urls, clock]() {
        r->deleteLater();
        const int http = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = r->readAll();
        const QString host = r->url().host() + (r->url().port() > 0 ? QStringLiteral(":%1").arg(r->url().port()) : QString());
        const QString ms = QString::number(clock.elapsed());
        if (urls.size() > 1 && !check(Kind(m_waiting.value(first).value(0)), http, body).isEmpty()) {
            ask(first, urls.mid(1));
            return;
        }
        const QString note = urls.first() == first ? QString() : QStringLiteral(", Ersatz-Server");
        for (const int i : m_waiting.take(first)) {
            const Kind k = Kind(i);
            // the phone's OSM Scout Server and an own address: their answers have other shapes
            const bool onlyThere = mode(k) == Offline || mode(k) == Custom;
            QString why = http == 0 ? errorText(r) : onlyThere ? (http < 500 ? QString() : QStringLiteral("HTTP %1").arg(http))
                                                               : check(k, http, body);
            if (k == Traffic && (http == 401 || http == 403)) why = QStringLiteral("Schlüssel ungültig");
            if (why.isEmpty())
                finishOne(k, true, QStringLiteral("%1 in Ordnung (%2 ms%3)").arg(host, ms, note));
            else
                finishOne(k, false, QStringLiteral("%1: %2").arg(host, why));
        }
    });
}

void SelfTest::finishOne(Kind k, bool ok, const QString &text, bool skipped)
{
    emit result(key(k), ok, text);
    if (!m_open.removeOne(k)) return;
    if (skipped) ++m_skipped;
    else if (ok) ++m_ok;
    else m_bad << title(k);
    if (!m_open.isEmpty()) return;
    QString s = QStringLiteral("%1 in Ordnung, %2 mit Fehler, %3 nicht geprüft").arg(m_ok).arg(m_bad.size()).arg(m_skipped);
    if (!m_bad.isEmpty()) s += QStringLiteral(": ") + m_bad.join(QStringLiteral(", "));
    emit done(s);
}
