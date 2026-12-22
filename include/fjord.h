/*
 * Fjord — native desktop windows with a retained, CPU-writable framebuffer.
 * C17, UTF-8, one UI thread. No platform headers or main() replacement.
 */
#ifndef FJORD_H
#define FJORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(FJORD_SHARED)
# ifdef FJORD_BUILD
#  define FJ_API __declspec(dllexport)
# else
#  define FJ_API __declspec(dllimport)
# endif
#elif defined(__GNUC__) && defined(FJORD_SHARED)
# define FJ_API __attribute__((visibility("default")))
#else
# define FJ_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define FJ_VERSION_MAJOR 0
#define FJ_VERSION_MINOR 1
#define FJ_VERSION_PATCH 0

typedef struct fj_app fj_app;
typedef struct fj_window fj_window;
typedef struct fj_rect { int x, y, w, h; } fj_rect;
typedef struct fj_size {
    int width, height;             /* client area in window units */
    int pixel_width, pixel_height; /* actual framebuffer dimensions */
    float scale;                   /* recommended UI scale, including DPI */
} fj_size;

typedef enum fj_backend {
    FJ_AUTO, FJ_WIN32, FJ_COCOA, FJ_X11, FJ_WAYLAND, FJ_MEMORY
} fj_backend;

typedef enum fj_hit {
    FJ_CLIENT, FJ_DRAG, FJ_TOP, FJ_BOTTOM, FJ_LEFT, FJ_RIGHT,
    FJ_TOP_LEFT, FJ_TOP_RIGHT, FJ_BOTTOM_LEFT, FJ_BOTTOM_RIGHT
} fj_hit;

typedef enum fj_cursor {
    FJ_ARROW, FJ_IBEAM, FJ_HAND, FJ_CROSSHAIR, FJ_RESIZE_EW, FJ_RESIZE_NS,
    FJ_RESIZE_NWSE, FJ_RESIZE_NESW
} fj_cursor;

typedef enum fj_state { FJ_NORMAL, FJ_MAXIMIZED, FJ_MINIMIZED } fj_state;

enum {
    FJ_BORDERLESS = 1u << 0, FJ_FIXED_SIZE = 1u << 1,
    FJ_HIDDEN = 1u << 2, FJ_START_MAXIMIZED = 1u << 3
};

typedef struct fj_window_desc {
    const char *title;
    int width, height;
    int min_width, min_height;
    unsigned flags;
    void *user;
    /* Optional. Hit testing receives pixel coordinates. Do not pump events
       or destroy windows inside callbacks. live_resize may draw and present. */
    fj_hit (*hit_test)(fj_window *, int x, int y, void *user);
    void (*live_resize)(fj_window *, void *user);
} fj_window_desc;

/* Open on the main thread. Keep one app alive at a time. FJ_AUTO never
   silently selects FJ_MEMORY. Pass e.g. "org.example.Editor" or NULL. */
FJ_API fj_app *fj_open(fj_backend backend, const char *app_id);
FJ_API void fj_close(fj_app *app); /* destroys remaining windows */
FJ_API fj_backend fj_driver(const fj_app *app);
FJ_API const char *fj_error(void); /* last failure on the calling thread */
FJ_API uint64_t fj_time_ns(void);  /* monotonic; callable from any thread */
FJ_API fj_window *fj_create(fj_app *app, const fj_window_desc *desc);
FJ_API void fj_destroy(fj_window *window);
FJ_API void *fj_user(const fj_window *window);
FJ_API fj_size fj_get_size(const fj_window *window);
FJ_API fj_state fj_get_state(const fj_window *window);
/* Size and state changes are requests. Observe FJ_RESIZE and FJ_STATE
   for the actual result. A fixed-size window rejects size changes. */
FJ_API bool fj_set_size(fj_window *window, int width, int height);
FJ_API bool fj_set_title(fj_window *window, const char *title);
FJ_API void fj_set_state(fj_window *window, fj_state state);
FJ_API void fj_show(fj_window *window, bool visible);
FJ_API void fj_set_cursor(fj_window *window, fj_cursor cursor);
/* Request capture during a pointer press and release it on button-up.
   Cancel any pending drag on FJ_FOCUS_OUT or FJ_CAPTURE_LOST. */
FJ_API bool fj_capture(fj_window *window, bool capture);
FJ_API void fj_set_text_rect(fj_window *window, fj_rect caret);

/* Borrowed native objects. Win32: HWND; Cocoa: NSWindow*; X11: xcb_window_t
   and xcb_connection_t*; Wayland: wl_surface* and wl_display*. Do not take
   ownership or dispatch the connection independently. */
typedef struct fj_native { uintptr_t window; void *display; } fj_native;
FJ_API fj_native fj_get_native(const fj_window *window);

/* Packed 32-bit words, top left origin. pitch is bytes per row. Window
   surfaces are opaque 0xXXRRGGBB. Images use straight alpha 0xAARRGGBB. */
typedef struct fj_surface {
    uint32_t *pixels;
    int w, h, pitch;
    fj_rect clip;
} fj_surface;

/* Get a writable view of the last frame, initially black. Finish drawing
   with fj_present before pumping events or resizing. Reacquire each frame;
   the address can change. Paint the whole frame after a resize. */
FJ_API fj_surface *fj_frame(fj_window *window);
/* count == 0 presents the whole frame. Otherwise include all changed pixels.
   Rectangles are clipped to the framebuffer. Submission is asynchronous. */
FJ_API bool fj_present(fj_window *window, const fj_rect *damage, size_t count);
FJ_API bool fj_set_icon(fj_window *window, const fj_surface *icon);

/* Optional CPU drawing helpers. They also work on caller-owned surfaces.
   Initialize clip to {0,0,w,h}. Colors are RGB. Blits composite over opaque
   destinations; use 0xffffff for untinted images. No overlapping blits. */
typedef enum fj_filter { FJ_NEAREST, FJ_LINEAR } fj_filter;
FJ_API fj_surface *fj_surface_new(int width, int height);
FJ_API void fj_surface_free(fj_surface *surface); /* only for fj_surface_new */
FJ_API void fj_clip(fj_surface *surface, const fj_rect *rect); /* NULL resets */
FJ_API bool fj_intersect(fj_rect a, fj_rect b, fj_rect *result);
FJ_API void fj_fill(fj_surface *surface, fj_rect rect, uint32_t rgb);
FJ_API void fj_line(fj_surface *surface, int x0, int y0, int x1, int y1, uint32_t rgb);
FJ_API void fj_blit(fj_surface *dst, fj_rect to, const fj_surface *src,
                    const fj_rect *from, uint32_t tint, fj_filter filter);

/* Physical keys use USB HID keyboard usage IDs. The logical key is the
   unshifted Unicode scalar or FJ_SPECIAL(scan). Use FJ_TEXT for typing. */
typedef enum fj_scan {
    FJ_SCAN_UNKNOWN = 0, FJ_SCAN_A = 4, FJ_SCAN_B, FJ_SCAN_C, FJ_SCAN_D,
    FJ_SCAN_E, FJ_SCAN_F, FJ_SCAN_G, FJ_SCAN_H, FJ_SCAN_I, FJ_SCAN_J,
    FJ_SCAN_K, FJ_SCAN_L, FJ_SCAN_M, FJ_SCAN_N, FJ_SCAN_O, FJ_SCAN_P,
    FJ_SCAN_Q, FJ_SCAN_R, FJ_SCAN_S, FJ_SCAN_T, FJ_SCAN_U, FJ_SCAN_V,
    FJ_SCAN_W, FJ_SCAN_X, FJ_SCAN_Y, FJ_SCAN_Z,
    FJ_SCAN_1, FJ_SCAN_2, FJ_SCAN_3, FJ_SCAN_4, FJ_SCAN_5, FJ_SCAN_6,
    FJ_SCAN_7, FJ_SCAN_8, FJ_SCAN_9, FJ_SCAN_0,
    FJ_SCAN_ENTER, FJ_SCAN_ESCAPE, FJ_SCAN_BACKSPACE, FJ_SCAN_TAB, FJ_SCAN_SPACE,
    FJ_SCAN_MINUS, FJ_SCAN_EQUALS, FJ_SCAN_LEFTBRACKET, FJ_SCAN_RIGHTBRACKET,
    FJ_SCAN_BACKSLASH, FJ_SCAN_NONUSHASH, FJ_SCAN_SEMICOLON, FJ_SCAN_APOSTROPHE,
    FJ_SCAN_GRAVE, FJ_SCAN_COMMA, FJ_SCAN_PERIOD, FJ_SCAN_SLASH, FJ_SCAN_CAPSLOCK,
    FJ_SCAN_F1, FJ_SCAN_F2, FJ_SCAN_F3, FJ_SCAN_F4, FJ_SCAN_F5, FJ_SCAN_F6,
    FJ_SCAN_F7, FJ_SCAN_F8, FJ_SCAN_F9, FJ_SCAN_F10, FJ_SCAN_F11, FJ_SCAN_F12,
    FJ_SCAN_PRINTSCREEN, FJ_SCAN_SCROLLLOCK, FJ_SCAN_PAUSE, FJ_SCAN_INSERT,
    FJ_SCAN_HOME, FJ_SCAN_PAGEUP, FJ_SCAN_DELETE, FJ_SCAN_END, FJ_SCAN_PAGEDOWN,
    FJ_SCAN_RIGHT, FJ_SCAN_LEFT, FJ_SCAN_DOWN, FJ_SCAN_UP, FJ_SCAN_NUMLOCK,
    FJ_SCAN_KP_DIVIDE, FJ_SCAN_KP_MULTIPLY, FJ_SCAN_KP_MINUS, FJ_SCAN_KP_PLUS,
    FJ_SCAN_KP_ENTER, FJ_SCAN_KP_1, FJ_SCAN_KP_2, FJ_SCAN_KP_3, FJ_SCAN_KP_4,
    FJ_SCAN_KP_5, FJ_SCAN_KP_6, FJ_SCAN_KP_7, FJ_SCAN_KP_8, FJ_SCAN_KP_9,
    FJ_SCAN_KP_0, FJ_SCAN_KP_PERIOD, FJ_SCAN_NONUSBACKSLASH, FJ_SCAN_MENU,
    FJ_SCAN_POWER, FJ_SCAN_KP_EQUALS,
    FJ_SCAN_F13, FJ_SCAN_F14, FJ_SCAN_F15, FJ_SCAN_F16, FJ_SCAN_F17, FJ_SCAN_F18,
    FJ_SCAN_F19, FJ_SCAN_F20, FJ_SCAN_F21, FJ_SCAN_F22, FJ_SCAN_F23, FJ_SCAN_F24,
    FJ_SCAN_LCTRL = 224, FJ_SCAN_LSHIFT, FJ_SCAN_LALT, FJ_SCAN_LSUPER,
    FJ_SCAN_RCTRL, FJ_SCAN_RSHIFT, FJ_SCAN_RALT, FJ_SCAN_RSUPER,
    FJ_SCAN_COUNT = 256
} fj_scan;

#define FJ_SPECIAL(scan) (0x110000u + (unsigned)(scan))
typedef uint32_t fj_key;
typedef uint16_t fj_mod;
enum {
    FJ_LCTRL = 1, FJ_LSHIFT = 2, FJ_LALT = 4, FJ_LSUPER = 8,
    FJ_RCTRL = 16, FJ_RSHIFT = 32, FJ_RALT = 64, FJ_RSUPER = 128,
    FJ_CTRL = FJ_LCTRL | FJ_RCTRL, FJ_SHIFT = FJ_LSHIFT | FJ_RSHIFT,
    FJ_ALT = FJ_LALT | FJ_RALT, FJ_SUPER = FJ_LSUPER | FJ_RSUPER,
    FJ_CAPS = 256, FJ_NUM = 512, FJ_ALTGR = 1024
};
typedef struct fj_key_event {
    fj_scan scan;
    fj_key key, symbol; /* base key and translated key with modifiers */
    fj_mod mods;
    bool down, repeat;
} fj_key_event;

typedef enum fj_event_type {
    FJ_NONE, FJ_CLOSE, FJ_RESIZE, FJ_EXPOSE, FJ_STATE, FJ_FOCUS_IN, FJ_FOCUS_OUT,
    FJ_KEY_DOWN, FJ_KEY_UP, FJ_TEXT, FJ_EDIT,
    FJ_MOUSE_MOVE, FJ_MOUSE_DOWN, FJ_MOUSE_UP, FJ_WHEEL, FJ_MOUSE_LEAVE,
    FJ_CAPTURE_LOST, FJ_CLIPBOARD, FJ_WAKE
} fj_event_type;
enum { FJ_BUTTON_LEFT = 1, FJ_BUTTON_MIDDLE = 2, FJ_BUTTON_RIGHT = 3 };
#define FJ_BUTTON_MASK(n) (1u << ((n) - 1))

typedef struct fj_event {
    fj_event_type type;
    fj_window *window; /* NULL for FJ_WAKE */
    uint64_t time_ns;
    fj_mod mods;
    union {
        fj_size size;
        fj_state state;
        fj_key_event key;
        char text[32]; /* UTF-8; long commits split at scalar boundaries */
        struct {
            int x, y; /* pixels; may be outside the window during a drag */
            unsigned buttons, button, clicks;
            float dx, dy; /* wheel steps; positive right/up */
        } mouse;
        struct {
            const char *text; /* borrowed until the next poll/wait; NULL on failure */
            size_t length;
            bool image; /* image offered instead of text */
        } clipboard;
    };
} fj_event;

/* 1 = event, 0 = timeout, -1 = failure. Negative timeout waits indefinitely.
   FJ_CLOSE is a request: the application decides when to call fj_destroy. */
FJ_API int fj_wait(fj_app *app, fj_event *event, int timeout_ms);
FJ_API int fj_poll(fj_app *app, fj_event *event);
/* Worker-safe. Wakes coalesce. Join producers before fj_close. */
FJ_API bool fj_wake(fj_app *app);
FJ_API bool fj_clipboard_set(fj_app *app, const char *text);
/* One pending read per app. On success an FJ_CLIPBOARD event follows
   unless the requesting window is destroyed. Pump events to serve other
   clients and to receive the result. UTF-8 transfers are limited to 16 MiB. */
FJ_API bool fj_clipboard_request(fj_window *window);
FJ_API fj_key fj_key_from_name(const char *name); /* zero if unknown */
/* Next returns zero at NUL or end of input. Pass NULL for remaining to
   read a NUL-terminated string. A malformed byte consumes one byte and
   returns U+FFFD. Encode writes 1..4 bytes, without a terminating NUL. */
FJ_API uint32_t fj_utf8_next(const char **text, size_t *remaining);
FJ_API size_t fj_utf8_encode(uint32_t scalar, char out[4]);

#ifdef __cplusplus
}
#endif
#endif
