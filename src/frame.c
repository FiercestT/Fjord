#include "internal.h"

/* A single allocation/SHM pool must fit a signed protocol byte count. */
bool fj_extent(int width, int height, size_t *bytes)
{
    if (width < 1 || height < 1 || width > FJ_MAX_DIM || height > FJ_MAX_DIM ||
        width > INT_MAX / 4 / height) return false;
    if (bytes) *bytes = (size_t)width * 4 * height;
    return true;
}

bool fj_valid_surface(const fj_surface *s)
{
    return s && s->pixels && fj_extent(s->w, s->h, NULL) && s->pitch >= s->w * 4 &&
           !(s->pitch & 3) && (size_t)s->pitch <= SIZE_MAX / (size_t)s->h;
}

bool fj_intersect(fj_rect a, fj_rect b, fj_rect *out)
{
    int x = a.x > b.x ? a.x : b.x;
    int y = a.y > b.y ? a.y : b.y;
    int64_t ar = (int64_t)a.x + a.w, ab = (int64_t)a.y + a.h;
    int64_t br = (int64_t)b.x + b.w, bb = (int64_t)b.y + b.h;
    int64_t w = (ar < br ? ar : br) - x;
    int64_t h = (ab < bb ? ab : bb) - y;
    bool ok = w > 0 && h > 0;
    if (out) *out = ok ? (fj_rect){x, y, (int)w, (int)h} : (fj_rect){0};
    return ok;
}

/* Merge adjoining rows but keep distant changes (a caret and title, for
   example) separate. The work per addition stays bounded under a flood. */
void fj_add_damage(fj_damage *d, fj_rect r)
{
    if (r.w <= 0 || r.h <= 0) return;
    for (unsigned i = d->count; i > 0; --i) {
        fj_rect *p = &d->rect[i - 1];
        if ((p->x + p->w < r.x || r.x + r.w < p->x ||
             p->y + p->h < r.y || r.y + r.h < p->y) &&
            !(i == 1 && d->count == FJ_COUNT(d->rect))) continue;
        int right = p->x + p->w, bottom = p->y + p->h;
        if (r.x < p->x) p->x = r.x;
        if (r.y < p->y) p->y = r.y;
        if (r.x + r.w > right) right = r.x + r.w;
        if (r.y + r.h > bottom) bottom = r.y + r.h;
        p->w = right - p->x;
        p->h = bottom - p->y;
        return;
    }
    d->rect[d->count++] = r;
}

static void discard(fj_slot *slot)
{
    if (!slot->surface.pixels) return;
    const fj_ops *ops = slot->owner->app->ops;
    if (ops->release) ops->release(slot);
    else free(slot->surface.pixels);
    *slot = (fj_slot){0};
}

void fj_trim_buffers(fj_window *w)
{
    /* X11 normally releases the front as soon as it has copied it. Some
       compositors retain the front indefinitely. Keep one writable buffer
       in either case so the next keystroke doesn't have to allocate. */
    bool writable = w->front && !w->front->busy;
    for (size_t i = 0; i < FJ_COUNT(w->buffers); ++i) {
        fj_slot *slot = &w->buffers[i];
        if (slot == w->front || slot == w->drawing || slot->busy || !slot->surface.pixels) continue;
        if (writable) discard(slot);
        else writable = true;
    }
}

void fj_release_buffers(fj_window *w)
{
    for (size_t i = 0; i < FJ_COUNT(w->buffers); ++i) discard(&w->buffers[i]);
    w->drawing = w->front = NULL;
    w->pending.count = 0;
    w->invalid = true;
}

static fj_slot *available(fj_window *w)
{
    if (w->front && !w->front->busy) return w->front;
    for (size_t i = 0; i < FJ_COUNT(w->buffers); ++i)
        if (!w->buffers[i].busy) return &w->buffers[i];
    return NULL;
}

fj_surface *fj_frame(fj_window *w)
{
    if (!w) { fj_fail("Expected a window"); return NULL; }
    if (w->drawing) return &w->drawing->surface;
    fj_slot *slot = available(w);
    if (!slot) {
        fj_fail("No writable buffer");
        return NULL;
    }
    fj_surface *s = &slot->surface;
    if (!s->pixels) {
        size_t bytes;
        if (!fj_extent(w->size.pixel_width, w->size.pixel_height, &bytes)) {
            fj_fail("Window dimensions exceed the framebuffer limit");
            return NULL;
        }
        slot->owner = w;
        s->w = w->size.pixel_width;
        s->h = w->size.pixel_height;
        s->pitch = s->w * 4;
        if (w->app->ops->allocate) {
            if (!w->app->ops->allocate(w, slot, bytes)) return NULL;
        } else s->pixels = calloc(1, bytes);
        if (!s->pixels) {
            fj_fail("Out of memory allocating framebuffer");
            return NULL;
        }
        if (w->front) fj_add_damage(&slot->stale, (fj_rect){0, 0, s->w, s->h});
    }
    /* Copy only changes this released slot missed while the compositor
       owned it. The last submitted slot is always safe to read. */
    if (w->front && w->front != slot) {
        for (unsigned i = 0; i < slot->stale.count; ++i) {
            fj_rect r = slot->stale.rect[i];
            for (int y = r.y; y < r.y + r.h; ++y) {
                size_t pos = (size_t)y * s->w + r.x;
                memcpy(s->pixels + pos, w->front->surface.pixels + pos, (size_t)r.w * 4);
            }
        }
    }
    slot->stale.count = 0;
    s->clip = (fj_rect){0, 0, s->w, s->h};
    w->drawing = slot;
    return s;
}

bool fj_submit(fj_window *w)
{
    if (!w->front || !w->pending.count || !w->configured || w->drawing) return true;
    /* Reserve one writable slot even when the compositor stops reading.
       Under pressure combine pending updates instead of blocking input. */
    if (w->async) {
        unsigned busy = 0;
        for (size_t i = 0; i < FJ_COUNT(w->buffers); ++i) busy += w->buffers[i].busy;
        if (busy >= FJ_COUNT(w->buffers) - 1) return true;
    }
    if (w->app->ops->submit && !w->app->ops->submit(w, w->front, &w->pending))
        return false;
    w->pending.count = 0;
    return true;
}

void fj_available(fj_slot *slot)
{
    fj_window *w = slot->owner;
    slot->busy = false;
    if (!fj_submit(w)) w->app->failed = true;
    unsigned allocated = 0;
    for (size_t i = 0; i < FJ_COUNT(w->buffers); ++i)
        allocated += w->buffers[i].surface.pixels != NULL;
    if (allocated > 2 || (allocated == 2 && !w->front->busy))
        w->app->trim_deadline = fj_time_ns() + 250 * FJ_NS_MS;
}

bool fj_present(fj_window *w, const fj_rect *rects, size_t count)
{
    if (!w || !w->drawing) return fj_fail("Call fj_frame before fj_present");
    if (count && !rects) return fj_fail("Missing damage rectangles");
    fj_slot *slot = w->drawing;
    fj_rect bounds = {0, 0, slot->surface.w, slot->surface.h};
    if (!count || w->invalid) {
        rects = &bounds;
        count = 1;
        w->pending.count = 0;
    }
    for (size_t i = 0; i < count; ++i) {
        fj_rect r;
        if (!fj_intersect(rects[i], bounds, &r)) continue;
        fj_add_damage(&w->pending, r);
        if (w->async) {
            for (size_t j = 0; j < FJ_COUNT(w->buffers); ++j) {
                fj_slot *other = &w->buffers[j];
                if (other != slot && other->surface.pixels) fj_add_damage(&other->stale, r);
            }
        }
    }
    w->drawing = NULL;
    if (w->pending.count) w->front = slot;
    w->invalid = false;
    return fj_submit(w);
}
