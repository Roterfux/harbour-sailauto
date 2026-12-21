// Read text aloud with Speech Note (harbour-dsnote, by mkiol) over its D-Bus
// service org.mkiol.Speech (TtsPlaySpeech). Speech Note brings the voices
// (Piper, RHVoice, espeak ...); its sound reaches the car like any phone sound.
#pragma once

#include <QObject>
#include <QStringList>
#include <QTimer>

class Speaker : public QObject
{
    Q_OBJECT
public:
    explicit Speaker(QObject *parent = nullptr);
    static bool installed();          // Speech Note on the phone
    bool busy() const { return m_task >= 0 || !m_queue.isEmpty(); }
    void say(const QStringList &parts, const QString &lang = QStringLiteral("de")); // one after the other
    void stop();

signals:
    void started();
    void finished();                  // all parts read (or given up)
    void log(const QString &line);

private slots:
    void onFinished(int task);

private:
    void next();
    void call(const QString &text);
    QStringList m_queue;
    QString m_lang;
    int m_task = -1;
    int m_tries = 0;
    QTimer m_keepAlive, m_watchdog;
    bool m_fallbackLang = false;
    int m_gen = 0; // bumped by say()/stop(): late D-Bus replies of older texts are dropped
};
