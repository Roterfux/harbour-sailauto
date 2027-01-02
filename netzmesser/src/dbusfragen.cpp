#include "dbusfragen.h"

#include <QDBusArgument>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <memory>

namespace Bus {

QDBusMessage question(const QString &path, const char *iface, const char *method)
{
    QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.ofono"), path, QLatin1String(iface), QLatin1String(method));
    m.setAutoStartService(false);
    return m;
}

// All at once, without blocking; done() gets the answers in the order of the questions
void askAll(const QDBusConnection &bus, const QVector<QDBusMessage> &questions, QObject *context,
            const std::function<void(const QVector<QDBusMessage> &)> &done)
{
    if (questions.isEmpty()) {
        done(questions);
        return;
    }
    struct Round { QVector<QDBusMessage> answers; int open; };
    auto round = std::make_shared<Round>();
    round->answers.resize(questions.size());
    round->open = questions.size();
    for (int i = 0; i < questions.size(); ++i) {
        auto *w = new QDBusPendingCallWatcher(bus.asyncCall(questions[i], kTimeoutMs), context);
        QObject::connect(w, &QDBusPendingCallWatcher::finished, context, [round, i, done](QDBusPendingCallWatcher *w) {
            w->deleteLater();
            round->answers[i] = w->reply();
            if (--round->open == 0) done(round->answers);
        });
    }
}

bool isReply(const QDBusMessage &m, int arguments)
{
    return m.type() == QDBusMessage::ReplyMessage && m.arguments().size() >= arguments;
}

QVariantMap mapOf(const QVariant &v)
{
    return v.userType() == qMetaTypeId<QDBusArgument>() ? qdbus_cast<QVariantMap>(v.value<QDBusArgument>()) : v.toMap();
}

QVector<Modem> modemsOf(const QDBusMessage &getModems)
{
    QVector<Modem> l;
    const QDBusArgument arg = getModems.arguments().first().value<QDBusArgument>();
    arg.beginArray();
    while (!arg.atEnd()) {
        QDBusObjectPath path;
        Modem m;
        arg.beginStructure();
        arg >> path >> m.props;
        arg.endStructure();
        m.path = path.path();
        l << m;
    }
    arg.endArray();
    return l;
}

} // namespace Bus
