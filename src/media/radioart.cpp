#include "radioart.h"

#include "../net/services.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

namespace {
QNetworkRequest req(const QUrl &u)
{
    QNetworkRequest r(u);
    r.setRawHeader("User-Agent", "SailAuto (Sailfish OS car radio)");
    r.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    return r;
}
} // namespace

RadioArt::RadioArt(QObject *parent) : QObject(parent), m_net(new QNetworkAccessManager(this)) {}

void RadioArt::want(const QString &station, const QString &artist, const QString &title)
{
    QString key;
    if (!title.isEmpty() && Services::allowOnline(Services::Covers))
        key = QStringLiteral("c:") + artist.toLower() + QLatin1Char('|') + title.toLower();
    else if (!station.isEmpty() && Services::allowOnline(Services::Radio))
        key = QStringLiteral("l:") + station.toLower();
    if (key == m_wantKey) return;
    m_wantKey = key;
    if (key.isEmpty() || m_cache.contains(key)) {
        // a song without cover falls back to the station logo when that is known
        if (key.startsWith(QLatin1String("c:")) && m_cache.value(key).isNull() && !station.isEmpty()
            && m_cache.contains(QStringLiteral("l:") + station.toLower()))
            m_wantKey = QStringLiteral("l:") + station.toLower();
        show(m_wantKey);
        return;
    }
    if (key.startsWith(QLatin1String("c:"))) fetchCover(key, artist, title);
    else fetchLogo(key, station, 0);
}

void RadioArt::show(const QString &key)
{
    const QImage img = m_cache.value(key);
    const QString kind = img.isNull() ? QString() : m_cacheKind.value(key);
    if (img.cacheKey() == m_image.cacheKey() && kind == m_kind) return;
    m_image = img;
    m_kind = kind;
    emit changed();
}

void RadioArt::fetchCover(const QString &key, const QString &artist, const QString &title)
{
    QUrl u(Services::onlineUrl(Services::Covers, "SAILAUTO_COVER_URL"));
    QUrlQuery q;
    // "feat. X" and "(Radio Edit)" make the search miss
    QString a = artist;
    a = a.section(QStringLiteral(" feat"), 0, 0).section(QStringLiteral(" ft."), 0, 0).section(QStringLiteral(" & "), 0, 0);
    QString t = title.section(QStringLiteral(" ("), 0, 0).section(QStringLiteral(" ["), 0, 0);
    q.addQueryItem(QStringLiteral("term"), (a + QLatin1Char(' ') + t).simplified());
    q.addQueryItem(QStringLiteral("entity"), QStringLiteral("song"));
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("3"));
    q.addQueryItem(QStringLiteral("country"), QStringLiteral("AT"));
    u.setQuery(q);
    QNetworkReply *r = m_net->get(req(u));
    connect(r, &QNetworkReply::finished, this, [this, r, key]() {
        r->deleteLater();
        const QJsonArray res = QJsonDocument::fromJson(r->readAll()).object().value(QStringLiteral("results")).toArray();
        QString art;
        for (const QJsonValue &v : res) {
            art = v.toObject().value(QStringLiteral("artworkUrl100")).toString();
            if (!art.isEmpty()) break;
        }
        if (art.isEmpty()) {
            m_cache.insert(key, QImage());
            if (key == m_wantKey) show(key);
            return;
        }
        art.replace(QStringLiteral("100x100bb"), QStringLiteral("300x300bb"));
        loadImage(key, art, QStringLiteral("cover"));
    });
}

void RadioArt::fetchLogo(const QString &key, const QString &station, int variant)
{
    // RDS names are capitals without umlauts ("HITRADIO OE3"): try them as well
    QString name = station;
    if (variant == 1) name.replace(QStringLiteral("OE"), QStringLiteral("Ö")).replace(QStringLiteral("AE"), QStringLiteral("Ä"))
                          .replace(QStringLiteral("UE"), QStringLiteral("Ü"));
    QUrl u(Services::onlineUrl(Services::Radio, "SAILAUTO_RADIO_URL") + QStringLiteral("/json/stations/byname/")
           + QString::fromLatin1(QUrl::toPercentEncoding(name)));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("10"));
    q.addQueryItem(QStringLiteral("order"), QStringLiteral("clickcount"));
    q.addQueryItem(QStringLiteral("reverse"), QStringLiteral("true"));
    q.addQueryItem(QStringLiteral("hidebroken"), QStringLiteral("true"));
    u.setQuery(q);
    QNetworkReply *r = m_net->get(req(u));
    connect(r, &QNetworkReply::finished, this, [this, r, key, station, variant]() {
        r->deleteLater();
        QString icon;
        for (const QJsonValue &v : QJsonDocument::fromJson(r->readAll()).array()) {
            icon = v.toObject().value(QStringLiteral("favicon")).toString();
            if (icon.startsWith(QLatin1String("http"))) break;
            icon.clear();
        }
        if (icon.isEmpty() && variant == 0 && station.contains(QRegularExpression(QStringLiteral("OE|AE|UE")))) {
            fetchLogo(key, station, 1);
            return;
        }
        if (icon.isEmpty()) {
            m_cache.insert(key, QImage());
            if (key == m_wantKey) show(key);
            return;
        }
        loadImage(key, icon, QStringLiteral("logo"));
    });
}

void RadioArt::loadImage(const QString &key, const QString &url, const QString &kind)
{
    QNetworkReply *r = m_net->get(req(QUrl(url)));
    connect(r, &QNetworkReply::finished, this, [this, r, key, kind]() {
        r->deleteLater();
        QImage img;
        img.loadFromData(r->readAll());
        if (!img.isNull()) img = img.scaled(300, 300, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (m_cache.size() > 40) m_cache.clear();
        m_cache.insert(key, img);
        m_cacheKind.insert(key, kind);
        if (key == m_wantKey) show(key);
    });
}
