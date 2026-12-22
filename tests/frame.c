/* A deterministic compositor: release buffers late, and out of order.
   The producer must never overwrite one we own, even during a long stall. */
#include "test.h"
#include "internal.h"

enum { WIDTH = 37, HEIGHT = 21, PIXELS = WIDTH * HEIGHT };
static uint32_t expected[PIXELS], captured[PIXELS], held[4][PIXELS];
static unsigned submissions;
static bool submitted[4];

const char *fj_error(void) { return "buffer invariant"; }
bool fj_fail(const char *msg, ...) { (void)msg; return false; }
uint64_t fj_time_ns(void) { return 1234; }

static bool submit(fj_window *w, fj_slot *s, const fj_damage *d)
{
    size_t slot = (size_t)(s - w->buffers);
    CHECK(!s->busy && !submitted[slot] && d->count > 0 && d->count <= 16);
    CHECK(!memcmp(expected, s->surface.pixels, sizeof(expected)));
    for (unsigned i = 0; i < d->count; ++i) {
        fj_rect r = d->rect[i];
        CHECK(r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0);
        CHECK(r.x + r.w <= WIDTH && r.y + r.h <= HEIGHT);
        for (int y = r.y; y < r.y + r.h; ++y) {
            int offset = y * WIDTH + r.x;
            memcpy(captured + offset, s->surface.pixels + offset, (size_t)r.w * 4);
        }
    }
    CHECK(!memcmp(expected, captured, sizeof(expected)));
    memcpy(held[slot], expected, sizeof(expected));
    submitted[slot] = s->busy = true;
    ++submissions;
    return true;
}

static void give_back(fj_window *w, size_t index)
{
    fj_slot *slot = &w->buffers[index];
    if (!submitted[index]) return;
    CHECK(slot->busy && !memcmp(held[index], slot->surface.pixels, sizeof(expected)));
    submitted[index] = false;
    fj_available(slot);
}

int main(void)
{
    const fj_ops ops = {.submit = submit};
    fj_app app = {.ops = &ops};
    fj_window w = {.app = &app, .async = true, .invalid = true,
                   .size = {WIDTH, HEIGHT, WIDTH, HEIGHT, 1}};
    for (unsigned i = 0; i < 2500; ++i) {
        fj_surface *s = fj_frame(&w);
        CHECK(s && s == fj_frame(&w) && !w.drawing->busy);
        CHECK(!memcmp(expected, s->pixels, sizeof(expected)));
        unsigned x = (i * 11) % WIDTH, y = (i * 17) % HEIGHT;
        fj_rect r = {(int)x, (int)y, 1, 1};
        expected[y * WIDTH + x] = s->pixels[y * WIDTH + x] = i + 1;
        CHECK(fj_present(&w, &r, 1));
        if (i == 7) {
            CHECK(!submissions); /* not yet configured */
            w.configured = true;
            CHECK(fj_submit(&w));
        }
        if (i == 100) CHECK(submissions == 3);
        if (i % 89 == 0) fj_trim_buffers(&w);
        if (i > 100 && i % 5 == 0) give_back(&w, i % 4);
        if (i > 100 && i % 11 == 0) give_back(&w, (i + 1) % 4);
        for (int j = 0; j < 4; ++j) {
            if (submitted[j]) CHECK(!memcmp(w.buffers[j].surface.pixels, held[j], sizeof(expected)));
        }
    }
    for (int i = 0; i < 8; ++i) give_back(&w, i % 4);
    CHECK(!w.pending.count && submissions > 100 && !memcmp(captured, expected, sizeof(expected)));
    fj_trim_buffers(&w);
    int allocated = 0;
    for (size_t i = 0; i < FJ_COUNT(w.buffers); ++i)
        allocated += w.buffers[i].surface.pixels != NULL;
    CHECK(allocated == 1);
    CHECK(!memcmp(fj_frame(&w)->pixels, expected, sizeof(expected)));
    fj_release_buffers(&w);
    CHECK(!w.front && !w.drawing && w.invalid);
    puts("PASS: configure gating, damage accumulation, delayed and out-of-order releases");
}
