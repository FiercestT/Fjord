#include "wayland.h"
#include "xdg-shell.h"
#include "viewporter.h"
#include "fractional-scale-v1.h"
#include "xdg-decoration-unstable-v1.h"
#include "text-input-unstable-v3.h"
#include <wayland-cursor.h>
#include <linux/input-event-codes.h>

typedef struct fj_output {
    struct fj_output *next;
    struct wl_output *object;
    fj_app *app;
    uint32_t name;
    int scale;
} fj_output;

typedef struct {
    struct wl_surface *surface;
    struct xdg_surface *shell;
    struct xdg_toplevel *top;
    struct zxdg_toplevel_decoration_v1 *decoration;
    struct wp_viewport *view;
    struct wp_fractional_scale_v1 *fractional;
    struct wl_output *outputs[8];
    char *title;
    uint32_t scale120;
    int width, height, normal_w, normal_h;
    bool maximized, want_maximized;
} way_window;

static way_window *win(fj_window *w) { return w->platform; }
static way_app *display(fj_window *w) { return w->app->platform; }

static void update_size(fj_window *w)
{
    way_window *x = win(w);
    int scale = 1;
    for (fj_output *o = display(w)->outputs; o; o = o->next)
        for (size_t i = 0; i < FJ_COUNT(x->outputs); ++i)
            if (x->outputs[i] == o->object && scale < o->scale) scale = o->scale;
    int units = x->scale120 ? (int)x->scale120 : scale * 120;
    int pw = (int)(((int64_t)x->width * units + 60) / 120);
    int ph = (int)(((int64_t)x->height * units + 60) / 120);
    if (!fj_extent(pw, ph, NULL)) {
        w->app->failed = true;
        fj_fail("Wayland requested an unsupported framebuffer size");
        return;
    }
    fj_resize(w, (fj_size){x->width, x->height, pw, ph, units / 120.f});
}

static void preferred_scale(void *data, struct wp_fractional_scale_v1 *object, uint32_t scale)
{
    (void)object;
    fj_window *w = data;
    if (scale > 0 && scale <= 1920) {
        win(w)->scale120 = scale;
        update_size(w);
    }
}

static const struct wp_fractional_scale_v1_listener scale_events = {.preferred_scale = preferred_scale};

static void enter_output(void *data, struct wl_surface *s, struct wl_output *output)
{
    (void)s;
    way_window *x = win(data);
    for (size_t i = 0; i < FJ_COUNT(x->outputs); ++i) {
        if (!x->outputs[i]) { x->outputs[i] = output; break; }
    }
    update_size(data);
}

static void leave_output(void *data, struct wl_surface *s, struct wl_output *output)
{
    (void)s;
    way_window *x = win(data);
    for (size_t i = 0; i < FJ_COUNT(x->outputs); ++i)
        if (x->outputs[i] == output) x->outputs[i] = NULL;
    update_size(data);
}

static const struct wl_surface_listener surface_events = {.enter = enter_output, .leave = leave_output};

static void output_scale(void *data, struct wl_output *object, int32_t scale)
{
    (void)object;
    fj_output *o = data;
    if (scale <= 0 || scale > 16 || scale == o->scale) return;
    o->scale = scale;
    for (fj_window *w = o->app->windows; w; w = w->next) update_size(w);
}

static void geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t w, int32_t h,
                     int32_t sub, const char *make, const char *model, int32_t transform)
{ (void)d; (void)o; (void)x; (void)y; (void)w; (void)h; (void)sub; (void)make; (void)model; (void)transform; }
static void mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t hz)
{ (void)d; (void)o; (void)flags; (void)w; (void)h; (void)hz; }
static void output_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static const struct wl_output_listener output_events = {
    .geometry = geometry, .mode = mode, .done = output_done, .scale = output_scale
};

static void ping(void *data, struct xdg_wm_base *wm, uint32_t serial)
{ (void)data; xdg_wm_base_pong(wm, serial); }
static const struct xdg_wm_base_listener wm_events = {.ping = ping};

static void configure(void *data, struct xdg_surface *surface, uint32_t serial)
{
    fj_window *w = data;
    xdg_surface_ack_configure(surface, serial);
    if (!w->visible) return;
    w->configured = true;
    fj_state_changed(w, win(w)->maximized ? FJ_MAXIMIZED : FJ_NORMAL);
    update_size(w);
    if (!fj_submit(w)) w->app->failed = true;
}
static const struct xdg_surface_listener shell_events = {.configure = configure};

static void top_configure(void *data, struct xdg_toplevel *top, int32_t width, int32_t height,
                          struct wl_array *states)
{
    (void)top;
    fj_window *w = data;
    way_window *x = win(w);
    bool maximized = false, fullscreen = false;
    uint32_t *state;
    wl_array_for_each(state, states) {
        maximized |= *state == XDG_TOPLEVEL_STATE_MAXIMIZED;
        fullscreen |= *state == XDG_TOPLEVEL_STATE_FULLSCREEN;
    }
    if (width <= 0) width = x->normal_w;
    if (height <= 0) height = x->normal_h;
    if (!maximized && !fullscreen) {
        if (w->desc.flags & FJ_FIXED_SIZE) { width = w->desc.width; height = w->desc.height; }
        if (width < w->desc.min_width) width = w->desc.min_width;
        if (height < w->desc.min_height) height = w->desc.min_height;
        x->normal_w = width;
        x->normal_h = height;
    }
    x->maximized = maximized;
    x->want_maximized = maximized;
    x->width = width;
    x->height = height;
}

static void close_request(void *data, struct xdg_toplevel *top)
{ (void)top; fj_notify(data, FJ_CLOSE); }
static const struct xdg_toplevel_listener top_events = {
    .configure = top_configure, .close = close_request
};

static void decoration_mode(void *data, struct zxdg_toplevel_decoration_v1 *d, uint32_t mode)
{ (void)data; (void)d; (void)mode; }
static const struct zxdg_toplevel_decoration_v1_listener decoration_events = {.configure = decoration_mode};

static void buffer_release(void *data, struct wl_buffer *buffer)
{ (void)buffer; fj_available(data); }
static const struct wl_buffer_listener buffer_events = {.release = buffer_release};

static bool allocate(fj_window *w, fj_slot *slot, size_t bytes)
{
    fj_surface *s = &slot->surface;
    int fd = fj_shm(bytes, &s->pixels);
    if (fd < 0) return fj_fail("Wayland shared memory: %s", strerror(errno));
    struct wl_shm_pool *pool = wl_shm_create_pool(display(w)->shm, fd, (int32_t)bytes);
    close(fd);
    struct wl_buffer *buffer = NULL;
    if (pool) {
        buffer = wl_shm_pool_create_buffer(pool, 0, s->w, s->h, s->pitch, WL_SHM_FORMAT_XRGB8888);
        wl_shm_pool_destroy(pool);
    }
    if (!buffer) {
        fj_unmap(slot);
        s->pixels = NULL;
        return fj_fail("Cannot create Wayland buffer");
    }
    wl_buffer_add_listener(buffer, &buffer_events, slot);
    slot->handle = (uintptr_t)buffer;
    return true;
}

static void release(fj_slot *s)
{
    wl_buffer_destroy((struct wl_buffer *)s->handle);
    fj_unmap(s);
}

static bool submit(fj_window *w, fj_slot *slot, const fj_damage *damage)
{
    way_window *x = win(w);
    if (x->view) wp_viewport_set_destination(x->view, w->size.width, w->size.height);
    else wl_surface_set_buffer_scale(x->surface, w->size.pixel_width / w->size.width);
    wl_surface_attach(x->surface, (struct wl_buffer *)slot->handle, 0, 0);
    for (unsigned i = 0; i < damage->count; ++i) {
        fj_rect r = damage->rect[i];
        wl_surface_damage_buffer(x->surface, r.x, r.y, r.w, r.h);
    }
    slot->busy = true;
    wl_surface_commit(x->surface);
    return wl_display_flush(display(w)->display) >= 0 || errno == EAGAIN ||
           fj_fail("Cannot submit Wayland buffer: %s", strerror(errno));
}

static int pixels(fj_window *w, wl_fixed_t n)
{
    double x = wl_fixed_to_double(n) * w->size.scale;
    return (int)(x < 0 ? x - 0.5 : x + 0.5);
}

static void cursor(fj_window *w)
{
    way_app *p = display(w);
    if (!p->pointer || p->mouse != w || !p->enter_serial) return;
    static const char *const names[] = {"left_ptr","xterm","hand2","crosshair",
        "sb_h_double_arrow","sb_v_double_arrow","top_left_corner","top_right_corner"};
    int id = fj_pointer_cursor(w);
    int scale = (int)(w->size.scale + .5f);
    if (scale < 1) scale = 1;
    if (p->cursor_id == id && p->cursor_scale == scale) return;
    if (!p->cursor_surface) p->cursor_surface = wl_compositor_create_surface(p->compositor);
    if (!p->cursor_surface) return;
    if (p->cursor_scale != scale) {
        if (p->theme) wl_cursor_theme_destroy(p->theme);
        p->theme = wl_cursor_theme_load(NULL, 24 * scale, p->shm);
        p->cursor_scale = scale;
    }
    if (!p->theme) return;
    struct wl_cursor *c = wl_cursor_theme_get_cursor(p->theme, names[id]);
    if (!c || !c->image_count) return;
    struct wl_cursor_image *image = c->images[0];
    struct wl_buffer *buf = wl_cursor_image_get_buffer(image);
    if (!buf) return;
    if (image->width % scale || image->height % scale) scale = 1;
    wl_pointer_set_cursor(p->pointer, p->enter_serial, p->cursor_surface,
                          (int)image->hotspot_x / scale, (int)image->hotspot_y / scale);
    wl_surface_set_buffer_scale(p->cursor_surface, scale);
    wl_surface_attach(p->cursor_surface, buf, 0, 0);
    wl_surface_damage_buffer(p->cursor_surface, 0, 0, INT_MAX, INT_MAX);
    wl_surface_commit(p->cursor_surface);
    p->cursor_id = id;
}

static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)pointer; (void)time;
    way_app *p = data;
    fj_window *w = p->mouse;
    if (!w) return;
    w->mods = fj_xkb_mods(&p->keys);
    fj_mouse(w, FJ_MOUSE_MOVE, pixels(w, x), pixels(w, y), 0, 0, 0);
    cursor(w);
}

static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *s,
                          wl_fixed_t x, wl_fixed_t y)
{
    way_app *p = data;
    p->mouse = s ? wl_surface_get_user_data(s) : NULL;
    p->enter_serial = serial;
    p->cursor_id = -1;
    pointer_motion(data, pointer, 0, x, y);
}

static void pointer_leave(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *s)
{
    (void)ptr; (void)serial; (void)s;
    way_app *p = data;
    if (p->mouse) {
        fj_lost_capture(p->mouse);
        p->mouse->buttons = 0;
        fj_notify(p->mouse, FJ_MOUSE_LEAVE);
    }
    p->mouse = NULL;
    p->enter_serial = 0;
}

static void pointer_button(void *data, struct wl_pointer *ptr, uint32_t serial, uint32_t time,
                           uint32_t code, uint32_t state)
{
    (void)ptr; (void)time;
    way_app *p = data;
    fj_window *w = p->mouse;
    if (!w || code < BTN_LEFT || code > BTN_TASK) return;
    p->clip.serial = serial;
    unsigned b = code == BTN_RIGHT ? FJ_BUTTON_RIGHT : code == BTN_MIDDLE ? FJ_BUTTON_MIDDLE : code-BTN_LEFT+1;
    bool down = state == WL_POINTER_BUTTON_STATE_PRESSED;
    int x = w->mouse_x, y = w->mouse_y;
    if (b == 1 && down) {
        fj_hit hit = fj_hit_at(w, x, y);
        if (hit == FJ_DRAG) {
            xdg_toplevel_move(win(w)->top, p->seat, serial);
            return;
        }
        if (hit > FJ_DRAG) {
            static const uint32_t edges[] = {0, 0, XDG_TOPLEVEL_RESIZE_EDGE_TOP, XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM,
                XDG_TOPLEVEL_RESIZE_EDGE_LEFT, XDG_TOPLEVEL_RESIZE_EDGE_RIGHT,
                XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT, XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT,
                XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT, XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT};
            xdg_toplevel_resize(win(w)->top, p->seat, serial, edges[hit]);
            return;
        }
    }
    w->mods = fj_xkb_mods(&p->keys);
    fj_mouse(w, down ? FJ_MOUSE_DOWN : FJ_MOUSE_UP, x, y, b, 0, 0);
}

static void axis(void *data, struct wl_pointer *ptr, uint32_t time, uint32_t index, wl_fixed_t value)
{
    (void)ptr; (void)time;
    if (index < 2) ((way_app *)data)->scroll[index] += (float)wl_fixed_to_double(value) / 10;
}
static void axis_discrete(void *data, struct wl_pointer *ptr, uint32_t index, int32_t steps)
{ (void)ptr; if (index < 2) ((way_app *)data)->discrete[index] = steps; }
static void axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t i)
{ (void)d; (void)p; (void)t; (void)i; }
static void axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void pointer_frame(void *data, struct wl_pointer *ptr)
{
    (void)ptr;
    way_app *p = data;
    fj_window *w = p->mouse;
    float v = p->discrete[0] ? (float)p->discrete[0] : p->scroll[0];
    float h = p->discrete[1] ? (float)p->discrete[1] : p->scroll[1];
    if (w && (v || h)) fj_mouse(w, FJ_WHEEL, w->mouse_x, w->mouse_y, 0, h, -v);
    p->scroll[0] = p->scroll[1] = 0;
    p->discrete[0] = p->discrete[1] = 0;
}

static const struct wl_pointer_listener pointer_events = {
    .enter = pointer_enter, .leave = pointer_leave, .motion = pointer_motion,
    .button = pointer_button, .axis = axis, .frame = pointer_frame,
    .axis_source = axis_source, .axis_stop = axis_stop, .axis_discrete = axis_discrete
};

static void keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int fd, uint32_t size)
{
    (void)keyboard;
    way_app *p = data;
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size && size <= 16*1024*1024) {
        char *buf = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (buf != MAP_FAILED) {
            struct xkb_keymap *map = xkb_keymap_new_from_buffer(p->keys.context, buf, size - 1,
                XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
            munmap(buf, size);
            if (map) fj_xkb_map(&p->keys, map, xkb_state_new(map));
        }
    }
    close(fd);
}

static void key_enter(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s,
                      struct wl_array *keys)
{
    (void)k; (void)serial;
    way_app *p = data;
    p->focus = s ? wl_surface_get_user_data(s) : NULL;
    fj_xkb_reset(&p->keys);
    uint32_t *code;
    wl_array_for_each(code, keys) p->keys.pressed[fj_pc_scan(*code)] = true;
    if (p->focus) fj_focus(p->focus, true);
}

static void key_leave(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
    (void)k; (void)serial; (void)s;
    way_app *p = data;
    if (p->focus) fj_focus(p->focus, false);
    p->focus = NULL;
    p->repeat_at = 0;
    fj_xkb_reset(&p->keys);
}

static void key(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time,
                uint32_t code, uint32_t state)
{
    (void)k; (void)time;
    way_app *p = data;
    if (!p->focus) return;
    p->clip.serial = serial;
    bool down = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    fj_xkb_key(&p->keys, p->focus, code + 8, down, false);
    if (down && p->rate && p->keys.keymap && xkb_keymap_key_repeats(p->keys.keymap, code + 8)) {
        p->repeat_key = code + 8;
        p->repeat_at = fj_time_ns() + (uint64_t)p->delay * FJ_NS_MS;
    } else if (code + 8 == p->repeat_key) p->repeat_at = 0;
}

static void modifiers(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t depressed,
                      uint32_t latched, uint32_t locked, uint32_t group)
{
    (void)k; (void)serial;
    way_app *p = data;
    if (p->keys.state) xkb_state_update_mask(p->keys.state, depressed, latched, locked, 0, 0, group);
}

static void repeat_info(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
    (void)k;
    way_app *p = data;
    p->rate = rate > 0 && rate <= 1000 ? rate : 0;
    p->delay = delay >= 0 ? delay : 0;
    if (!p->rate) p->repeat_at = 0;
}

static const struct wl_keyboard_listener keyboard_events = {
    .keymap = keymap, .enter = key_enter, .leave = key_leave,
    .key = key, .modifiers = modifiers, .repeat_info = repeat_info
};

static void text_rect(fj_window *w)
{
    way_app *p = display(w);
    if (p->input_focus != w || !p->input) return;
    float scale = w->size.scale;
    zwp_text_input_v3_set_cursor_rectangle(p->input, (int)(w->caret.x / scale),
        (int)(w->caret.y / scale), (int)(w->caret.w / scale), (int)(w->caret.h / scale));
    zwp_text_input_v3_commit(p->input);
}

static void input_enter(void *data, struct zwp_text_input_v3 *input, struct wl_surface *s)
{
    way_app *p = data;
    p->input_focus = s ? wl_surface_get_user_data(s) : NULL;
    if (p->input_focus) {
        zwp_text_input_v3_enable(input);
        text_rect(p->input_focus);
    }
}

static void input_leave(void *data, struct zwp_text_input_v3 *input, struct wl_surface *s)
{
    (void)input; (void)s;
    way_app *p = data;
    p->input_focus = NULL;
    free(p->preedit); p->preedit = NULL;
    free(p->commit); p->commit = NULL;
}

static void preedit(void *data, struct zwp_text_input_v3 *input, const char *text, int32_t start, int32_t end)
{
    (void)input; (void)start; (void)end;
    way_app *p = data;
    free(p->preedit);
    p->preedit = fj_strdup(text ? text : "");
}
static void commit(void *data, struct zwp_text_input_v3 *input, const char *text)
{
    (void)input;
    way_app *p = data;
    free(p->commit);
    p->commit = fj_strdup(text ? text : "");
}
static void delete_surrounding(void *d, struct zwp_text_input_v3 *i, uint32_t before, uint32_t after)
{ (void)d; (void)i; (void)before; (void)after; }
static void input_done(void *data, struct zwp_text_input_v3 *input, uint32_t serial)
{
    (void)input; (void)serial;
    way_app *p = data;
    if (p->input_focus) {
        fj_text(p->input_focus, FJ_TEXT, p->commit);
        fj_text(p->input_focus, FJ_EDIT, p->preedit);
    }
    free(p->preedit); p->preedit = NULL;
    free(p->commit); p->commit = NULL;
}

static const struct zwp_text_input_v3_listener input_events = {
    .enter = input_enter, .leave = input_leave, .preedit_string = preedit,
    .commit_string = commit, .delete_surrounding_text = delete_surrounding, .done = input_done
};

static void capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    way_app *p = data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !p->pointer) {
        p->pointer = wl_seat_get_pointer(seat);
        if (p->pointer) wl_pointer_add_listener(p->pointer, &pointer_events, p);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && p->pointer) {
        pointer_leave(p, p->pointer, 0, NULL);
        wl_pointer_release(p->pointer);
        p->pointer = NULL;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !p->keyboard) {
        p->keyboard = wl_seat_get_keyboard(seat);
        if (p->keyboard) wl_keyboard_add_listener(p->keyboard, &keyboard_events, p);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && p->keyboard) {
        key_leave(p, p->keyboard, 0, NULL);
        wl_keyboard_release(p->keyboard);
        p->keyboard = NULL;
    }
}
static void seat_name(void *data, struct wl_seat *seat, const char *name)
{ (void)data; (void)seat; (void)name; }
static const struct wl_seat_listener seat_events = {.capabilities = capabilities, .name = seat_name};

static void global(void *data, struct wl_registry *r, uint32_t name, const char *type, uint32_t version)
{
    fj_app *a = data;
    way_app *p = a->platform;
#define BIND(field, iface, v) \
    if (!p->field && version >= (v) && !strcmp(type, iface##_interface.name)) \
        p->field = wl_registry_bind(r, name, &iface##_interface, v)
    BIND(compositor, wl_compositor, 4);
    BIND(shm, wl_shm, 1);
    BIND(viewporter, wp_viewporter, 1);
    BIND(scales, wp_fractional_scale_manager_v1, 1);
    BIND(decorations, zxdg_decoration_manager_v1, 1);
    BIND(input_manager, zwp_text_input_manager_v3, 1);
    BIND(clip.manager, wl_data_device_manager, 2);
#undef BIND
    if (!p->wm && !strcmp(type, "xdg_wm_base")) {
        p->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
        if (p->wm) xdg_wm_base_add_listener(p->wm, &wm_events, p);
    }
    if (!p->seat && version >= 5 && !strcmp(type, "wl_seat")) {
        p->seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
        p->seat_name = name;
        if (p->seat) wl_seat_add_listener(p->seat, &seat_events, p);
    }
    if (!strcmp(type, "wl_output") && version >= 2) {
        fj_output *o = calloc(1, sizeof(*o));
        if (!o) return;
        o->object = wl_registry_bind(r, name, &wl_output_interface, 2);
        if (!o->object) { free(o); return; }
        o->app = a;
        o->name = name;
        o->next = p->outputs;
        p->outputs = o;
        wl_output_add_listener(o->object, &output_events, o);
    }
    if (p->seat && p->input_manager && !p->input) {
        p->input = zwp_text_input_manager_v3_get_text_input(p->input_manager, p->seat);
        if (p->input) zwp_text_input_v3_add_listener(p->input, &input_events, p);
    }
    fj_wl_data_device(a);
}

static void free_seat(fj_app *a)
{
    way_app *p = a->platform;
    fj_wl_data_free(a);
    input_leave(p, p->input, NULL);
    if (p->input) zwp_text_input_v3_destroy(p->input);
    p->input = NULL;
    capabilities(p, p->seat, 0);
    if (p->seat) wl_seat_release(p->seat);
    p->seat = NULL;
    p->seat_name = 0;
}

static void remove_global(void *data, struct wl_registry *r, uint32_t name)
{
    (void)r;
    fj_app *a = data;
    way_app *p = a->platform;
    if (p->seat && name == p->seat_name) free_seat(a);
    for (fj_output **o = &p->outputs; *o; o = &(*o)->next) {
        if ((*o)->name != name) continue;
        fj_output *removed = *o;
        *o = removed->next;
        for (fj_window *w = a->windows; w; w = w->next) leave_output(w, NULL, removed->object);
        wl_output_destroy(removed->object);
        free(removed);
        break;
    }
}

static const struct wl_registry_listener registry_events = {.global = global, .global_remove = remove_global};

static bool open_app(fj_app *a)
{
    way_app *p = a->platform = calloc(1, sizeof(*p));
    if (!p) return fj_fail("Out of memory");
    p->clip.input = p->clip.output = -1;
    p->display = wl_display_connect(NULL);
    if (!p->display) return fj_fail("Cannot connect to Wayland: %s", strerror(errno));
    if (!fj_xkb_init(&p->keys)) return false;
    p->registry = wl_display_get_registry(p->display);
    if (!p->registry || wl_registry_add_listener(p->registry, &registry_events, a) < 0 ||
        wl_display_roundtrip(p->display) < 0) return fj_fail("Cannot read the Wayland registry");
    if (!p->compositor || !p->shm || !p->wm)
        return fj_fail("Wayland requires wl_compositor v4, wl_shm and xdg-shell");
    return true;
}

static void close_app(fj_app *a)
{
    way_app *p = a->platform;
    if (!p) return;
    free_seat(a);
    fj_xkb_free(&p->keys);
    if (p->theme) wl_cursor_theme_destroy(p->theme);
    if (p->cursor_surface) wl_surface_destroy(p->cursor_surface);
    if (p->clip.manager) wl_data_device_manager_destroy(p->clip.manager);
    if (p->input_manager) zwp_text_input_manager_v3_destroy(p->input_manager);
    while (p->outputs) remove_global(a, p->registry, p->outputs->name);
    if (p->decorations) zxdg_decoration_manager_v1_destroy(p->decorations);
    if (p->viewporter) wp_viewporter_destroy(p->viewporter);
    if (p->scales) wp_fractional_scale_manager_v1_destroy(p->scales);
    if (p->wm) xdg_wm_base_destroy(p->wm);
    if (p->shm) wl_shm_destroy(p->shm);
    if (p->compositor) wl_compositor_destroy(p->compositor);
    if (p->registry) wl_registry_destroy(p->registry);
    if (p->display) wl_display_disconnect(p->display);
    free(p);
}

static bool title(fj_window *w, const char *text)
{
    if (strlen(text) > 4000) return fj_fail("Wayland title exceeds 4000 bytes");
    char *copy = fj_strdup(text);
    if (!copy) return false;
    free(win(w)->title);
    win(w)->title = copy;
    if (w->visible) xdg_toplevel_set_title(win(w)->top, text);
    return true;
}

static bool create_window(fj_window *w, const char *name)
{
    way_app *p = display(w);
    way_window *x = w->platform = calloc(1, sizeof(*x));
    if (!x) return fj_fail("Out of memory");
    w->async = true;
    w->configured = false;
    x->width = x->normal_w = w->size.width;
    x->height = x->normal_h = w->size.height;
    x->surface = wl_compositor_create_surface(p->compositor);
    if (!x->surface) return fj_fail("Cannot create Wayland surface");
    w->native = (fj_native){(uintptr_t)x->surface, p->display};
    wl_surface_add_listener(x->surface, &surface_events, w);
    x->shell = xdg_wm_base_get_xdg_surface(p->wm, x->surface);
    if (!x->shell) return fj_fail("Cannot create xdg_surface");
    xdg_surface_add_listener(x->shell, &shell_events, w);
    x->top = xdg_surface_get_toplevel(x->shell);
    if (!x->top) return fj_fail("Cannot create xdg_toplevel");
    xdg_toplevel_add_listener(x->top, &top_events, w);
    if (p->decorations) {
        x->decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(p->decorations, x->top);
        if (x->decoration) {
            zxdg_toplevel_decoration_v1_add_listener(x->decoration, &decoration_events, w);
            zxdg_toplevel_decoration_v1_set_mode(x->decoration, w->desc.flags & FJ_BORDERLESS ?
                ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
        }
    }
    if (p->viewporter && p->scales) {
        x->view = wp_viewporter_get_viewport(p->viewporter, x->surface);
        if (x->view) x->fractional = wp_fractional_scale_manager_v1_get_fractional_scale(p->scales, x->surface);
        if (x->fractional) wp_fractional_scale_v1_add_listener(x->fractional, &scale_events, w);
    }
    return title(w, name);
}

static void destroy_window(fj_window *w)
{
    way_app *p = display(w);
    way_window *x = win(w);
    if (!x) return;
    if (p->mouse == w) pointer_leave(p, p->pointer, 0, NULL);
    if (p->focus == w) key_leave(p, p->keyboard, 0, NULL);
    if (p->input_focus == w) input_leave(p, p->input, NULL);
    if (x->fractional) wp_fractional_scale_v1_destroy(x->fractional);
    if (x->view) wp_viewport_destroy(x->view);
    if (x->decoration) zxdg_toplevel_decoration_v1_destroy(x->decoration);
    if (x->top) xdg_toplevel_destroy(x->top);
    if (x->shell) xdg_surface_destroy(x->shell);
    if (x->surface) wl_surface_destroy(x->surface);
    free(x->title);
    free(x);
}

static void show(fj_window *w, bool visible)
{
    way_window *x = win(w);
    w->configured = false;
    w->invalid = true;
    if (!visible) {
        wl_surface_attach(x->surface, NULL, 0, 0);
    } else {
        /* Unmapping discards all xdg_toplevel attributes. */
        xdg_toplevel_set_app_id(x->top, w->app->id);
        xdg_toplevel_set_title(x->top, x->title);
        if (x->want_maximized) xdg_toplevel_set_maximized(x->top);
        if (w->desc.flags & FJ_FIXED_SIZE) {
            xdg_toplevel_set_min_size(x->top, w->desc.width, w->desc.height);
            xdg_toplevel_set_max_size(x->top, w->desc.width, w->desc.height);
        } else xdg_toplevel_set_min_size(x->top, w->desc.min_width, w->desc.min_height);
    }
    /* The initial commit must not have a buffer. configure() releases any
       frame the client finished during the handshake. */
    wl_surface_commit(x->surface);
    wl_display_flush(display(w)->display);
}

static bool size_window(fj_window *w, int width, int height)
{
    way_window *x = win(w);
    x->normal_w = width;
    x->normal_h = height;
    if (!x->maximized) {
        x->width = width;
        x->height = height;
        update_size(w);
    }
    return true;
}

static void state(fj_window *w, fj_state s)
{
    struct xdg_toplevel *top = win(w)->top;
    if (s == FJ_MINIMIZED) { xdg_toplevel_set_minimized(top); return; }
    win(w)->want_maximized = s == FJ_MAXIMIZED;
    if (!w->visible) return;
    if (s == FJ_MAXIMIZED) xdg_toplevel_set_maximized(top);
    else xdg_toplevel_unset_maximized(top);
}

static bool capture(fj_window *w, bool on)
{
    /* A Wayland pointer is implicitly grabbed until the last button-up. */
    return !on || (display(w)->mouse == w && w->buttons) ||
           fj_fail("Wayland capture needs an active pointer press");
}

static bool pump(fj_app *a, int ms)
{
    way_app *p = a->platform;
    struct wl_display *d = p->display;
    /* Pair every successful prepare with exactly one read or cancellation,
       including timeouts, EINTR, pipe readiness and worker-only wakeups. */
    while (wl_display_prepare_read(d) != 0) {
        if (wl_display_dispatch_pending(d) < 0) goto disconnected;
    }
    struct pollfd fds[] = {
        {wl_display_get_fd(d), POLLIN, 0}, {a->reader, POLLIN, 0},
        {p->clip.input, POLLIN, 0}, {p->clip.output, POLLOUT, 0}
    };
    if (wl_display_flush(d) < 0) {
        if (errno != EAGAIN) { wl_display_cancel_read(d); goto disconnected; }
        fds[0].events |= POLLOUT;
    }
    if (a->count || a->failed) ms = 0;
    uint64_t deadline = p->repeat_at;
    if (p->clip.deadline && (!deadline || p->clip.deadline < deadline)) deadline = p->clip.deadline;
    if (deadline) {
        int left = fj_remaining(deadline);
        if (ms < 0 || left < ms) ms = left;
    }
    int rc = poll(fds, FJ_COUNT(fds), ms);
    if (rc > 0 && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
        if (wl_display_read_events(d) < 0) goto disconnected;
    } else {
        int saved = errno;
        wl_display_cancel_read(d);
        if (rc < 0) return saved == EINTR || fj_fail("Wayland poll: %s", strerror(saved));
    }
    if (fds[1].revents && !fj_signal_wait(a, 0)) return false;
    fj_wl_transfer(a, fds[2].revents ? fds[2].fd : -1, fds[3].revents ? fds[3].fd : -1);
    if (wl_display_dispatch_pending(d) < 0) goto disconnected;
    if (p->repeat_at && p->focus && fj_time_ns() >= p->repeat_at) {
        fj_xkb_key(&p->keys, p->focus, p->repeat_key, true, true);
        p->repeat_at = fj_time_ns() + 1000000000u / (unsigned)p->rate;
    }
    if (wl_display_flush(d) < 0 && errno != EAGAIN) goto disconnected;
    return true;
disconnected:
    return fj_fail("Wayland display disconnected: %s", strerror(wl_display_get_error(d)));
}

const fj_ops fj_wayland_ops = {
    .driver = FJ_WAYLAND, .open = open_app, .close = close_app, .pump = pump,
    .create = create_window, .destroy = destroy_window, .title = title, .size = size_window,
    .state = state, .show = show, .cursor = cursor, .capture = capture, .text_rect = text_rect,
    .allocate = allocate, .release = release, .submit = submit,
    .copy = fj_wl_copy, .paste = fj_wl_paste, .cancel_paste = fj_wl_cancel
};
