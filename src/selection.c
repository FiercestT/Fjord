/* ICCCM selection transfers. All waits are serviced by the main event pump.
   A separate requestor window makes stale replies harmless after a timeout. */
#include "x11.h"

bool fj_x11_copy(fj_app *a, const char *text)
{
    x11_app *p = a->platform;
    char *value = fj_strdup(text);
    if (!value) return false;
    xcb_set_selection_owner(p->c, p->owner, p->atom[CLIPBOARD], XCB_CURRENT_TIME);
    xcb_get_selection_owner_reply_t *r = xcb_get_selection_owner_reply(p->c,
        xcb_get_selection_owner(p->c, p->atom[CLIPBOARD]), NULL);
    bool ok = r && r->owner == p->owner;
    free(r);
    if (!ok) { free(value); return fj_fail("Cannot own the X11 clipboard"); }
    free(a->local_text);
    a->local_text = value;
    return true;
}

static void convert(x11_app *p, xcb_atom_t target)
{
    p->target = target;
    xcb_convert_selection(p->c, p->requester, p->atom[CLIPBOARD], target, p->atom[TRANSFER], XCB_CURRENT_TIME);
}

bool fj_x11_paste(fj_app *a)
{
    x11_app *p = a->platform;
    p->requester = xcb_generate_id(p->c);
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(p->c, 0, p->requester, p->screen->root, 0, 0, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, 0, XCB_CW_EVENT_MASK, &mask);
    convert(p, p->atom[TARGETS]);
    xcb_flush(p->c);
    return true;
}

void fj_x11_cancel(fj_app *a)
{
    x11_app *p = a->platform;
    if (p->requester) xcb_destroy_window(p->c, p->requester);
    p->requester = 0;
    free(p->received.data);
    p->received = (fj_bytes){0};
    p->incremental = false;
}

static void complete(fj_app *a, bool image)
{
    x11_app *p = a->platform;
    char *s = p->received.data;
    p->received.data = NULL;
    if (s && p->target == XCB_ATOM_STRING) {
        /* ICCCM STRING uses ISO-8859-1, not UTF-8. */
        char *utf8 = malloc(p->received.length * 2 + 1);
        if (utf8) {
            size_t n = 0;
            for (size_t i = 0; i < p->received.length; ++i)
                n += fj_utf8_encode((unsigned char)s[i], utf8 + n);
            utf8[n] = 0;
        }
        free(s);
        s = utf8;
    }
    fj_x11_cancel(a);
    fj_clipboard_done(a, s, image);
}

static void failed(fj_app *a)
{
    fj_x11_cancel(a);
    fj_clipboard_done(a, NULL, false);
}

static void receive(fj_app *a, bool chunk)
{
    x11_app *p = a->platform;
    xcb_get_property_reply_t *r = xcb_get_property_reply(p->c, xcb_get_property(p->c, 1,
        p->requester, p->atom[TRANSFER], XCB_GET_PROPERTY_TYPE_ANY, 0, FJ_CLIP_LIMIT / 4), NULL);
    if (!r || r->bytes_after) { free(r); failed(a); return; }
    const void *v = xcb_get_property_value(r);
    size_t n = (size_t)xcb_get_property_value_length(r);
    if (!chunk && p->target == p->atom[TARGETS]) {
        bool image = false;
        xcb_atom_t preferred[] = {p->atom[UTF8], p->atom[TEXT_UTF8], p->atom[TEXT_PLAIN], XCB_ATOM_STRING};
        size_t best = FJ_COUNT(preferred);
        if (r->format == 32 && r->type == XCB_ATOM_ATOM) {
            const xcb_atom_t *list = v;
            for (size_t i = 0; i < n / 4; ++i) {
                for (size_t j = 0; j < best; ++j) if (list[i] == preferred[j]) best = j;
                for (int j = PNG; j <= WEBP; ++j) image |= list[i] == p->atom[j];
            }
        }
        if (best < FJ_COUNT(preferred)) convert(p, preferred[best]);
        else complete(a, image);
    } else if (!chunk && r->type == p->atom[INCR]) p->incremental = true;
    else if (r->format != 8 || !fj_append(&p->received, v, n)) failed(a);
    else if (!chunk || !n) complete(a, false);
    free(r);
}

void fj_x11_finish_send(x11_app *p)
{
    if (p->receiver && p->receiver != p->requester) {
        uint32_t mask = 0;
        xcb_change_window_attributes(p->c, p->receiver, XCB_CW_EVENT_MASK, &mask);
    }
    free(p->outgoing);
    p->outgoing = NULL;
    p->receiver = 0;
    p->send_deadline = 0;
}

static void send_chunk(x11_app *p)
{
    size_t n = p->total - p->offset;
    if (n > p->max_bytes) n = p->max_bytes;
    xcb_change_property(p->c, XCB_PROP_MODE_REPLACE, p->receiver, p->property,
                        p->sending, 8, (uint32_t)n, p->outgoing + p->offset);
    p->offset += n;
    if (!n) fj_x11_finish_send(p);
}

static void offer(fj_app *a, const xcb_selection_request_event_t *e)
{
    x11_app *p = a->platform;
    xcb_atom_t prop = e->property ? e->property : e->target;
    xcb_selection_notify_event_t reply = {.response_type = XCB_SELECTION_NOTIFY,
        .time = e->time, .requestor = e->requestor, .selection = e->selection, .target = e->target};
    xcb_atom_t types[] = {p->atom[TARGETS], p->atom[UTF8], p->atom[TEXT_UTF8], p->atom[TEXT_PLAIN]};
    if (a->local_text && e->selection == p->atom[CLIPBOARD] && e->owner == p->owner) {
        if (e->target == types[0]) {
            xcb_change_property(p->c, XCB_PROP_MODE_REPLACE, e->requestor, prop,
                                XCB_ATOM_ATOM, 32, (uint32_t)FJ_COUNT(types), types);
            reply.property = prop;
        } else if (e->target == types[1] || e->target == types[2] || e->target == types[3]) {
            uint32_t n = (uint32_t)strlen(a->local_text);
            if (n <= p->max_bytes) {
                xcb_change_property(p->c, XCB_PROP_MODE_REPLACE, e->requestor, prop, e->target, 8, n, a->local_text);
                reply.property = prop;
            } else if (!p->receiver && (p->outgoing = fj_strdup(a->local_text))) {
                p->offset = 0;
                p->total = n;
                p->receiver = e->requestor;
                p->property = prop;
                p->sending = e->target;
                p->send_deadline = fj_time_ns() + 5000 * FJ_NS_MS;
                uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
                xcb_change_window_attributes(p->c, p->receiver, XCB_CW_EVENT_MASK, &mask);
                xcb_change_property(p->c, XCB_PROP_MODE_REPLACE, p->receiver, prop, p->atom[INCR], 32, 1, &n);
                reply.property = prop;
            }
        }
    }
    /* SendEvent always reads a full 32-byte wire event. */
    char wire[32] = {0};
    memcpy(wire, &reply, sizeof(reply));
    xcb_send_event(p->c, 0, e->requestor, XCB_EVENT_MASK_NO_EVENT, wire);
}

bool fj_x11_selection(fj_app *a, xcb_generic_event_t *ev)
{
    x11_app *p = a->platform;
    switch (ev->response_type & 127) {
    case XCB_SELECTION_REQUEST: offer(a, (const void *)ev); return true;
    case XCB_SELECTION_CLEAR:
        free(a->local_text);
        a->local_text = NULL;
        return true;
    case XCB_SELECTION_NOTIFY: {
        const xcb_selection_notify_event_t *e = (const void *)ev;
        if (!p->requester || p->incremental || e->requestor != p->requester || e->selection != p->atom[CLIPBOARD] ||
            e->target != p->target) return true;
        if (e->property == p->atom[TRANSFER]) receive(a, false);
        else if (p->target == p->atom[TARGETS]) convert(p, p->atom[UTF8]);
        else failed(a);
        return true;
    }
    case XCB_PROPERTY_NOTIFY: {
        const xcb_property_notify_event_t *e = (const void *)ev;
        if (p->requester && e->window == p->requester && e->atom == p->atom[TRANSFER] &&
            p->incremental && e->state == XCB_PROPERTY_NEW_VALUE) receive(a, true);
        else if (p->receiver && e->window == p->receiver && e->atom == p->property &&
                 e->state == XCB_PROPERTY_DELETE) send_chunk(p);
        else return false;
        return true;
    }
    default: return false;
    }
}
