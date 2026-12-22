#include "internal.h"
#include <stdarg.h>
#include <stdio.h>

#if defined(_MSC_VER)
static __declspec(thread) char error_text[256];
#else
static _Thread_local char error_text[256];
#endif

bool fj_fail(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(error_text, sizeof(error_text), format, args);
    va_end(args);
    return false;
}

const char *fj_error(void) { return error_text; }

char *fj_strdup(const char *text)
{
    size_t bytes = strlen(text) + 1;
    char *copy = malloc(bytes);
    if (copy) memcpy(copy, text, bytes);
    else fj_fail("Out of memory");
    return copy;
}

static const fj_ops memory_ops = { .driver = FJ_MEMORY, .pump = fj_signal_wait };

static const fj_ops *platform(fj_backend driver)
{
    if (driver == FJ_MEMORY) return &memory_ops;
#if defined(FJ_MEMORY_ONLY)
    (void)driver;
#elif defined(_WIN32)
    if (driver == FJ_AUTO || driver == FJ_WIN32) return &fj_win32_ops;
#elif defined(__APPLE__)
    if (driver == FJ_AUTO || driver == FJ_COCOA) return &fj_cocoa_ops;
#else
#ifdef FJ_HAS_WAYLAND
    if (driver == FJ_WAYLAND || (driver == FJ_AUTO &&
        (getenv("WAYLAND_DISPLAY") || getenv("WAYLAND_SOCKET")))) return &fj_wayland_ops;
#endif
#ifdef FJ_HAS_X11
    if (driver == FJ_AUTO || driver == FJ_X11) return &fj_x11_ops;
#elif defined(FJ_HAS_WAYLAND)
    if (driver == FJ_AUTO) return &fj_wayland_ops;
#endif
#endif
    return NULL;
}

fj_app *fj_open(fj_backend driver, const char *id)
{
    error_text[0] = '\0';
    const fj_ops *ops = platform(driver);
    if (!ops) {
        fj_fail("Requested window backend was not built");
        return NULL;
    }
    if (!id || !*id) id = "fjord";
    if (strlen(id) > 255 || !fj_valid_utf8(id)) {
        fj_fail("Expected a UTF-8 app ID of at most 255 bytes");
        return NULL;
    }
    fj_app *a = calloc(1, sizeof(*a));
    if (!a) {
        fj_fail("Out of memory");
        return NULL;
    }
    a->ops = ops;
    a->id = fj_strdup(id);
    if (!a->id || !fj_signal_open(a)) {
        free(a->id);
        free(a);
        return NULL;
    }
    if (ops->open && !ops->open(a)) {
        fj_close(a);
#if defined(FJ_HAS_WAYLAND) && defined(FJ_HAS_X11)
        if (driver == FJ_AUTO && ops == &fj_wayland_ops && getenv("DISPLAY"))
            return fj_open(FJ_X11, id);
#endif
        return NULL;
    }
    return a;
}

void fj_close(fj_app *a)
{
    if (!a) return;
    while (a->windows) fj_destroy(a->windows);
    if (a->ops->close) a->ops->close(a);
    fj_signal_close(a);
    free(a->delivered);
    free(a->local_text);
    free(a->events);
    free(a->id);
    free(a);
}

fj_backend fj_driver(const fj_app *a) { return a->ops->driver; }
fj_size fj_get_size(const fj_window *w) { return w->size; }
fj_state fj_get_state(const fj_window *w) { return w->state; }
fj_native fj_get_native(const fj_window *w) { return w->native; }
void *fj_user(const fj_window *w) { return w->desc.user; }

fj_window *fj_create(fj_app *a, const fj_window_desc *d)
{
    if (!a || !d || !fj_extent(d->width, d->height, NULL) ||
        d->min_width < 0 || d->min_height < 0 ||
        d->min_width > d->width || d->min_height > d->height ||
        (d->title && !fj_valid_utf8(d->title))) {
        fj_fail("Invalid window descriptor, dimensions or UTF-8 title");
        return NULL;
    }
    fj_window *w = calloc(1, sizeof(*w));
    if (!w) {
        fj_fail("Out of memory creating window");
        return NULL;
    }
    w->app = a;
    w->desc = *d;
    w->desc.title = NULL;
    w->size = (fj_size){d->width, d->height, d->width, d->height, 1};
    w->next = a->windows;
    a->windows = w;
    w->configured = true;
    w->invalid = true;
    if (a->ops->create && !a->ops->create(w, d->title ? d->title : "")) {
        fj_destroy(w);
        return NULL;
    }
    w->ready = true;
    if (d->flags & FJ_START_MAXIMIZED) fj_set_state(w, FJ_MAXIMIZED);
    if (!(d->flags & FJ_HIDDEN)) fj_show(w, true);
    return w;
}

static void cancel_paste(fj_app *a)
{
    if (a->ops->cancel_paste) a->ops->cancel_paste(a);
    free(a->queued_text);
    a->queued_text = NULL;
    a->paste_window = NULL;
    a->paste_deadline = 0;
}

void fj_destroy(fj_window *w)
{
    if (!w) return;
    fj_app *a = w->app;
    w->ready = false;
    if (a->paste_window == w) cancel_paste(a);
    fj_release_buffers(w);
    if (a->ops->destroy) a->ops->destroy(w);
    fj_window **p = &a->windows;
    while (*p != w) p = &(*p)->next;
    *p = w->next;
    /* Compact in logical order, including when the queue wraps. */
    size_t kept = 0;
    for (size_t i = 0; i < a->count; ++i) {
        fj_event ev = a->events[(a->head + i) % a->capacity];
        if (ev.window != w) a->events[(a->head + kept++) % a->capacity] = ev;
    }
    a->count = kept;
    free(w);
}

bool fj_set_title(fj_window *w, const char *title)
{
    if (!title || !fj_valid_utf8(title)) return fj_fail("Invalid UTF-8 window title");
    return !w->app->ops->title || w->app->ops->title(w, title);
}

bool fj_set_size(fj_window *w, int width, int height)
{
    if (!fj_extent(width, height, NULL) || width < w->desc.min_width || height < w->desc.min_height)
        return fj_fail("Invalid window dimensions");
    if (w->desc.flags & FJ_FIXED_SIZE) return fj_fail("Window is fixed size");
    if (w->app->ops->size) return w->app->ops->size(w, width, height);
    fj_resize(w, (fj_size){width, height, width, height, 1});
    return true;
}

void fj_resize(fj_window *w, fj_size size)
{
    if (size.width <= 0 || size.height <= 0 ||
        !fj_extent(size.pixel_width, size.pixel_height, NULL)) return;
    bool pixels = size.pixel_width != w->size.pixel_width || size.pixel_height != w->size.pixel_height;
    if (!pixels && size.width == w->size.width && size.height == w->size.height &&
        size.scale == w->size.scale) return;
    if (pixels) fj_release_buffers(w);
    w->size = size;
    w->invalid = true;
    if (w->ready) fj_emit(w->app, (fj_event){.type = FJ_RESIZE, .window = w, .size = size});
}

void fj_live_resize(fj_window *w)
{
    if (w->ready && w->desc.live_resize && !w->resizing) {
        w->resizing = true;
        w->desc.live_resize(w, w->desc.user);
        w->resizing = false;
    }
}

void fj_state_changed(fj_window *w, fj_state state)
{
    if (state == w->state) return;
    w->state = state;
    if (w->ready) fj_emit(w->app, (fj_event){.type = FJ_STATE, .window = w, .state = state});
}

void fj_set_state(fj_window *w, fj_state state)
{
    if ((unsigned)state > FJ_MINIMIZED) return;
    if (w->app->ops->state) w->app->ops->state(w, state);
    else fj_state_changed(w, state);
}

void fj_show(fj_window *w, bool visible)
{
    if (visible == w->visible) return;
    w->visible = visible;
    if (w->app->ops->show) w->app->ops->show(w, visible);
    if (visible) fj_notify(w, FJ_EXPOSE);
}

void fj_set_cursor(fj_window *w, fj_cursor cursor)
{
    if ((unsigned)cursor > FJ_RESIZE_NESW || w->cursor == cursor) return;
    w->cursor = cursor;
    if (w->app->ops->cursor) w->app->ops->cursor(w);
}

bool fj_capture(fj_window *w, bool capture)
{
    if (w->captured == capture) return true;
    w->captured = capture;
    if (w->app->ops->capture && !w->app->ops->capture(w, capture)) {
        w->captured = !capture;
        return false;
    }
    return true;
}

void fj_lost_capture(fj_window *w)
{
    if (w->captured) {
        fj_capture(w, false);
        fj_notify(w, FJ_CAPTURE_LOST);
    }
}

void fj_set_text_rect(fj_window *w, fj_rect rect)
{
    if (w->caret.x == rect.x && w->caret.y == rect.y &&
        w->caret.w == rect.w && w->caret.h == rect.h) return;
    w->caret = rect;
    if (w->app->ops->text_rect) w->app->ops->text_rect(w);
}

bool fj_set_icon(fj_window *w, const fj_surface *s)
{
    if (!fj_valid_surface(s) || s->w > 1024 || s->h > 1024)
        return fj_fail("Invalid icon (maximum 1024 x 1024)");
    if (!w->app->ops->icon) return fj_fail("This backend uses the application ID for icons");
    return w->app->ops->icon(w, s);
}

fj_hit fj_hit_at(fj_window *w, int x, int y)
{
    if (!w->ready || !w->desc.hit_test || w->captured) return FJ_CLIENT;
    fj_hit hit = w->desc.hit_test(w, x, y, w->desc.user);
    if ((unsigned)hit > FJ_BOTTOM_RIGHT) return FJ_CLIENT;
    if (hit > FJ_DRAG && ((w->desc.flags & FJ_FIXED_SIZE) || w->state != FJ_NORMAL))
        return FJ_CLIENT;
    return hit;
}

fj_cursor fj_pointer_cursor(fj_window *w)
{
    switch (fj_hit_at(w, w->mouse_x, w->mouse_y)) {
    case FJ_LEFT: case FJ_RIGHT: return FJ_RESIZE_EW;
    case FJ_TOP: case FJ_BOTTOM: return FJ_RESIZE_NS;
    case FJ_TOP_LEFT: case FJ_BOTTOM_RIGHT: return FJ_RESIZE_NWSE;
    case FJ_TOP_RIGHT: case FJ_BOTTOM_LEFT: return FJ_RESIZE_NESW;
    default: return w->cursor;
    }
}

bool fj_emit(fj_app *a, fj_event ev)
{
    ev.time_ns = fj_time_ns();
    if (ev.window) ev.mods = ev.window->mods;
    if (a->count && (ev.type == FJ_MOUSE_MOVE || ev.type == FJ_RESIZE ||
                     ev.type == FJ_EXPOSE || ev.type == FJ_WAKE)) {
        fj_event *last = &a->events[(a->head + a->count - 1) % a->capacity];
        if (last->window == ev.window && last->type == ev.type &&
            (ev.type != FJ_MOUSE_MOVE || last->mouse.buttons == ev.mouse.buttons)) {
            *last = ev;
            return true;
        }
    }
    if (a->count == a->capacity) {
        size_t n = a->capacity ? a->capacity * 2 : 32;
        fj_event *events = n <= 65536 ? malloc(n * sizeof(*events)) : NULL;
        if (!events) {
            a->failed = true;
            return fj_fail("Event queue exhausted");
        }
        for (size_t i = 0; i < a->count; ++i)
            events[i] = a->events[(a->head + i) % a->capacity];
        free(a->events);
        a->events = events;
        a->head = 0;
        a->capacity = n;
    }
    a->events[(a->head + a->count++) % a->capacity] = ev;
    return true;
}

void fj_notify(fj_window *w, fj_event_type type)
{
    if (w->ready) fj_emit(w->app, (fj_event){.type = type, .window = w});
}

void fj_focus(fj_window *w, bool focused)
{
    if (w->focused == focused) return;
    w->focused = focused;
    if (!focused) {
        w->mods = 0;
        w->buttons = 0;
        w->clicks = 0;
        fj_lost_capture(w);
    }
    fj_notify(w, focused ? FJ_FOCUS_IN : FJ_FOCUS_OUT);
}

void fj_keyboard(fj_window *w, fj_key_event key)
{
    w->mods = key.mods;
    if (!key.key) key.key = fj_us_key(key.scan, 0);
    if (!key.symbol) key.symbol = fj_us_key(key.scan, key.mods);
    fj_emit(w->app, (fj_event){.window = w, .type = key.down ? FJ_KEY_DOWN : FJ_KEY_UP, .key = key});
}

void fj_text(fj_window *w, fj_event_type type, const char *s)
{
    if (!s || (!*s && type == FJ_TEXT)) return;
    fj_event ev = {.window = w, .type = type};
    while (*s) {
        size_t n = 0;
        while (*s) {
            const char *next = s;
            uint32_t cp = fj_utf8_next(&next, NULL);
            if (cp >= 32 && cp != 127) {
                char utf8[4];
                size_t len = fj_utf8_encode(cp, utf8);
                if (n + len >= sizeof(ev.text)) break;
                memcpy(ev.text + n, utf8, len);
                n += len;
            }
            s = next;
        }
        ev.text[n] = 0;
        if (n && !fj_emit(w->app, ev)) return;
    }
    if (type == FJ_EDIT && !ev.text[0]) fj_emit(w->app, ev);
}

void fj_mouse(fj_window *w, fj_event_type type, int x, int y, unsigned button, float dx, float dy)
{
    if (button > 31) return;
    w->mouse_x = x;
    w->mouse_y = y;
    if (button && type == FJ_MOUSE_DOWN) {
        uint64_t now = fj_time_ns();
        int distance = (int)(4 * w->size.scale);
        if (button == w->last_button && now - w->click_time < 500 * FJ_NS_MS &&
            llabs((long long)x - w->click_x) <= distance && llabs((long long)y - w->click_y) <= distance)
            ++w->clicks;
        else w->clicks = 1;
        w->last_button = button;
        w->click_time = now;
        w->click_x = x;
        w->click_y = y;
        w->buttons |= FJ_BUTTON_MASK(button);
    }
    if (button && type == FJ_MOUSE_UP) w->buttons &= ~FJ_BUTTON_MASK(button);
    fj_emit(w->app, (fj_event){.window = w, .type = type,
        .mouse = {x, y, w->buttons, button, button ? w->clicks : 0, dx, dy}});
}

bool fj_clipboard_set(fj_app *a, const char *text)
{
    if (!text || strlen(text) > FJ_CLIP_LIMIT || !fj_valid_utf8(text))
        return fj_fail("Clipboard text must be UTF-8 and at most 16 MiB");
    if (a->ops->copy) return a->ops->copy(a, text);
    char *copy = fj_strdup(text);
    if (!copy) return false;
    free(a->local_text);
    a->local_text = copy;
    return true;
}

void fj_clipboard_done(fj_app *a, char *text, bool image)
{
    fj_window *w = a->paste_window;
    if (!w || !a->paste_deadline) { free(text); return; }
    if (text && (strlen(text) > FJ_CLIP_LIMIT || !fj_valid_utf8(text))) {
        free(text);
        text = NULL;
    }
    a->paste_deadline = 0;
    a->queued_text = text;
    fj_emit(a, (fj_event){.window = w, .type = FJ_CLIPBOARD,
                           .clipboard = {text, text ? strlen(text) : 0, image}});
}

bool fj_clipboard_request(fj_window *w)
{
    fj_app *a = w->app;
    if (a->paste_window) return fj_fail("Clipboard read already pending");
    a->paste_window = w;
    a->paste_deadline = fj_time_ns() + 5000 * FJ_NS_MS;
    if (!a->ops->paste) fj_clipboard_done(a, fj_strdup(a->local_text ? a->local_text : ""), false);
    else if (!a->ops->paste(a)) {
        cancel_paste(a);
        return false;
    }
    return true;
}

int fj_remaining(uint64_t deadline)
{
    if (!deadline) return -1;
    uint64_t now = fj_time_ns();
    if (now >= deadline) return 0;
    uint64_t ms = (deadline - now + FJ_NS_MS - 1) / FJ_NS_MS;
    return ms > INT_MAX ? INT_MAX : (int)ms;
}

int fj_wait(fj_app *a, fj_event *event, int ms)
{
    if (!a || !event) {
        fj_fail("Expected application and event");
        return -1;
    }
    free(a->delivered);
    a->delivered = NULL;
    uint64_t deadline = ms < 0 ? 0 : fj_time_ns() + (uint64_t)ms * FJ_NS_MS;
    while (!a->count && !a->failed) {
        uint64_t until = deadline;
        if (a->paste_deadline && (!until || until > a->paste_deadline)) until = a->paste_deadline;
        if (a->trim_deadline && (!until || until > a->trim_deadline)) until = a->trim_deadline;
        if (!a->ops->pump(a, fj_remaining(until))) return -1;
        if (a->trim_deadline && fj_time_ns() >= a->trim_deadline) {
            a->trim_deadline = 0;
            for (fj_window *w = a->windows; w; w = w->next) fj_trim_buffers(w);
        }
        if (a->paste_deadline && fj_time_ns() >= a->paste_deadline) {
            if (a->ops->cancel_paste) a->ops->cancel_paste(a);
            fj_clipboard_done(a, NULL, false);
        }
        if (deadline && fj_time_ns() >= deadline) break;
    }
    if (a->failed) return -1;
    if (!a->count) {
        *event = (fj_event){0};
        return 0;
    }
    *event = a->events[a->head];
    a->head = (a->head + 1) % a->capacity;
    --a->count;
    if (event->type == FJ_CLIPBOARD) {
        a->paste_window = NULL;
        a->delivered = a->queued_text;
        a->queued_text = NULL;
    }
    return 1;
}

int fj_poll(fj_app *a, fj_event *event) { return fj_wait(a, event, 0); }
