#ifndef FJ_INTERNAL_H
#define FJ_INTERNAL_H

#include "fjord.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define FJ_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define FJ_NS_MS UINT64_C(1000000)
#define FJ_CLIP_LIMIT (16u * 1024 * 1024)
#define FJ_MAX_DIM 32767

/* Front is the most recently submitted image, including a deferred submit.
   Stale lists are in buffer pixels, never logical window coordinates. */
typedef struct fj_damage {
    fj_rect rect[16];
    unsigned count;
} fj_damage;

typedef struct fj_slot {
    fj_surface surface;
    fj_damage stale;
    bool busy;
    uintptr_t handle;
    fj_window *owner;
} fj_slot;

typedef struct fj_ops {
    fj_backend driver;
    bool (*open)(fj_app *);
    void (*close)(fj_app *);
    bool (*pump)(fj_app *, int);
    bool (*create)(fj_window *, const char *);
    void (*destroy)(fj_window *);
    bool (*title)(fj_window *, const char *);
    bool (*size)(fj_window *, int, int);
    void (*state)(fj_window *, fj_state);
    void (*show)(fj_window *, bool);
    void (*cursor)(fj_window *);
    bool (*capture)(fj_window *, bool);
    void (*text_rect)(fj_window *);
    bool (*icon)(fj_window *, const fj_surface *);
    bool (*allocate)(fj_window *, fj_slot *, size_t);
    void (*release)(fj_slot *);
    bool (*submit)(fj_window *, fj_slot *, const fj_damage *);
    bool (*copy)(fj_app *, const char *);
    bool (*paste)(fj_app *);
    void (*cancel_paste)(fj_app *);
} fj_ops;

struct fj_app {
    const fj_ops *ops;
    void *platform;
    char *id;
    fj_window *windows;
    fj_event *events;
    size_t capacity, head, count;
    bool failed;
    fj_window *paste_window;
    uint64_t paste_deadline, trim_deadline;
    char *queued_text, *delivered, *local_text;
#ifdef _WIN32
    void *signal;
#else
    int reader, writer;
#endif
};

struct fj_window {
    fj_app *app;
    fj_window *next;
    void *platform;
    fj_native native;
    fj_window_desc desc;
    fj_size size;
    fj_state state;
    fj_cursor cursor;
    fj_rect caret;
    fj_mod mods;
    unsigned buttons, clicks, last_button;
    int mouse_x, mouse_y, click_x, click_y;
    uint64_t click_time;
    bool visible, focused, captured, ready, resizing;
    /* Buffers are lazy. A compositor can retain the visible frame plus a
       pending frame. A third commit can supersede the pending one before
       the next refresh. The final slot is a writable fallback on stalls. */
    bool async, configured, invalid;
    fj_slot buffers[4], *front, *drawing;
    fj_damage pending;
};

extern const fj_ops fj_win32_ops, fj_cocoa_ops, fj_x11_ops, fj_wayland_ops;

bool fj_fail(const char *format, ...);
char *fj_strdup(const char *text);
bool fj_valid_utf8(const char *text);
bool fj_extent(int w, int h, size_t *bytes);
bool fj_valid_surface(const fj_surface *s);
void fj_add_damage(fj_damage *d, fj_rect r);
void fj_release_buffers(fj_window *w);
void fj_trim_buffers(fj_window *w);
bool fj_submit(fj_window *w);
void fj_available(fj_slot *slot);

bool fj_emit(fj_app *a, fj_event ev);
void fj_notify(fj_window *w, fj_event_type type);
void fj_resize(fj_window *w, fj_size size);
void fj_live_resize(fj_window *w);
void fj_state_changed(fj_window *w, fj_state state);
void fj_focus(fj_window *w, bool focused);
void fj_lost_capture(fj_window *w);
fj_hit fj_hit_at(fj_window *w, int x, int y);
fj_cursor fj_pointer_cursor(fj_window *w);
void fj_mouse(fj_window *w, fj_event_type type, int x, int y, unsigned button, float dx, float dy);
void fj_keyboard(fj_window *w, fj_key_event key);
void fj_text(fj_window *w, fj_event_type type, const char *text);
fj_key fj_us_key(fj_scan scan, fj_mod mods);
fj_scan fj_pc_scan(unsigned code);
void fj_clipboard_done(fj_app *a, char *owned, bool image);

bool fj_signal_open(fj_app *a);
void fj_signal_close(fj_app *a);
bool fj_signal_wait(fj_app *a, int ms);
int fj_remaining(uint64_t deadline);

#endif
