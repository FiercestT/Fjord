#include "wayland.h"
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>

static fj_wl_clipboard *clipboard(fj_app *a) { return &((way_app *)a->platform)->clip; }

static const char *const text_types[] = {
    "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "text/plain;charset=UTF-8"
};

static void offer_type(void *data, struct wl_data_offer *proxy, const char *type)
{
    (void)proxy;
    fj_offer *offer = data;
    for (size_t i = 0; i < FJ_COUNT(text_types); ++i) {
        if (offer->mime == text_types[i]) break;
        if (!strcmp(type, text_types[i])) { offer->mime = text_types[i]; break; }
    }
    if (!strncmp(type, "image/", 6)) offer->image = true;
}

static void ignore_action(void *data, struct wl_data_offer *offer, uint32_t action)
{ (void)data; (void)offer; (void)action; }

static const struct wl_data_offer_listener offer_events = {
    .offer = offer_type, .source_actions = ignore_action, .action = ignore_action
};

static void drop(fj_offer **slot)
{
    if (!*slot) return;
    wl_data_offer_destroy((*slot)->proxy);
    free(*slot);
    *slot = NULL;
}

static void offered(void *data, struct wl_data_device *device, struct wl_data_offer *proxy)
{
    (void)device;
    fj_wl_clipboard *c = data;
    drop(&c->next);
    c->next = calloc(1, sizeof(*c->next));
    if (!c->next) { wl_data_offer_destroy(proxy); return; }
    c->next->proxy = proxy;
    wl_data_offer_add_listener(proxy, &offer_events, c->next);
}

static void take(fj_wl_clipboard *c, fj_offer **dst, struct wl_data_offer *proxy)
{
    drop(dst);
    if (c->next && c->next->proxy == proxy) {
        *dst = c->next;
        c->next = NULL;
    }
}

static void selection(void *data, struct wl_data_device *device, struct wl_data_offer *proxy)
{
    (void)device;
    fj_wl_clipboard *c = data;
    take(c, &c->selection, proxy);
}

static void enter(void *data, struct wl_data_device *device, uint32_t serial, struct wl_surface *surface,
                  wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer)
{
    (void)device; (void)surface; (void)x; (void)y;
    fj_wl_clipboard *c = data;
    take(c, &c->drag, offer);
    if (c->drag) wl_data_offer_accept(c->drag->proxy, serial, NULL);
}

static void leave(void *data, struct wl_data_device *device)
{ (void)device; drop(&((fj_wl_clipboard *)data)->drag); }

static void motion(void *data, struct wl_data_device *dev, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{ (void)data; (void)dev; (void)time; (void)x; (void)y; }

static const struct wl_data_device_listener device_events = {
    .data_offer = offered, .selection = selection, .enter = enter,
    .leave = leave, .drop = leave, .motion = motion
};

static void finish_send(fj_wl_clipboard *c)
{
    if (c->output >= 0) close(c->output);
    c->output = -1;
    c->deadline = 0;
}

static void send_data(void *data, struct wl_data_source *source, const char *mime, int32_t fd)
{
    fj_app *a = data;
    fj_wl_clipboard *c = clipboard(a);
    bool supported = false;
    for (size_t i = 0; i < FJ_COUNT(text_types); ++i) supported |= !strcmp(mime, text_types[i]);
    if (source != c->source || !supported || !a->local_text || c->output >= 0 ||
        fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
        close(fd);
        return;
    }
    c->output = fd;
    c->sent = 0;
    c->length = strlen(a->local_text);
    c->deadline = fj_time_ns() + 5000 * FJ_NS_MS;
}

static void cancelled(void *data, struct wl_data_source *source)
{
    fj_app *a = data;
    fj_wl_clipboard *c = clipboard(a);
    if (c->source == source) {
        c->source = NULL;
        finish_send(c);
        free(a->local_text);
        a->local_text = NULL;
    }
    wl_data_source_destroy(source);
}

static void target(void *data, struct wl_data_source *s, const char *mime)
{ (void)data; (void)s; (void)mime; }

static const struct wl_data_source_listener source_events = {
    .target = target, .send = send_data, .cancelled = cancelled
};

void fj_wl_data_device(fj_app *a)
{
    way_app *p = a->platform;
    fj_wl_clipboard *c = &p->clip;
    if (c->device || !p->seat || !c->manager) return;
    c->device = wl_data_device_manager_get_data_device(c->manager, p->seat);
    if (c->device) wl_data_device_add_listener(c->device, &device_events, c);
}

void fj_wl_cancel(fj_app *a)
{
    fj_wl_clipboard *c = clipboard(a);
    if (c->input >= 0) close(c->input);
    c->input = -1;
    free(c->received.data);
    c->received = (fj_bytes){0};
}

void fj_wl_data_free(fj_app *a)
{
    fj_wl_clipboard *c = clipboard(a);
    fj_wl_cancel(a);
    finish_send(c);
    drop(&c->selection);
    drop(&c->next);
    drop(&c->drag);
    if (c->source) wl_data_source_destroy(c->source);
    if (c->device) wl_data_device_release(c->device);
    c->device = NULL;
    c->source = NULL;
    c->serial = 0;
}

bool fj_wl_copy(fj_app *a, const char *text)
{
    fj_wl_clipboard *c = clipboard(a);
    if (!c->device || !c->serial) return fj_fail("Wayland clipboard needs a recent input event");
    char *value = fj_strdup(text);
    if (!value) return false;
    struct wl_data_source *source = wl_data_device_manager_create_data_source(c->manager);
    if (!source) { free(value); return fj_fail("Cannot create Wayland data source"); }
    finish_send(c);
    if (c->source) wl_data_source_destroy(c->source);
    free(a->local_text);
    a->local_text = value;
    c->source = source;
    wl_data_source_add_listener(source, &source_events, a);
    for (size_t i = 0; i < FJ_COUNT(text_types); ++i) wl_data_source_offer(source, text_types[i]);
    wl_data_device_set_selection(c->device, source, c->serial);
    return true;
}

bool fj_wl_paste(fj_app *a)
{
    fj_wl_clipboard *c = clipboard(a);
    if (c->source && a->local_text) {
        fj_clipboard_done(a, fj_strdup(a->local_text), false);
        return true;
    }
    if (!c->selection || !c->selection->mime) {
        fj_clipboard_done(a, NULL, c->selection && c->selection->image);
        return true;
    }
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) < 0) return fj_fail("Clipboard pipe: %s", strerror(errno));
    if (fcntl(fd[0], F_SETFL, O_NONBLOCK) < 0) {
        close(fd[0]); close(fd[1]);
        return fj_fail("Cannot set clipboard pipe nonblocking");
    }
    c->input = fd[0];
    wl_data_offer_receive(c->selection->proxy, c->selection->mime, fd[1]);
    close(fd[1]);
    return true;
}

/* A peer is free to close its pipe. Never change the host application's
   signal dispositions, or consume a SIGPIPE it already had pending. */
static ssize_t write_pipe(int fd, const char *s, size_t n)
{
    sigset_t mask, old, pending;
    sigemptyset(&mask);
    sigaddset(&mask, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &mask, &old)) { errno = EIO; return -1; }
    sigpending(&pending);
    ssize_t wrote = write(fd, s, n);
    int saved = errno;
    if (wrote < 0 && saved == EPIPE && !sigismember(&pending, SIGPIPE)) {
        struct timespec zero = {0};
        while (sigtimedwait(&mask, NULL, &zero) < 0 && errno == EINTR) {}
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    errno = saved;
    return wrote;
}

void fj_wl_transfer(fj_app *a, int input, int output)
{
    fj_wl_clipboard *c = clipboard(a);
    if (c->deadline && fj_time_ns() >= c->deadline) finish_send(c);
    if (output >= 0 && output == c->output) {
        ssize_t n = write_pipe(output, a->local_text + c->sent, c->length - c->sent);
        if (n > 0) c->sent += (size_t)n;
        if (c->sent == c->length || (n < 0 && errno != EINTR && errno != EAGAIN)) finish_send(c);
    }
    if (input < 0 || input != c->input) return;
    char buf[16384];
    ssize_t n = read(input, buf, sizeof(buf));
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
    char *result = NULL;
    if (n >= 0 && fj_append(&c->received, buf, (size_t)n)) {
        if (n) return;
        result = c->received.data;
        c->received.data = NULL;
    }
    fj_wl_cancel(a);
    fj_clipboard_done(a, result, false);
}
