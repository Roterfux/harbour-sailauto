#include "videoplayer.h"

#include <QMutexLocker>
#include <QSettings>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>

static GstFlowReturn newSample(GstAppSink *sink, gpointer self)
{
    static_cast<VideoPlayer *>(self)->onSample(sink);
    return GST_FLOW_OK;
}

static void elementAdded(GstBin *, GstBin *, GstElement *el, gpointer self)
{
    // Which decoder runs (droidvdec = hardware) goes to the log once
    GstElementFactory *f = gst_element_get_factory(el);
    if (!f) return;
    const gchar *klass = gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS);
    if (klass && g_strrstr(klass, "Decoder") && g_strrstr(klass, "Video"))
        QMetaObject::invokeMethod(static_cast<VideoPlayer *>(self), "log", Qt::QueuedConnection,
                                  Q_ARG(QString, QStringLiteral("Video: Decoder %1").arg(QString::fromUtf8(GST_OBJECT_NAME(f)))));
}

VideoPlayer::VideoPlayer(QObject *parent) : QObject(parent)
{
    m_delayMs = QSettings().value(QStringLiteral("video/delayMs"), 250).toInt();
    m_fill = QSettings().value(QStringLiteral("video/fill"), true).toBool();
    m_busTimer.setInterval(200);
    connect(&m_busTimer, &QTimer::timeout, this, &VideoPlayer::pollBus);
}

VideoPlayer::~VideoPlayer() { stop(); }

static void sourceSetup(GstElement *, GstElement *source, gpointer self)
{
    static_cast<VideoPlayer *>(self)->onSourceSetup(source);
}

static void padAdded(GstElement *decoder, GstPad *pad, gpointer self)
{
    static_cast<VideoPlayer *>(self)->onPadAdded(decoder, pad);
}

// The decoder asks what its neighbour can read before anything is connected to it. Without an
// answer the phone's droidvdec hands out graphics memory, which nobody here can read
// ("not-negotiated", picture source breaks off at once). So the picture bin answers, as playbin does.
static gboolean autoplugQuery(GstElement *, GstPad *, GstElement *el, GstQuery *query, gpointer pictureBin)
{
    if (GST_QUERY_TYPE(query) != GST_QUERY_CAPS) return FALSE;
    GstElementFactory *f = gst_element_get_factory(el);
    if (!f || !gst_element_factory_list_is_type(f, GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO)) return FALSE;
    GstPad *sink = gst_element_get_static_pad(static_cast<GstElement *>(pictureBin), "sink");
    if (!sink) return FALSE;
    const gboolean answered = gst_pad_query(sink, query);
    gst_object_unref(sink);
    return answered;
}

// The HTTP source gets the headers the stream address was made for
// (googlevideo answers 403 to another User-Agent).
void VideoPlayer::onSourceSetup(GstElement *source)
{
    if (m_headers.isEmpty()) return;
    GstStructure *extra = gst_structure_new_empty("extra-headers");
    for (const auto &h : m_headers) {
        if (qstricmp(h.first.constData(), "User-Agent") == 0) { // Qt 5.6: no QByteArray::compare
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(source), "user-agent"))
                g_object_set(source, "user-agent", h.second.constData(), nullptr);
            continue;
        }
        gst_structure_set(extra, h.first.constData(), G_TYPE_STRING, h.second.constData(), nullptr);
    }
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(source), "extra-headers"))
        g_object_set(source, "extra-headers", extra, nullptr);
    gst_structure_free(extra);
}

// Two sources: picture pads go to the picture bin, sound pads to the sound bin,
// anything else (a second track) into a fakesink so nothing stalls.
void VideoPlayer::onPadAdded(GstElement *decoder, GstPad *pad)
{
    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps) caps = gst_pad_query_caps(pad, nullptr);
    const gchar *name = caps && gst_caps_get_size(caps) ? gst_structure_get_name(gst_caps_get_structure(caps, 0)) : "";
    const bool video = g_str_has_prefix(name, "video/"), audio = g_str_has_prefix(name, "audio/");
    if (caps) gst_caps_unref(caps);
    GstElement *target = nullptr;
    if (video && decoder == m_vdec) target = m_vbin;
    else if (audio && decoder != m_vdec) target = m_abin;
    GstPad *sinkPad = target ? gst_element_get_static_pad(target, "sink") : nullptr;
    if (sinkPad && !gst_pad_is_linked(sinkPad) && gst_pad_link(pad, sinkPad) == GST_PAD_LINK_OK) {
        gst_object_unref(sinkPad);
        return;
    }
    if (sinkPad) gst_object_unref(sinkPad);
    GstElement *fake = gst_element_factory_make("fakesink", nullptr);
    if (!fake) return;
    g_object_set(fake, "sync", FALSE, nullptr);
    gst_bin_add(GST_BIN(m_pipe), fake);
    gst_element_sync_state_with_parent(fake);
    GstPad *fp = gst_element_get_static_pad(fake, "sink");
    gst_pad_link(pad, fp);
    gst_object_unref(fp);
}

static GstPadProbeReturn pictureCaps(GstPad *, GstPadProbeInfo *info, gpointer self)
{
    GstEvent *e = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(e) == GST_EVENT_CAPS) {
        GstCaps *caps = nullptr;
        gst_event_parse_caps(e, &caps);
        static_cast<VideoPlayer *>(self)->onPictureCaps(caps);
    }
    return GST_PAD_PROBE_OK;
}

void VideoPlayer::onPictureCaps(GstCaps *caps)
{
    const GstStructure *st = caps && gst_caps_get_size(caps) ? gst_caps_get_structure(caps, 0) : nullptr;
    int w = 0, h = 0, n = 1, d = 1;
    if (!st || !gst_structure_get_int(st, "width", &w) || !gst_structure_get_int(st, "height", &h) || w <= 0 || h <= 0) return;
    if (gst_structure_get_fraction(st, "pixel-aspect-ratio", &n, &d) && n > 0 && d > 0) w = int(qint64(w) * n / d);
    {
        QMutexLocker l(&m_lock);
        m_source = QSize(w, h);
    }
    applySize(w, h);
}

// Scaled once, to exactly the pixels the car screen shows: 854x480 on 800x480 becomes 800x450
// (all of it) or 854x480 (covers the screen, the edges are cut off when drawing).
void VideoPlayer::applySize(int w, int h)
{
    const QSize s = QSize(w, h).scaled(m_screen, m_fill ? Qt::KeepAspectRatioByExpanding : Qt::KeepAspectRatio);
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "width", G_TYPE_INT, qBound(16, s.width() & ~1, 4096), "height", G_TYPE_INT,
                                        qBound(16, s.height() & ~1, 4096), "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, nullptr);
    g_object_set(m_scaleCaps, "caps", caps, nullptr);
    gst_caps_unref(caps);
}

void VideoPlayer::setFill(bool on)
{
    m_fill = on;
    QSettings().setValue(QStringLiteral("video/fill"), on);
    QSize s;
    {
        QMutexLocker l(&m_lock);
        s = m_source;
    }
    if (m_scaleCaps && s.isValid()) applySize(s.width(), s.height());
}

void VideoPlayer::play(const QString &url, const QString &title, const QString &audioUrl,
                       const QList<QPair<QByteArray, QByteArray>> &headers)
{
    stop();
    if (!gst_is_initialized()) gst_init(nullptr, nullptr);
    m_title = title;
    m_headers = headers;
    GError *err = nullptr;
    // Picture: any size in, car screen size BGRx out (applySize), so it is drawn 1:1.
    // qos: too slow for every picture -> leave some out. Without it each late one was still
    // converted and shown, and the picture fell further and further behind the sound.
    GstElement *vbin = gst_parse_bin_from_description(
        "queue max-size-time=3000000000 max-size-bytes=0 max-size-buffers=0 ! videoscale name=vscale add-borders=false "
        "! capsfilter name=vcaps caps=video/x-raw,pixel-aspect-ratio=1/1 ! videoconvert name=vconv ! video/x-raw,format=BGRx "
        "! appsink name=vsink max-buffers=2 drop=true sync=true qos=true max-lateness=100000000", TRUE, &err);
    for (const char *n : {"vscale", "vconv"}) {
        GstElement *e = vbin ? gst_bin_get_by_name(GST_BIN(vbin), n) : nullptr;
        if (!e) continue;
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(e), "n-threads")) g_object_set(e, "n-threads", 2u, nullptr);
        gst_object_unref(e);
    }
    m_lagMs = m_worstLagMs = 0;
    m_firstSerial = m_serial;
    m_startMs = 0;
    m_filled.clear();
    if (audioUrl.isEmpty()) { // one address: playbin does it all
        m_pipe = gst_element_factory_make("playbin", "sailauto-video");
        if (m_pipe && vbin) {
            g_object_set(m_pipe, "video-sink", vbin, nullptr);
            g_object_set(m_pipe, "uri", url.toUtf8().constData(), nullptr);
            gint flags = 0;
            g_object_get(m_pipe, "flags", &flags, nullptr);
            g_object_set(m_pipe, "flags", flags | 0x100, nullptr); // buffering: without it a slow network just stops the picture
            g_signal_connect(m_pipe, "source-setup", G_CALLBACK(sourceSetup), this);
        }
    } else { // picture and sound from two addresses
        m_pipe = gst_pipeline_new("sailauto-video");
        m_abin = gst_parse_bin_from_description(
            "queue max-size-time=3000000000 max-size-bytes=0 max-size-buffers=0 ! audioconvert ! audioresample ! autoaudiosink",
            TRUE, nullptr);
        m_vdec = gst_element_factory_make("uridecodebin", "vsrc");
        GstElement *adec = gst_element_factory_make("uridecodebin", "asrc");
        if (m_pipe && vbin && m_abin && m_vdec && adec) {
            m_vbin = vbin;
            gst_bin_add_many(GST_BIN(m_pipe), m_vdec, adec, vbin, m_abin, nullptr);
            g_signal_connect(m_vdec, "autoplug-query", G_CALLBACK(autoplugQuery), vbin);
            for (GstElement *d : {m_vdec, adec}) {
                g_object_set(d, "uri", (d == m_vdec ? url : audioUrl).toUtf8().constData(), "use-buffering", TRUE, nullptr);
                g_signal_connect(d, "pad-added", G_CALLBACK(padAdded), this);
                g_signal_connect(d, "source-setup", G_CALLBACK(sourceSetup), this);
            }
        } else {
            for (GstElement *e : {m_abin, m_vdec, adec})
                if (e) gst_object_unref(e);
            m_abin = m_vdec = nullptr;
            if (m_pipe) { gst_object_unref(m_pipe); m_pipe = nullptr; }
        }
    }
    if (!m_pipe || !vbin) {
        emit error(QStringLiteral("GStreamer: %1").arg(err ? QString::fromUtf8(err->message) : QStringLiteral("playbin/uridecodebin fehlt")));
        if (err) g_error_free(err);
        if (vbin && !m_pipe) gst_object_unref(vbin);
        if (m_pipe) { gst_object_unref(m_pipe); m_pipe = nullptr; }
        m_vbin = m_abin = m_vdec = nullptr;
        return;
    }
    m_sink = gst_bin_get_by_name(GST_BIN(vbin), "vsink");
    m_scaleCaps = gst_bin_get_by_name(GST_BIN(vbin), "vcaps");
    if (GstElement *scale = gst_bin_get_by_name(GST_BIN(vbin), "vscale")) {
        GstPad *in = gst_element_get_static_pad(scale, "sink");
        gst_pad_add_probe(in, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, pictureCaps, this, nullptr);
        gst_object_unref(in);
        gst_object_unref(scale);
    }
    GstAppSinkCallbacks cb = {};
    cb.new_sample = newSample;
    gst_app_sink_set_callbacks(GST_APP_SINK(m_sink), &cb, this, nullptr);
    applyDelay();
    g_signal_connect(m_pipe, "deep-element-added", G_CALLBACK(elementAdded), this);
    m_decoderLogged = false;
    m_durationMs = 0;
    gst_element_set_state(m_pipe, GST_STATE_PLAYING);
    m_playing = true;
    m_busTimer.start();
    emit log(QStringLiteral("Video: Start%1 (Bild %2 ms später)")
                 .arg(audioUrl.isEmpty() ? QString() : QStringLiteral(", Bild und Ton getrennt"))
                 .arg(m_delayMs));
    emit stateChanged();
}

void VideoPlayer::onSample(GstAppSink *sink)
{
    GstSample *s = gst_app_sink_pull_sample(sink);
    if (!s) return;
    GstBuffer *b = gst_sample_get_buffer(s);
    GstMapInfo map;
    if (b && GST_BUFFER_PTS_IS_VALID(b)) {
        if (GstClock *clock = gst_element_get_clock(GST_ELEMENT(sink))) {
            const qint64 now = qint64(gst_clock_get_time(clock) - gst_element_get_base_time(GST_ELEMENT(sink)));
            const qint64 due = qint64(gst_segment_to_running_time(gst_sample_get_segment(s), GST_FORMAT_TIME, GST_BUFFER_PTS(b)));
            m_lagMs = int((now - due) / GST_MSECOND) - m_delayMs;
            if (m_lagMs > m_worstLagMs) m_worstLagMs = m_lagMs.load();
            gst_object_unref(clock);
        }
    }
    if (b && gst_buffer_map(b, &map, GST_MAP_READ)) {
        int w = 0, h = 0;
        if (GstCaps *caps = gst_sample_get_caps(s)) {
            gst_structure_get_int(gst_caps_get_structure(caps, 0), "width", &w);
            gst_structure_get_int(gst_caps_get_structure(caps, 0), "height", &h);
        }
        if (w > 0 && h > 0 && map.size >= size_t(w) * h * 4) {
            QImage img(map.data, w, h, w * 4, QImage::Format_RGB32);
            QMutexLocker l(&m_lock);
            m_frame = img.copy();
            ++m_serial;
        }
        gst_buffer_unmap(b, &map);
    }
    gst_sample_unref(s);
}

QImage VideoPlayer::frame() const
{
    QMutexLocker l(&m_lock);
    return m_frame;
}

void VideoPlayer::pause()
{
    if (!m_pipe) return;
    gst_element_set_state(m_pipe, GST_STATE_PAUSED);
    m_playing = false;
    emit stateChanged();
}

void VideoPlayer::resume()
{
    if (!m_pipe) return;
    gst_element_set_state(m_pipe, GST_STATE_PLAYING);
    m_playing = true;
    emit stateChanged();
}

void VideoPlayer::seekBy(int seconds)
{
    if (m_pipe) seekTo(positionMs() + seconds * 1000);
}

void VideoPlayer::seekTo(qint64 ms)
{
    if (!m_pipe) return;
    qint64 to = qMax<qint64>(0, ms);
    if (m_durationMs > 0) to = qMin(to, m_durationMs - 1000);
    gst_element_seek_simple(m_pipe, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), to * GST_MSECOND);
}

qint64 VideoPlayer::positionMs() const
{
    gint64 pos = 0;
    if (m_startMs > 0) return m_startMs;
    if (m_pipe && gst_element_query_position(m_pipe, GST_FORMAT_TIME, &pos)) return pos / GST_MSECOND;
    return 0;
}

void VideoPlayer::setDelayMs(int ms)
{
    m_delayMs = qBound(0, ms, 1500);
    QSettings().setValue(QStringLiteral("video/delayMs"), m_delayMs);
    applyDelay();
}

void VideoPlayer::applyDelay()
{
    if (!m_pipe || !m_sink) return;
    const gint64 ns = gint64(m_delayMs) * GST_MSECOND;
    // playbin sets the offset of its picture sink itself, from this
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(m_pipe), "av-offset")) g_object_set(m_pipe, "av-offset", ns, nullptr);
    else g_object_set(m_sink, "ts-offset", ns, nullptr);
}

void VideoPlayer::stop()
{
    m_busTimer.stop();
    if (m_pipe) {
        if (m_serial > m_firstSerial) emit log(QStringLiteral("Video: %1 Bilder %2x%3, höchstens %4 ms hinter dem Ton, zuletzt %5 ms")
                                               .arg(m_serial - m_firstSerial).arg(m_frame.width()).arg(m_frame.height()).arg(m_worstLagMs.load()).arg(m_lagMs.load()));
        gst_element_set_state(m_pipe, GST_STATE_NULL);
        if (m_sink) gst_object_unref(m_sink);
        if (m_scaleCaps) gst_object_unref(m_scaleCaps);
        gst_object_unref(m_pipe);
    }
    m_pipe = nullptr;
    m_sink = m_scaleCaps = nullptr;
    m_source = QSize();
    m_vbin = m_abin = m_vdec = nullptr; // owned by the pipeline
    const bool was = m_playing;
    m_playing = false;
    m_buffering = false;
    {
        QMutexLocker l(&m_lock);
        m_frame = QImage();
    }
    if (was) emit stateChanged();
}

void VideoPlayer::pollBus()
{
    if (!m_pipe) return;
    GstBus *bus = gst_element_get_bus(m_pipe);
    while (GstMessage *msg = gst_bus_pop(bus)) {
        switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_EOS:
            gst_message_unref(msg);
            gst_object_unref(bus);
            emit log(QStringLiteral("Video: Ende"));
            stop();
            emit finished();
            return;
        case GST_MESSAGE_ERROR: {
            GError *err = nullptr;
            gchar *debug = nullptr;
            gst_message_parse_error(msg, &err, &debug);
            const QString text = err ? QString::fromUtf8(err->message) : QStringLiteral("unbekannt");
            if (err) g_error_free(err);
            // "reason not-negotiated", "error 0x… from android codec": last line only, never an address
            QString why = QString::fromUtf8(debug).trimmed().section(QLatin1Char('\n'), -1).left(120);
            g_free(debug);
            if (why.contains(QStringLiteral("://")) || why.startsWith(QLatin1Char('/'))) why.clear();
            const QString who = QString::fromUtf8(GST_MESSAGE_SRC_NAME(msg));
            // which part broke: picture or sound source (the element names, never the address)
            for (GstObject *o = GST_MESSAGE_SRC(msg); o; o = GST_OBJECT_PARENT(o)) {
                const char *n = GST_OBJECT_NAME(o);
                if (n && (qstrcmp(n, "vsrc") == 0 || qstrcmp(n, "asrc") == 0)) {
                    emit log(QStringLiteral("Video: Fehler kommt vom %1").arg(qstrcmp(n, "vsrc") == 0 ? QStringLiteral("Bild-Stream") : QStringLiteral("Ton-Stream")));
                    break;
                }
            }
            gst_message_unref(msg);
            gst_object_unref(bus);
            emit log(QStringLiteral("Video: Fehler (%1) in %2%3").arg(text, who, why.isEmpty() ? QString() : QStringLiteral(": ") + why));
            stop();
            emit error(text);
            return;
        }
        case GST_MESSAGE_ASYNC_DONE: // loaded far enough to jump
            if (m_startMs > 0) {
                const qint64 to = m_startMs;
                m_startMs = 0;
                seekTo(to);
            }
            break;
        case GST_MESSAGE_BUFFERING: {
            gint pct = 100;
            gst_message_parse_buffering(msg, &pct);
            // picture and sound fill up on their own: go on when both are full, not the first
            m_filled.insert(GST_MESSAGE_SRC(msg), pct);
            bool b = false;
            for (int p : m_filled) b = b || p < 100;
            if (b != m_buffering) {
                m_buffering = b;
                // network streams: wait while the buffer fills
                if (m_playing) gst_element_set_state(m_pipe, b ? GST_STATE_PAUSED : GST_STATE_PLAYING);
                emit stateChanged();
            }
            break;
        }
        default:
            break;
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
    gint64 dur = 0;
    if (m_durationMs <= 0 && gst_element_query_duration(m_pipe, GST_FORMAT_TIME, &dur) && dur > 0) m_durationMs = dur / GST_MSECOND;
}
