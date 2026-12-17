/*
 * Live integration test for the GNOME/Mutter backend.
 *
 * Must run inside a GNOME session (tests/ubuntu/run-in-gnome-headless.sh
 * provides a private headless one). Exercises, against the real compositor:
 *   - DisplayConfig enumeration
 *   - ScreenCast RecordMonitor + PipeWire frame delivery (+ settle re-emit)
 *   - RemoteDesktop pointer / keyboard injection (accepted by Mutter)
 *   - Clipboard round trip through the RemoteDesktop session
 *   - Virtual monitor creation at a requested size, enumeration, removal
 *
 * Exit 77 (ctest "skipped") when Mutter is not on the session bus.
 */
#include "gnome/tr_mutter.h"
#include "capture/tr_pw_video.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); g_fail++; } else { printf("ok - "); \
    printf(__VA_ARGS__); putchar('\n'); } } while (0)

typedef struct {
    atomic_int frames;
    atomic_int settles;
    atomic_int w, h;
    atomic_uint fmt;
} sink_t;

static void on_frame(const tr_frame_t *f, void *ud) {
    sink_t *s = (sink_t *)ud;
    if (f->is_settle) atomic_fetch_add(&s->settles, 1);
    else atomic_fetch_add(&s->frames, 1);
    atomic_store(&s->w, (int)f->width);
    atomic_store(&s->h, (int)f->height);
    atomic_store(&s->fmt, f->drm_format);
    /* Touch the pixels: catches mapping bugs under ASan. */
    volatile uint8_t acc = 0;
    for (size_t i = 0; i < f->shm_size; i += 4096) acc ^= f->shm_data[i];
    (void)acc;
}

static int wait_frames(sink_t *s, int n, int ms) {
    for (int i = 0; i < ms / 10 && atomic_load(&s->frames) < n; i++) usleep(10000);
    return atomic_load(&s->frames);
}

int main(void) {
    if (!tr_mutter_available()) {
        printf("SKIP: org.gnome.Mutter.RemoteDesktop not on session bus\n");
        return 77;
    }

    tr_display_t d[8];
    int n = tr_mutter_list_displays(d, 8);
    CHECK(n >= 1, "list_displays returned %d", n);
    if (n < 1) return 1;
    printf("# display %s '%s' %dx%d@%d scale %.2f primary %d\n", d[0].id, d[0].name,
           d[0].width, d[0].height, d[0].refresh_hz, d[0].scale, d[0].primary);
    CHECK(d[0].width > 0 && d[0].height > 0, "display has size");

    /* Capture the first monitor. */
    tr_mutter_session_t *s = tr_mutter_session_open(d[0].id, TR_MUTTER_CURSOR_EMBEDDED);
    CHECK(s != NULL, "RecordMonitor session opened");
    if (!s) return 1;
    CHECK(tr_mutter_session_node_id(s) != 0, "PipeWire node id %u", tr_mutter_session_node_id(s));
    int sw = 0, sh = 0;
    tr_mutter_session_stream_size(s, &sw, &sh);
    CHECK(sw == d[0].width && sh == d[0].height, "stream size %dx%d matches monitor", sw, sh);

    sink_t sink;
    memset(&sink, 0, sizeof(sink));
    tr_pw_video_cfg_t cfg = { .node_id = tr_mutter_session_node_id(s), .pw_fd = -1, .target_fps = 60 };
    tr_pw_video_t *v = tr_pw_video_create(&cfg);
    CHECK(v != NULL, "pw_video connected");
    tr_pw_video_set_sink(v, on_frame, &sink);

    /* Mutter only sends on damage: move the pointer to generate frames. */
    for (int i = 0; i < 60 && atomic_load(&sink.frames) < 3; i++) {
        tr_mutter_pointer_abs(s, 100 + (i % 20) * 10, 100 + (i % 7) * 10);
        usleep(30000);
    }
    int got = wait_frames(&sink, 1, 3000);
    CHECK(got >= 1, "received %d frames", got);
    CHECK(atomic_load(&sink.w) == d[0].width && atomic_load(&sink.h) == d[0].height,
          "frame size %dx%d", atomic_load(&sink.w), atomic_load(&sink.h));
    CHECK(atomic_load(&sink.fmt) == 0x34325258u || atomic_load(&sink.fmt) == 0x34325241u,
          "frame format XRGB/ARGB8888 (0x%08x)", atomic_load(&sink.fmt));

    tr_pw_video_request_settle(v);
    for (int i = 0; i < 100 && atomic_load(&sink.settles) < 1; i++) usleep(10000);
    CHECK(atomic_load(&sink.settles) >= 1, "settle re-emitted last frame");

    CHECK(tr_mutter_pointer_button(s, tr_mutter_button_code(0), true) == 0, "button down sent");
    CHECK(tr_mutter_pointer_button(s, tr_mutter_button_code(0), false) == 0, "button up sent");
    CHECK(tr_mutter_pointer_axis_discrete(s, 0, 1) == 0, "wheel sent");
    CHECK(tr_mutter_key_keycode(s, 30 /* KEY_A */, true) == 0, "key down sent");
    CHECK(tr_mutter_key_keycode(s, 30, false) == 0, "key up sent");
    usleep(100000);
    CHECK(!tr_mutter_session_closed(s), "session alive after input");

    /* Clipboard round trip: we own the selection, then read it back. */
    const char *txt = "tailremote clipboard \xe2\x9c\x93";
    CHECK(tr_mutter_clipboard_write(s, "text/plain;charset=utf-8", (const uint8_t *)txt, strlen(txt)) == 0,
          "clipboard write");
    usleep(200000);
    uint8_t *data = NULL;
    size_t len = 0;
    int rr = tr_mutter_clipboard_read(s, "text/plain;charset=utf-8", &data, &len);
    CHECK(rr == 0 && len == strlen(txt) && memcmp(data, txt, len) == 0,
          "clipboard read back (%d, %zu bytes)", rr, len);
    free(data);

    /* External owner: a second RemoteDesktop session owns the selection and
     * Mutter transfers the data to us over a pipe (SelectionTransfer path). */
    tr_mutter_session_t *other = tr_mutter_session_open(d[0].id, TR_MUTTER_CURSOR_HIDDEN);
    CHECK(other != NULL, "second session opened");
    if (other) {
        const char *ext = "external owner text";
        CHECK(tr_mutter_clipboard_write(other, "text/plain;charset=utf-8",
                                        (const uint8_t *)ext, strlen(ext)) == 0, "second session owns selection");
        usleep(300000);
        char mimes[512];
        int mr = tr_mutter_clipboard_mimes(s, mimes, sizeof(mimes));
        CHECK(mr == 0 && strstr(mimes, "text/plain") != NULL, "owner mime types visible: %s", mr == 0 ? mimes : "-");
        data = NULL;
        len = 0;
        rr = tr_mutter_clipboard_read(s, "text/plain;charset=utf-8", &data, &len);
        CHECK(rr == 0 && len == strlen(ext) && memcmp(data, ext, len) == 0,
              "clipboard read from external owner (%d, %zu bytes)", rr, len);
        free(data);
        tr_mutter_session_unref(other);
    }

    tr_pw_video_destroy(v);
    tr_mutter_session_unref(s);

    /* Virtual monitor. */
    CHECK(tr_mutter_virtual_ensure("TAILREMOTE", 1600, 900, 60) == 0, "virtual monitor created");
    n = tr_mutter_list_displays(d, 8);
    int vi = -1;
    for (int i = 0; i < n; i++) if (strcmp(d[i].id, "TAILREMOTE") == 0) vi = i;
    CHECK(vi >= 0, "virtual monitor enumerated (%d displays)", n);
    if (vi >= 0) {
        CHECK(d[vi].width == 1600 && d[vi].height == 900 && d[vi].headless,
              "virtual monitor %dx%d headless=%d", d[vi].width, d[vi].height, d[vi].headless);
    }
    sink_t vs;
    memset(&vs, 0, sizeof(vs));
    CHECK(tr_mutter_virtual_set_sink("TAILREMOTE", on_frame, &vs) == 0, "attach to virtual stream");
    tr_mutter_session_t *vsess = tr_mutter_registry_get("TAILREMOTE");
    CHECK(vsess != NULL, "registry has virtual session");
    for (int i = 0; i < 60 && atomic_load(&vs.frames) < 1; i++) {
        if (vsess) tr_mutter_pointer_abs(vsess, 50 + i * 5, 50);
        tr_mutter_virtual_request_settle("TAILREMOTE");
        usleep(30000);
    }
    CHECK(atomic_load(&vs.frames) + atomic_load(&vs.settles) >= 1, "virtual frames %d settles %d",
          atomic_load(&vs.frames), atomic_load(&vs.settles));
    tr_mutter_session_unref(vsess);

    /* Resize = recreate at new size. */
    CHECK(tr_mutter_virtual_ensure("TAILREMOTE", 1280, 800, 60) == 0, "virtual monitor resized");
    n = tr_mutter_list_displays(d, 8);
    vi = -1;
    for (int i = 0; i < n; i++) if (strcmp(d[i].id, "TAILREMOTE") == 0) vi = i;
    CHECK(vi >= 0 && d[vi].width == 1280 && d[vi].height == 800, "resized enumerated");

    CHECK(tr_mutter_virtual_remove("TAILREMOTE") == 0, "virtual monitor removed");
    usleep(300000);
    n = tr_mutter_list_displays(d, 8);
    vi = -1;
    for (int i = 0; i < n; i++) if (strcmp(d[i].id, "TAILREMOTE") == 0) vi = i;
    CHECK(vi < 0, "virtual monitor gone after remove (%d displays)", n);
    CHECK(tr_mutter_virtual_remove("TAILREMOTE") != 0, "double remove rejected");

    printf("%s (%d failures)\n", g_fail ? "FAILED" : "PASSED", g_fail);
    return g_fail ? 1 : 0;
}
