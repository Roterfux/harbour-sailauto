// Stand-in for the phone's hardware decoder in the self-test of the video player. It chooses its
// output the way droidvdec does (gst-droid, gst_droidvdec_set_format): it asks its neighbour, and
// hands out buffers in graphics memory as soon as those are not ruled out. Nobody without the
// graphics chip can read them. The picture itself is plain grey.
#include <gst/video/gstvideodecoder.h>

namespace {
const int kW = 320, kH = 180; // as tests/bild.mp4
#define DROID_MEMORY "memory:DroidMediaQueueBuffer"
bool graphicsMemory = false;

// --- memory that takes readMs to read: a phone that is too slow for the picture
int readMs = 0;
struct SlowMemory { GstMemory mem; guint8 *data; bool filled; };
struct SlowAllocator { GstAllocator parent; };
struct SlowAllocatorClass { GstAllocatorClass parent; };
G_DEFINE_TYPE(SlowAllocator, slow_allocator, GST_TYPE_ALLOCATOR)
GstMemory *slowAlloc(GstAllocator *a, gsize size, GstAllocationParams *)
{
    SlowMemory *m = g_new0(SlowMemory, 1);
    m->data = static_cast<guint8 *>(g_malloc(size));
    gst_memory_init(GST_MEMORY_CAST(m), GST_MEMORY_FLAG_NO_SHARE, a, nullptr, size, 0, 0, size);
    return GST_MEMORY_CAST(m);
}
void slowFree(GstAllocator *, GstMemory *m) { g_free(reinterpret_cast<SlowMemory *>(m)->data); g_free(m); }
gpointer slowMap(GstMemory *mem, gsize, GstMapFlags f)
{
    SlowMemory *m = reinterpret_cast<SlowMemory *>(mem);
    if (f & GST_MAP_WRITE) m->filled = true;
    else if (m->filled) g_usleep(gulong(readMs) * 1000);
    return m->data;
}
void slowUnmap(GstMemory *) {}
void slow_allocator_class_init(SlowAllocatorClass *c) { GST_ALLOCATOR_CLASS(c)->alloc = slowAlloc; GST_ALLOCATOR_CLASS(c)->free = slowFree; }
void slow_allocator_init(SlowAllocator *a)
{
    GST_ALLOCATOR(a)->mem_type = "SailTestSlow";
    GST_ALLOCATOR(a)->mem_map = slowMap;
    GST_ALLOCATOR(a)->mem_unmap = slowUnmap;
    GST_OBJECT_FLAG_SET(a, GST_ALLOCATOR_FLAG_CUSTOM_ALLOC);
}

struct TestDec { GstVideoDecoder parent; };
struct TestDecClass { GstVideoDecoderClass parent; };
GstStaticPadTemplate decSink = GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-h264, stream-format=avc, alignment=au"));
GstStaticPadTemplate decSrc = GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS(GST_VIDEO_CAPS_MAKE_WITH_FEATURES(DROID_MEMORY, "{ YV12, NV12 }") ";" GST_VIDEO_CAPS_MAKE("I420")));
G_DEFINE_TYPE(TestDec, test_dec, GST_TYPE_VIDEO_DECODER)

gboolean decSetFormat(GstVideoDecoder *d, GstVideoCodecState *in)
{
    GstPad *src = GST_VIDEO_DECODER_SRC_PAD(d);
    GstCaps *mine = gst_pad_get_pad_template_caps(src), *peer = gst_pad_peer_query_caps(src, mine);
    gst_caps_unref(mine);
    graphicsMemory = false;
    for (guint i = 0; i < gst_caps_get_size(peer); ++i)
        if (gst_caps_features_contains(gst_caps_get_features(peer, i), DROID_MEMORY)) graphicsMemory = true;
    const bool none = gst_caps_is_empty(peer);
    gst_caps_unref(peer);
    if (none) return FALSE;
    GstVideoCodecState *out = gst_video_decoder_set_output_state(d, graphicsMemory ? GST_VIDEO_FORMAT_YV12 : GST_VIDEO_FORMAT_I420, kW, kH, in);
    out->caps = gst_video_info_to_caps(&out->info);
    if (graphicsMemory) gst_caps_set_features(out->caps, 0, gst_caps_features_new(DROID_MEMORY, nullptr));
    gst_video_codec_state_unref(out);
    return gst_video_decoder_negotiate(d);
}
GstFlowReturn decFrame(GstVideoDecoder *d, GstVideoCodecFrame *f)
{
    if (readMs > 0) {
        static GstAllocator *slow = GST_ALLOCATOR(g_object_new(slow_allocator_get_type(), nullptr));
        f->output_buffer = gst_buffer_new_allocate(slow, kW * kH * 3 / 2, nullptr);
    } else {
        const GstFlowReturn r = gst_video_decoder_allocate_output_frame(d, f);
        if (r != GST_FLOW_OK) return r;
    }
    gst_buffer_memset(f->output_buffer, 0, 200, gst_buffer_get_size(f->output_buffer));
    GST_VIDEO_CODEC_FRAME_SET_SYNC_POINT(f);
    return gst_video_decoder_finish_frame(d, f);
}
void test_dec_init(TestDec *d) { gst_video_decoder_set_packetized(GST_VIDEO_DECODER(d), TRUE); }
void test_dec_class_init(TestDecClass *c)
{
    GstElementClass *e = GST_ELEMENT_CLASS(c);
    gst_element_class_set_static_metadata(e, "test decoder", "Codec/Decoder/Video/Hardware", "self-test", "SailAuto");
    gst_element_class_add_static_pad_template(e, &decSink);
    gst_element_class_add_static_pad_template(e, &decSrc);
    GST_VIDEO_DECODER_CLASS(c)->set_format = decSetFormat;
    GST_VIDEO_DECODER_CLASS(c)->handle_frame = decFrame;
}
} // namespace

void registerFakeCodec()
{
    gst_init(nullptr, nullptr);
    gst_element_register(nullptr, "sailtestdec", GST_RANK_PRIMARY + 100, test_dec_get_type());
}
void fakeCodecReadMs(int ms) { readMs = ms; }
bool fakeCodecUsedGraphicsMemory() { return graphicsMemory; }
