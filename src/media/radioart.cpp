#include "radioart.h"

#include "../net/services.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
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

// ORF and other short RDS names that a search does not find as they are
const char *const kAliases[][2] = {
    {"OE3", "Hitradio Ö3"}, {"OE1", "Ö1"}, {"FM4", "FM4"},
    {"RADIOW", "Radio Wien"}, {"RADION", "Radio Niederösterreich"}, {"RADIOO", "Radio Oberösterreich"},
    {"RADIOS", "Radio Salzburg"}, {"RADIOT", "Radio Tirol"}, {"RADIOV", "Radio Vorarlberg"},
    {"RADIOK", "Radio Kärnten"}, {"RADIOST", "Radio Steiermark"}, {"RADIOB", "Radio Burgenland"},
    {"KRONEHIT", "Kronehit"}, {"SERVUS", "Radio Servus"}, {"RMARIA", "Radio Maria"},
};

QString compact(const QString &s)
{
    QString out;
    for (const QChar ch : s.toUpper())
        if ((ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) || ch.isDigit()) out += ch;
    return out;
}
} // namespace

RadioArt::RadioArt(QObject *parent) : QObject(parent), m_net(Services::newNet(this)) {}

void RadioArt::want(const Station &station, const QString &artist, const QString &title)
{
    QString key;
    const bool hasStation = !station.name.isEmpty() || !station.fullName.isEmpty();
    if (!title.isEmpty() && Services::allowOnline(Services::Covers))
        key = QStringLiteral("c:") + artist.toLower() + QLatin1Char('|') + title.toLower();
    else if (hasStation && Services::allowOnline(Services::Radio))
        key = logoKey(station);
    m_durationMs = m_duration.value(key);
    if (key == m_wantKey) return;
    m_wantKey = key;
    if (key.isEmpty()) {
        show(key);
        return;
    }
    if (key.startsWith(QLatin1String("c:"))) {
        if (!m_cache.contains(key)) {
            fetchCover(key, artist, title);
            return;
        }
        if (!m_cache.value(key).isNull() || !hasStation || !Services::allowOnline(Services::Radio)) {
            show(key);
            return;
        }
        m_wantKey = logoKey(station); // no cover: the station logo
    }
    logo(station); // cached, from disk or fetched (logoDone shows it)
    show(m_wantKey);
}

void RadioArt::show(const QString &key)
{
    QImage img;
    QString kind;
    if (key.startsWith(QLatin1String("c:"))) {
        img = m_cache.value(key);
        kind = img.isNull() ? QString() : m_cacheKind.value(key);
    } else if (!key.isEmpty()) {
        img = m_logos.value(key);
        kind = img.isNull() ? QString() : QStringLiteral("logo");
    }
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
    QNetworkReply *r = Services::watch(m_net->get(req(u)), Services::Normal, 20000);
    connect(r, &QNetworkReply::finished, this, [this, r, key]() {
        r->deleteLater();
        const QJsonArray res = QJsonDocument::fromJson(r->readAll()).object().value(QStringLiteral("results")).toArray();
        QString art;
        qint64 ms = 0;
        for (const QJsonValue &v : res) {
            art = v.toObject().value(QStringLiteral("artworkUrl100")).toString();
            ms = qint64(v.toObject().value(QStringLiteral("trackTimeMillis")).toDouble());
            if (!art.isEmpty()) break;
        }
        if (ms > 0) {
            m_duration.insert(key, ms);
            if (key == m_wantKey) m_durationMs = ms;
        }
        if (art.isEmpty()) {
            m_cache.insert(key, QImage());
            if (key == m_wantKey) show(key);
            emit changed(); // duration may be new
            return;
        }
        art.replace(QStringLiteral("100x100bb"), QStringLiteral("300x300bb"));
        loadImage(key, art, QStringLiteral("cover"));
    });
}

void RadioArt::loadImage(const QString &key, const QString &url, const QString &kind)
{
    if (Services::mustWait(Services::Picture)) {
        QTimer::singleShot(2000, this, [=]() { loadImage(key, url, kind); });
        return;
    }
    QNetworkReply *r = Services::watch(m_net->get(req(QUrl(url))), Services::Normal, 20000);
    connect(r, &QNetworkReply::finished, this, [this, r, key, kind]() {
        r->deleteLater();
        QImage img;
        img.loadFromData(r->readAll());
        if (!img.isNull()) img = img.scaled(300, 300, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (m_cache.size() > 40) m_cache.clear();
        m_cache.insert(key, img);
        m_cacheKind.insert(key, kind);
        if (key == m_wantKey) show(key);
        emit changed();
    });
}

// ---- station logos ----

QString RadioArt::logoKey(const Station &s)
{
    // the PI code names the station; a frequency is another station elsewhere
    if (s.pi > 0) return QStringLiteral("p:%1").arg(s.pi);
    if (s.freq > 0) return QStringLiteral("f:%1").arg(s.freq / 100000); // 0.1 MHz
    return QStringLiteral("n:") + compact(s.fullName.isEmpty() ? s.name : s.fullName);
}

// RDS country digit of the PI code -> country for the search (this region; others: no filter)
QString RadioArt::country(int pi)
{
    switch ((pi >> 12) & 0xF) {
    case 0xA: return QStringLiteral("AT");
    case 0xD: return QStringLiteral("DE");
    case 0x9: return QStringLiteral("SI");
    case 0xC: return QStringLiteral("HR");
    case 0xB: return QStringLiteral("HU");
    case 0x4: return QStringLiteral("CH");
    case 0x5: return QStringLiteral("IT");
    case 0x2: return QStringLiteral("CZ");
    default: return QString();
    }
}

QStringList RadioArt::logoNames(const Station &s)
{
    QStringList out;
    auto add = [&out](QString n) {
        n.remove(QRegularExpression(QStringLiteral("[*+'\"]")));
        n = n.simplified();
        if (n.size() >= 2 && !out.contains(n, Qt::CaseInsensitive)) out << n;
    };
    for (const QString &base : {s.fullName, s.name}) {
        const QString k = compact(base);
        for (const auto &a : kAliases)
            if (k == QLatin1String(a[0])) add(QString::fromUtf8(a[1]));
    }
    add(s.fullName);
    add(s.name);
    // RDS writes umlauts as OE/AE/UE
    for (QString n : QStringList(out)) {
        n.replace(QStringLiteral("OE"), QStringLiteral("Ö")).replace(QStringLiteral("AE"), QStringLiteral("Ä"))
         .replace(QStringLiteral("UE"), QStringLiteral("Ü"));
        add(n);
    }
    return out.mid(0, 3);
}

QString RadioArt::logoFile(const QString &key) const
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/radiologos");
    return dir + QLatin1Char('/') + QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Md5).toHex());
}

QImage RadioArt::logo(const Station &s)
{
    const QString key = logoKey(s);
    if (m_logos.contains(key)) return m_logos.value(key);
    const QString f = logoFile(key);
    QImage img(f + QStringLiteral(".png"));
    if (!img.isNull()) {
        m_logos.insert(key, img);
        return img;
    }
    // "nothing found" is remembered two weeks
    const QFileInfo none(f + QStringLiteral(".none"));
    if (none.exists() && none.lastModified().daysTo(QDateTime::currentDateTime()) < 14) {
        m_logos.insert(key, QImage());
        return QImage();
    }
    if (Services::allowOnline(Services::Radio)) queueLogo(s);
    return QImage();
}

void RadioArt::queueLogo(const Station &s)
{
    const QString key = logoKey(s);
    if (m_logoAsked.contains(key)) return;
    if (m_logoOffline.isValid() && m_logoOffline.elapsed() < 5 * 60 * 1000) return;
    m_logoAsked.insert(key);
    m_logoQueue.append(qMakePair(key, s));
    nextLogo();
}

void RadioArt::nextLogo()
{
    if (m_logoBusy || m_logoQueue.isEmpty()) return;
    const QPair<QString, Station> job = m_logoQueue.takeFirst();
    m_logoBusy = true;
    // names in the station's country first, then the best name anywhere
    const QStringList names = logoNames(job.second);
    const QString cc = country(job.second.pi);
    QStringList tries;
    for (const QString &n : names) tries << cc + QLatin1Char('|') + n;
    if (!cc.isEmpty() && !names.isEmpty()) tries << QLatin1Char('|') + names.first();
    logoSearch(job.first, tries);
}

void RadioArt::logoSearch(const QString &key, const QStringList &tries)
{
    if (tries.isEmpty()) {
        logoDone(key, QImage());
        return;
    }
    QUrl u(Services::onlineUrl(Services::Radio, "SAILAUTO_RADIO_URL") + QStringLiteral("/json/stations/search"));
    QUrlQuery q;
    const QString cc = tries.first().section(QLatin1Char('|'), 0, 0);
    const QString name = tries.first().section(QLatin1Char('|'), 1);
    q.addQueryItem(QStringLiteral("name"), name);
    if (!cc.isEmpty()) q.addQueryItem(QStringLiteral("countrycode"), cc);
    q.addQueryItem(QStringLiteral("limit"), QStringLiteral("8"));
    q.addQueryItem(QStringLiteral("order"), QStringLiteral("clickcount"));
    q.addQueryItem(QStringLiteral("reverse"), QStringLiteral("true"));
    q.addQueryItem(QStringLiteral("hidebroken"), QStringLiteral("true"));
    u.setQuery(q);
    QNetworkReply *r = Services::watch(m_net->get(req(u)), Services::Normal, 20000);
    connect(r, &QNetworkReply::finished, this, [this, r, key, tries, name]() {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError
            && (r->error() < QNetworkReply::ContentAccessDenied || r->error() >= QNetworkReply::InternalServerError)) {
            logoFailed(key); // no network or server trouble: try again later, remember nothing
            return;
        }
        const QString want = compact(name);
        QString icon, loose;
        for (const QJsonValue &v : QJsonDocument::fromJson(r->readAll()).array()) {
            const QJsonObject o = v.toObject();
            const QString fav = o.value(QStringLiteral("favicon")).toString();
            if (!fav.startsWith(QLatin1String("http"))) continue;
            // a name that starts like ours beats the most clicked one
            if (compact(o.value(QStringLiteral("name")).toString()).startsWith(want)) {
                icon = fav;
                break;
            }
            if (loose.isEmpty()) loose = fav;
        }
        if (icon.isEmpty()) icon = loose;
        if (icon.isEmpty()) {
            logoSearch(key, tries.mid(1));
            return;
        }
        QNetworkReply *ir = Services::watch(m_net->get(req(QUrl(icon))), Services::Normal, 20000);
        connect(ir, &QNetworkReply::finished, this, [this, ir, key, tries]() {
            ir->deleteLater();
            const QNetworkReply::NetworkError e = ir->error();
            if (e != QNetworkReply::NoError && e < QNetworkReply::ContentAccessDenied) {
                logoFailed(key); // the connection broke: not "no logo", try again later
                return;
            }
            QImage img;
            img.loadFromData(ir->readAll());
            if (img.isNull()) {
                logoSearch(key, tries.mid(1));
                return;
            }
            logoDone(key, img.scaled(200, 200, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        });
    });
}

void RadioArt::logoFailed(const QString &key)
{
    m_logoOffline.start();
    m_logoAsked.clear();
    m_logoQueue.clear();
    m_logoBusy = false;
    Q_UNUSED(key)
}

void RadioArt::logoDone(const QString &key, const QImage &img)
{
    m_logos.insert(key, img);
    const QString f = logoFile(key);
    QDir().mkpath(QFileInfo(f).absolutePath());
    if (img.isNull()) {
        QFile n(f + QStringLiteral(".none"));
        if (n.open(QIODevice::WriteOnly)) n.write("1");
    } else {
        img.save(f + QStringLiteral(".png"));
        QFile::remove(f + QStringLiteral(".none"));
    }
    m_logoBusy = false;
    if (key == m_wantKey) show(key);
    emit logosChanged();
    nextLogo();
}
