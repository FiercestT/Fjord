#include "x11.h"
#include <sys/socket.h>
#include <xcb/shm.h>
#include <xcb/xkb.h>
#include <xkbcommon/xkbcommon-x11.h>

static const char *const atoms[ATOMS] = {
    "WM_PROTOCOLS", "WM_DELETE_WINDOW", "UTF8_STRING", "_NET_WM_NAME",
    "_NET_WM_PID", "_NET_WM_ICON", "_MOTIF_WM_HINTS", "_NET_WM_STATE",
    "_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_STATE_MAXIMIZED_VERT",
    "_NET_WM_MOVERESIZE", "WM_CHANGE_STATE", "CLIPBOARD", "TARGETS",
    "text/plain;charset=utf-8", "text/plain", "image/png", "image/bmp",
    "image/jpeg", "image/webp", "INCR", "_FJORD_TRANSFER"
};

typedef struct {
    xcb_window_t id;
    xcb_cursor_t cursor;
    bool mapped, maximized;
} x11_window;

static x11_app *server(fj_window *w) { return w->app->platform; }
static x11_window *win(fj_window *w) { return w->platform; }

static bool check(x11_app *p, xcb_void_cookie_t cookie)
{
    xcb_generic_error_t *e = xcb_request_check(p->c, cookie);
    if (!e) return !xcb_connection_has_error(p->c);
    free(e);
    return false;
}

static bool load_keys(x11_app *p)
{
    struct xkb_keymap *map = xkb_x11_keymap_new_from_device(
        p->keys.context, p->c, p->keyboard, XKB_KEYMAP_COMPILE_NO_FLAGS);
    return fj_xkb_map(&p->keys, map, map ? xkb_x11_state_new_from_device(map, p->c, p->keyboard) : NULL);
}

static bool init_keys(x11_app *p)
{
    if (!fj_xkb_init(&p->keys)) return false;
    if (!xkb_x11_setup_xkb_extension(p->c, XKB_X11_MIN_MAJOR_XKB_VERSION, XKB_X11_MIN_MINOR_XKB_VERSION,
                                     XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS, NULL, NULL, &p->xkb_event, NULL))
        return fj_fail("XKB keyboard extension unavailable");
    p->keyboard = xkb_x11_get_core_keyboard_device_id(p->c);
    if (p->keyboard < 0) return fj_fail("No X11 keyboard device");
    uint16_t events = XCB_XKB_EVENT_TYPE_NEW_KEYBOARD_NOTIFY | XCB_XKB_EVENT_TYPE_STATE_NOTIFY |
                      XCB_XKB_EVENT_TYPE_MAP_NOTIFY;
    xcb_xkb_select_events(p->c, (uint16_t)p->keyboard, events, 0, events, 0xff, 0xff, NULL);
    unsigned repeat = XCB_XKB_PER_CLIENT_FLAG_DETECTABLE_AUTO_REPEAT;
    free(xcb_xkb_per_client_flags_reply(p->c, xcb_xkb_per_client_flags(
        p->c, (uint16_t)p->keyboard, repeat, repeat, 0, 0, 0), NULL));
    return load_keys(p);
}

static bool visual_supported(x11_app *p)
{
    const xcb_setup_t *setup = xcb_get_setup(p->c);
    if (setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST) return false;
    bool bpp = false;
    for (xcb_format_iterator_t f = xcb_setup_pixmap_formats_iterator(setup); f.rem; xcb_format_next(&f))
        if (f.data->depth == p->screen->root_depth && f.data->bits_per_pixel == 32) bpp = true;
    if (!bpp) return false;
    for (xcb_depth_iterator_t d = xcb_screen_allowed_depths_iterator(p->screen); d.rem; xcb_depth_next(&d))
        for (xcb_visualtype_iterator_t v = xcb_depth_visuals_iterator(d.data); v.rem; xcb_visualtype_next(&v))
            if (v.data->visual_id == p->screen->root_visual)
                return v.data->red_mask == 0xff0000 && v.data->green_mask == 0xff00 && v.data->blue_mask == 0xff;
    return false;
}

static float dpi_scale(x11_app *p)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(p->c, xcb_get_property(p->c, 0,
        p->screen->root, XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING, 0, 65536), NULL);
    float scale = 1;
    if (r) {
        const char *s = xcb_get_property_value(r);
        size_t n = (size_t)xcb_get_property_value_length(r);
        const char *key = memmem(s, n, "Xft.dpi:", 8);
        if (key) {
            char number[32] = {0};
            size_t len = (size_t)(s + n - key - 8);
            memcpy(number, key + 8, len < 31 ? len : 31);
            double dpi = strtod(number, NULL);
            if (dpi >= 48 && dpi <= 768) scale = (float)(dpi / 96);
        }
        free(r);
    }
    return scale;
}

static bool open_app(fj_app *a)
{
    x11_app *p = a->platform = calloc(1, sizeof(*p));
    if (!p) return fj_fail("Out of memory");
    int index = 0;
    p->c = xcb_connect(NULL, &index);
    if (!p->c || xcb_connection_has_error(p->c)) return fj_fail("Cannot connect to the X11 display");
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(p->c));
    while (it.rem && index-- > 0) xcb_screen_next(&it);
    if (!it.rem) return fj_fail("No X11 screen");
    p->screen = it.data;
    if (!visual_supported(p)) return fj_fail("X11 requires a 32-bit XRGB TrueColor framebuffer");
    p->max_bytes = (size_t)xcb_get_maximum_request_length(p->c) * 4;
    if (p->max_bytes < 4096) return fj_fail("X11 request size is too small");
    p->max_bytes -= 128;
    xcb_intern_atom_cookie_t requests[ATOMS];
    for (int i = 0; i < ATOMS; ++i)
        requests[i] = xcb_intern_atom(p->c, 0, (uint16_t)strlen(atoms[i]), atoms[i]);
    p->gc = xcb_generate_id(p->c);
    xcb_create_gc(p->c, p->gc, p->screen->root, 0, NULL);
    p->owner = xcb_generate_id(p->c);
    xcb_create_window(p->c, 0, p->owner, p->screen->root, 0, 0, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, 0, 0, NULL);
    xcb_font_t font = xcb_generate_id(p->c);
    if (check(p, xcb_open_font_checked(p->c, font, 6, "cursor"))) {
        static const uint16_t glyphs[] = {68, 152, 60, 34, 108, 116, 134, 136};
        for (size_t i = 0; i < FJ_COUNT(glyphs); ++i) {
            p->cursor[i] = xcb_generate_id(p->c);
            xcb_create_glyph_cursor(p->c, p->cursor[i], font, font, glyphs[i], glyphs[i]+1,
                                    0, 0, 0, 65535, 65535, 65535);
        }
        xcb_close_font(p->c, font);
    }
    for (int i = 0; i < ATOMS; ++i) {
        xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(p->c, requests[i], NULL);
        if (!r) return fj_fail("Cannot initialize X11 atoms");
        p->atom[i] = r->atom;
        free(r);
    }
    p->scale = dpi_scale(p);
    /* FD passing is only valid over a local Unix transport. A forwarded
       display can advertise MIT-SHM without accepting local handles. */
    struct sockaddr_storage address;
    socklen_t length = sizeof(address);
    bool local = getsockname(xcb_get_file_descriptor(p->c), (struct sockaddr *)&address, &length) == 0 &&
                 address.ss_family == AF_UNIX;
    const xcb_query_extension_reply_t *ext = local ? xcb_get_extension_data(p->c, &xcb_shm_id) : NULL;
    if (ext && ext->present) {
        xcb_shm_query_version_reply_t *r = xcb_shm_query_version_reply(p->c, xcb_shm_query_version(p->c), NULL);
        if (r && (r->major_version > 1 || r->minor_version >= 2))
            p->shm_event = ext->first_event + XCB_SHM_COMPLETION;
        free(r);
    }
    return init_keys(p);
}

static void close_app(fj_app *a)
{
    x11_app *p = a->platform;
    if (!p) return;
    fj_xkb_free(&p->keys);
    fj_x11_finish_send(p);
    if (p->c) xcb_disconnect(p->c);
    free(p);
}

static void property(fj_window *w, xcb_atom_t name, xcb_atom_t type, uint8_t bits,
                     uint32_t n, const void *data)
{
    xcb_change_property(server(w)->c, XCB_PROP_MODE_REPLACE, win(w)->id, name, type, bits, n, data);
}

static bool title(fj_window *w, const char *s)
{
    x11_app *p = server(w);
    size_t n = strlen(s);
    if (n > p->max_bytes) return fj_fail("X11 title too long");
    property(w, p->atom[NAME], p->atom[UTF8], 8, (uint32_t)n, s);
    property(w, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, (uint32_t)n, s);
    return true;
}

static bool create_window(fj_window *w, const char *name)
{
    x11_app *p = server(w);
    x11_window *x = w->platform = calloc(1, sizeof(*x));
    if (!x) return fj_fail("Out of memory");
    x->id = xcb_generate_id(p->c);
    w->native = (fj_native){x->id, p->c};
    w->size.scale = p->scale;
    uint32_t mask = XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY |
        XCB_EVENT_MASK_FOCUS_CHANGE | XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_KEY_PRESS |
        XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
        XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_LEAVE_WINDOW | XCB_EVENT_MASK_ENTER_WINDOW;
    if (!check(p, xcb_create_window_checked(p->c, XCB_COPY_FROM_PARENT, x->id, p->screen->root,
            0, 0, (uint16_t)w->size.width, (uint16_t)w->size.height, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
            p->screen->root_visual, XCB_CW_EVENT_MASK, &mask))) return fj_fail("Cannot create X11 window");
    property(w, p->atom[PROTOCOLS], XCB_ATOM_ATOM, 32, 1, &p->atom[DELETE_WINDOW]);
    uint32_t pid = (uint32_t)getpid();
    property(w, p->atom[PID], XCB_ATOM_CARDINAL, 32, 1, &pid);
    char cls[512];
    size_t n = strlen(w->app->id) + 1;
    memcpy(cls, w->app->id, n);
    memcpy(cls+n, w->app->id, n);
    property(w, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8, (uint32_t)(2*n), cls);
    if (w->desc.flags & FJ_BORDERLESS) {
        const uint32_t hints[] = {2, 0, 0, 0, 0};
        property(w, p->atom[MOTIF], p->atom[MOTIF], 32, 5, hints);
    }
    uint32_t hints[18] = {1u << 4};
    hints[5] = w->desc.min_width ? (uint32_t)w->desc.min_width : 1;
    hints[6] = w->desc.min_height ? (uint32_t)w->desc.min_height : 1;
    if (w->desc.flags & FJ_FIXED_SIZE) {
        hints[0] |= 1u << 5;
        hints[5] = hints[7] = (uint32_t)w->size.width;
        hints[6] = hints[8] = (uint32_t)w->size.height;
    }
    property(w, XCB_ATOM_WM_NORMAL_HINTS, XCB_ATOM_WM_SIZE_HINTS, 32, 18, hints);
    return title(w, name);
}

static void destroy_window(fj_window *w)
{
    if (!win(w)) return;
    xcb_destroy_window(server(w)->c, win(w)->id);
    xcb_flush(server(w)->c);
    free(win(w));
}

static bool allocate(fj_window *w, fj_slot *s, size_t bytes)
{
    x11_app *p = server(w);
    if (p->shm_event) {
        int fd = fj_shm(bytes, &s->surface.pixels);
        if (fd >= 0) {
            xcb_shm_seg_t id = xcb_generate_id(p->c);
            /* XCB takes ownership of the fd, including on failure. */
            if (check(p, xcb_shm_attach_fd_checked(p->c, id, fd, 1))) {
                s->handle = id;
                w->async = true;
                return true;
            }
            fj_unmap(s);
        }
    }
    s->surface.pixels = calloc(bytes / sizeof(uint32_t), sizeof(uint32_t));
    return s->surface.pixels || fj_fail("Cannot allocate X11 framebuffer");
}

static void release(fj_slot *s)
{
    if (s->handle) {
        xcb_shm_detach(server(s->owner)->c, (xcb_shm_seg_t)s->handle);
        fj_unmap(s);
    } else free(s->surface.pixels);
}

/* The non-SHM path also works over a forwarded display. Split requests in
   both axes to respect the server limit, without a second full-size image. */
static void put_image(fj_window *w, const fj_surface *s, fj_rect r)
{
    x11_app *p = server(w);
    size_t max_pixels = p->max_bytes / 4;
    for (int y = r.y; y < r.y + r.h;) {
        int rows = r.w == s->w ? (int)(max_pixels / s->w) : 1;
        if (!rows) rows = 1;
        if (rows > r.y + r.h - y) rows = r.y + r.h - y;
        for (int x = r.x; x < r.x + r.w;) {
            int n = r.x + r.w - x;
            if ((size_t)n > max_pixels) n = (int)max_pixels;
            const uint32_t *data = s->pixels + (size_t)y * s->w + x;
            xcb_put_image(p->c, XCB_IMAGE_FORMAT_Z_PIXMAP, win(w)->id, p->gc, (uint16_t)n,
                          (uint16_t)rows, (int16_t)x, (int16_t)y, 0, p->screen->root_depth,
                          (uint32_t)n * rows * 4, (const uint8_t *)data);
            x += n;
        }
        y += rows;
    }
}

static bool submit(fj_window *w, fj_slot *slot, const fj_damage *d)
{
    x11_app *p = server(w);
    fj_surface *s = &slot->surface;
    for (unsigned i = 0; i < d->count; ++i) {
        fj_rect r = d->rect[i];
        if (!slot->handle) { put_image(w, s, r); continue; }
        /* The final completion fences all earlier requests on this connection. */
        xcb_shm_put_image(p->c, win(w)->id, p->gc, (uint16_t)s->w, (uint16_t)s->h,
                          (uint16_t)r.x, (uint16_t)r.y, (uint16_t)r.w, (uint16_t)r.h,
                          (int16_t)r.x, (int16_t)r.y, p->screen->root_depth, XCB_IMAGE_FORMAT_Z_PIXMAP,
                          i + 1 == d->count, (xcb_shm_seg_t)slot->handle, 0);
        slot->busy = true;
    }
    return xcb_flush(p->c) > 0 || fj_fail("X11 framebuffer submission failed");
}

static void show(fj_window *w, bool visible)
{
    if (visible) xcb_map_window(server(w)->c, win(w)->id);
    else xcb_unmap_window(server(w)->c, win(w)->id);
    xcb_flush(server(w)->c);
}

static bool size_window(fj_window *w, int width, int height)
{
    uint32_t size[] = {(uint32_t)width, (uint32_t)height};
    xcb_configure_window(server(w)->c, win(w)->id, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
    return xcb_flush(server(w)->c) > 0 || fj_fail("X11 resize failed");
}

static void message(fj_window *w, int atom, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    x11_app *p = server(w);
    xcb_client_message_event_t e = {.response_type = XCB_CLIENT_MESSAGE, .format = 32,
        .window = win(w)->id, .type = p->atom[atom], .data.data32 = {a,b,c,d,1}};
    xcb_send_event(p->c, 0, p->screen->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
                   XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, (const char *)&e);
    xcb_flush(p->c);
}

static void state(fj_window *w, fj_state s)
{
    x11_app *p = server(w);
    if (s == FJ_MINIMIZED) { message(w, CHANGE_STATE, 3, 0, 0, 0); return; }
    if (w->state == FJ_MINIMIZED) show(w, true);
    if (!w->visible) {
        xcb_atom_t states[] = {p->atom[HORZ], p->atom[VERT]};
        property(w, p->atom[STATE], XCB_ATOM_ATOM, 32, s == FJ_MAXIMIZED ? 2 : 0, states);
    } else message(w, STATE, s == FJ_MAXIMIZED, p->atom[HORZ], p->atom[VERT], 1);
}

static void cursor(fj_window *w)
{
    xcb_cursor_t id = server(w)->cursor[fj_pointer_cursor(w)];
    if (win(w)->cursor == id) return;
    win(w)->cursor = id;
    xcb_change_window_attributes(server(w)->c, win(w)->id, XCB_CW_CURSOR, &id);
}

static bool capture(fj_window *w, bool on)
{
    x11_app *p = server(w);
    if (!on) { xcb_ungrab_pointer(p->c, XCB_CURRENT_TIME); return true; }
    xcb_grab_pointer_reply_t *r = xcb_grab_pointer_reply(p->c, xcb_grab_pointer(p->c, 0,
        win(w)->id, XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_BUTTON_PRESS |
        XCB_EVENT_MASK_BUTTON_RELEASE, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC,
        XCB_NONE, XCB_NONE, XCB_CURRENT_TIME), NULL);
    bool ok = r && r->status == XCB_GRAB_STATUS_SUCCESS;
    free(r);
    return ok || fj_fail("Cannot grab the X11 pointer");
}

static bool icon(fj_window *w, const fj_surface *s)
{
    size_t n = (size_t)s->w * s->h + 2;
    if (n > server(w)->max_bytes / 4) return fj_fail("Icon too large for X11 request");
    uint32_t *image = malloc(n * 4);
    if (!image) return fj_fail("Out of memory");
    image[0] = (uint32_t)s->w;
    image[1] = (uint32_t)s->h;
    for (int i = 0; i < s->h; ++i)
        memcpy(image + 2 + (size_t)i*s->w, s->pixels + (size_t)i*(s->pitch/4), (size_t)s->w*4);
    property(w, server(w)->atom[ICON], XCB_ATOM_CARDINAL, 32, (uint32_t)n, image);
    free(image);
    return true;
}

static fj_window *find(fj_app *a, xcb_window_t id)
{
    for (fj_window *w = a->windows; w; w = w->next)
        if (win(w)->id == id) return w;
    return NULL;
}

static void window_state(fj_window *w)
{
    x11_app *p = server(w);
    xcb_get_property_reply_t *r = xcb_get_property_reply(p->c, xcb_get_property(p->c,
        0, win(w)->id, p->atom[STATE], XCB_ATOM_ATOM, 0, 64), NULL);
    if (!r) return;
    bool x = false, y = false;
    const uint32_t *values = xcb_get_property_value(r);
    for (int i = 0; i < xcb_get_property_value_length(r) / 4; ++i) {
        x |= values[i] == p->atom[HORZ];
        y |= values[i] == p->atom[VERT];
    }
    free(r);
    win(w)->maximized = x && y;
    if (win(w)->mapped) fj_state_changed(w, x && y ? FJ_MAXIMIZED : FJ_NORMAL);
}

static void dispatch(fj_app *a, xcb_generic_event_t *ev)
{
    x11_app *p = a->platform;
    uint8_t type = ev->response_type & 127;
    if (!type) return; /* Asynchronous errors can refer to retired windows. */
    if (type == p->shm_event) {
        const xcb_shm_completion_event_t *e = (const void *)ev;
        fj_window *w = find(a, e->drawable);
        if (w && !(ev->response_type & 128)) {
            for (size_t i = 0; i < FJ_COUNT(w->buffers); ++i)
                if (w->buffers[i].handle == e->shmseg) fj_available(&w->buffers[i]);
        }
        return;
    }
    if (type == p->xkb_event) {
        const xcb_xkb_state_notify_event_t *e = (const void *)ev;
        if (e->xkbType == XCB_XKB_STATE_NOTIFY)
            xkb_state_update_mask(p->keys.state, e->baseMods, e->latchedMods, e->lockedMods,
                                  e->baseGroup, e->latchedGroup, e->lockedGroup);
        else if (e->xkbType == XCB_XKB_MAP_NOTIFY || e->xkbType == XCB_XKB_NEW_KEYBOARD_NOTIFY)
            load_keys(p);
        return;
    }
    if (fj_x11_selection(a, ev)) return;
    fj_window *w;
    switch (type) {
    case XCB_KEY_PRESS: case XCB_KEY_RELEASE: {
        const xcb_key_press_event_t *e = (const void *)ev;
        if ((w = find(a, e->event))) fj_xkb_key(&p->keys, w, e->detail, type == XCB_KEY_PRESS, false);
        break;
    }
    case XCB_MOTION_NOTIFY: case XCB_BUTTON_PRESS: case XCB_BUTTON_RELEASE: case XCB_ENTER_NOTIFY: {
        const xcb_button_press_event_t *e = (const void *)ev;
        if (!(w = find(a, e->event))) break;
        w->mods = fj_xkb_mods(&p->keys);
        int x = e->event_x, y = e->event_y;
        unsigned b = e->detail;
        if (type == XCB_MOTION_NOTIFY || type == XCB_ENTER_NOTIFY) {
            fj_mouse(w, FJ_MOUSE_MOVE, x, y, 0, 0, 0);
            cursor(w);
        } else if (b >= 4 && b <= 7) {
            if (type == XCB_BUTTON_PRESS)
                fj_mouse(w, FJ_WHEEL, x, y, 0, (float)((b == 7) - (b == 6)), (float)((b == 4) - (b == 5)));
        } else {
            fj_hit hit = b == 1 && type == XCB_BUTTON_PRESS ? fj_hit_at(w, x, y) : FJ_CLIENT;
            if (hit != FJ_CLIENT) {
                static const uint32_t directions[] = {0,8,1,5,7,3,0,2,6,4};
                xcb_ungrab_pointer(p->c, e->time);
                message(w, MOVE_RESIZE, (uint32_t)e->root_x, (uint32_t)e->root_y, directions[hit], 1);
            } else fj_mouse(w, type == XCB_BUTTON_PRESS ? FJ_MOUSE_DOWN : FJ_MOUSE_UP,
                            x, y, b > 7 ? b - 4 : b, 0, 0);
        }
        break;
    }
    case XCB_LEAVE_NOTIFY:
        if ((w = find(a, ((xcb_leave_notify_event_t *)ev)->event))) fj_notify(w, FJ_MOUSE_LEAVE);
        break;
    case XCB_FOCUS_IN: case XCB_FOCUS_OUT: {
        const xcb_focus_in_event_t *e = (const void *)ev;
        if (e->mode == XCB_NOTIFY_MODE_GRAB || e->mode == XCB_NOTIFY_MODE_UNGRAB) break;
        if ((w = find(a, e->event))) {
            if (type == XCB_FOCUS_OUT) fj_xkb_reset(&p->keys);
            fj_focus(w, type == XCB_FOCUS_IN);
        }
        break;
    }
    case XCB_EXPOSE: {
        const xcb_expose_event_t *e = (const void *)ev;
        if (!e->count && (w = find(a, e->window))) {
            w->invalid = true;
            fj_notify(w, FJ_EXPOSE);
        }
        break;
    }
    case XCB_CONFIGURE_NOTIFY: {
        const xcb_configure_notify_event_t *e = (const void *)ev;
        if ((w = find(a, e->window)))
            fj_resize(w, (fj_size){e->width, e->height, e->width, e->height, p->scale});
        break;
    }
    case XCB_MAP_NOTIFY: case XCB_UNMAP_NOTIFY:
        if ((w = find(a, ((xcb_map_notify_event_t *)ev)->window))) {
            win(w)->mapped = type == XCB_MAP_NOTIFY;
            if (w->visible) fj_state_changed(w, !win(w)->mapped ? FJ_MINIMIZED :
                                            win(w)->maximized ? FJ_MAXIMIZED : FJ_NORMAL);
        }
        break;
    case XCB_PROPERTY_NOTIFY: {
        const xcb_property_notify_event_t *e = (const void *)ev;
        if (e->atom == p->atom[STATE] && (w = find(a, e->window))) window_state(w);
        break;
    }
    case XCB_CLIENT_MESSAGE: {
        const xcb_client_message_event_t *e = (const void *)ev;
        if (e->type == p->atom[PROTOCOLS] && e->data.data32[0] == p->atom[DELETE_WINDOW] &&
            (w = find(a, e->window))) fj_notify(w, FJ_CLOSE);
        break;
    }
    }
}

static bool pump(fj_app *a, int ms)
{
    x11_app *p = a->platform;
    if (p->send_deadline) {
        int left = fj_remaining(p->send_deadline);
        if (!left) fj_x11_finish_send(p);
        else if (ms < 0 || ms > left) ms = left;
    }
    xcb_flush(p->c);
    xcb_generic_event_t *ev = xcb_poll_for_event(p->c);
    if (!ev && xcb_connection_has_error(p->c)) return fj_fail("X11 display disconnected");
    struct pollfd fds[] = {{xcb_get_file_descriptor(p->c), POLLIN, 0}, {a->reader, POLLIN, 0}};
    int rc = poll(fds, 2, ev ? 0 : ms);
    if (rc < 0 && errno != EINTR) { free(ev); return fj_fail("X11 poll: %s", strerror(errno)); }
    if (fds[1].revents && !fj_signal_wait(a, 0)) { free(ev); return false; }
    for (unsigned i = 0; i < 128; ++i) {
        if (!ev) ev = xcb_poll_for_event(p->c);
        if (!ev) break;
        dispatch(a, ev);
        free(ev);
        ev = NULL;
    }
    xcb_flush(p->c);
    return !xcb_connection_has_error(p->c) || fj_fail("X11 display disconnected");
}

const fj_ops fj_x11_ops = {
    .driver = FJ_X11, .open = open_app, .close = close_app, .pump = pump,
    .create = create_window, .destroy = destroy_window, .title = title, .size = size_window,
    .state = state, .show = show, .cursor = cursor, .capture = capture, .icon = icon,
    .allocate = allocate, .release = release, .submit = submit,
    .copy = fj_x11_copy, .paste = fj_x11_paste, .cancel_paste = fj_x11_cancel
};
