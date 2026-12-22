#include "test.h"
#include <limits.h>

static void unicode(void)
{
    static const uint32_t points[] = {1, 127, 128, 2047, 2048, 0xd7ff, 0xe000, 65535, 65536, 0x10ffff};
    for (unsigned i = 0; i < sizeof(points)/sizeof(*points); ++i) {
        char utf8[5] = {0};
        size_t n = fj_utf8_encode(points[i], utf8);
        const char *p = utf8;
        CHECK(fj_utf8_next(&p, &n) == points[i] && n == 0);
        CHECK(fj_utf8_next(&p, NULL) == 0);
    }
    const char *invalid[] = {"\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\x80", "\xf0"};
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i) {
        const char *p = invalid[i];
        CHECK(fj_utf8_next(&p, NULL) == 0xfffd && p == invalid[i] + 1);
    }
    CHECK(fj_key_from_name("RAlt") == FJ_SPECIAL(FJ_SCAN_RALT));
    CHECK(fj_key_from_name("Z") == 'z');
    CHECK(fj_key_from_name("F24") == FJ_SPECIAL(FJ_SCAN_F24));
    CHECK(fj_key_from_name("F25") == 0);
    const unsigned char short_data[] = {'A', 0xe2, 0x82};
    const char *p = (const char *)short_data;
    size_t n = sizeof(short_data);
    CHECK(fj_utf8_next(&p, &n) == 'A' && n == 2);
    CHECK(fj_utf8_next(&p, &n) == 0xfffd && n == 1);
    CHECK(fj_utf8_next(&p, &n) == 0xfffd && n == 0);
    CHECK(fj_utf8_next(&p, &n) == 0 && p == (const char *)short_data + sizeof(short_data));
}

static void blend(void)
{
    /* Check the packed-channel fast path against independent integer math,
       for every coverage value. Both views have deliberately padded rows. */
    uint32_t source[5] = {0}, destination[6] = {0};
    fj_surface a = {source, 1, 2, 12, {0,0,1,2}};
    fj_surface b = {destination, 1, 2, 16, {0,0,1,2}};
    for (unsigned alpha = 0; alpha <= 255; ++alpha) {
        source[3] = (alpha << 24) | 0xf01782;
        destination[4] = 0xff129af1;
        fj_blit(&b, b.clip, &a, NULL, 0xffffff, FJ_NEAREST);
        for (int shift = 0; shift < 24; shift += 8) {
            unsigned fg = (source[3] >> shift) & 255;
            unsigned bg = (0xff129af1u >> shift) & 255;
            unsigned expected = (fg * alpha + bg * (255 - alpha) + 127) / 255;
            CHECK(((destination[4] >> shift) & 255) == expected);
        }
        CHECK(!destination[1] && !destination[3] && !destination[5]);
    }
}

static void lifecycle(void)
{
    fj_window_desc d = {.width = 20, .height = 30, .flags = FJ_HIDDEN | FJ_FIXED_SIZE};
    CHECK(!fj_open((fj_backend)12345, NULL));
    CHECK(!fj_open(FJ_MEMORY, "\xff"));
    for (int i = 0; i < 12; ++i) {
        fj_app *a = fj_open(FJ_MEMORY, "org.fjord.Test");
        CHECK(a);
        fj_window *w = fj_create(a, &d);
        CHECK(w && !fj_set_size(w, 35, 42));
        fj_event e;
        CHECK(!fj_poll(a, &e));
        CHECK(fj_wake(a) && fj_wake(a));
        CHECK(fj_wait(a, &e, 100) == 1 && e.type == FJ_WAKE && !e.window);
        CHECK(fj_poll(a, &e) == 0);
        for (int j = 0; j < 80; ++j) {
            CHECK(fj_clipboard_set(a, "first"));
            CHECK(fj_clipboard_request(w));
            CHECK(fj_clipboard_set(a, "second"));
            CHECK(fj_poll(a, &e) == 1 && e.type == FJ_CLIPBOARD);
            CHECK(e.clipboard.length == 5 && !strcmp(e.clipboard.text, "first"));
        }
        CHECK(fj_clipboard_request(w));
        fj_close(a); /* undispatched clipboard completion and live window */
    }
}

static void draw(void)
{
    CHECK(!fj_surface_new(-1, 3));
    CHECK(!fj_surface_new(INT_MAX, INT_MAX));
    CHECK(!fj_surface_new(32767, 32767));
    uint32_t data[8 * 6] = {0};
    fj_surface dst = {data, 5, 6, 8*4, {0,0,5,6}};
    fj_clip(&dst, &(fj_rect){1,1,INT_MAX,3});
    CHECK(dst.clip.w == 4 && dst.clip.h == 3);
    fj_fill(&dst, (fj_rect){-7,-4,INT_MAX,INT_MAX}, 0x123456);
    for (int i = 0; i < 48; ++i)
        CHECK(data[i] == ((i/8 >= 1 && i/8 < 4 && i%8 >= 1 && i%8 < 5) ? 0xff123456u : 0));
    fj_line(&dst, INT_MAX, INT_MAX, INT_MIN, INT_MIN, 0xffffff);
    CHECK(data[0] == 0 && data[9] == 0xffffffff && data[27] == 0xffffffff && data[36] == 0);
    fj_clip(&dst, NULL);
    fj_line(&dst, 4, 5, 4, 5, 1);
    CHECK(data[44] == 0xff000001);
    fj_surface *src = fj_surface_new(2, 1);
    CHECK(src);
    src->pixels[0] = 0xff00ff00;
    src->pixels[1] = 0x00ff0000;
    fj_fill(&dst, dst.clip, 0);
    fj_blit(&dst, (fj_rect){0,0,3,1}, src, NULL, 0xffffff, FJ_LINEAR);
    CHECK(data[0] == 0xff00ff00 && data[1] == 0xff008000 && data[2] == 0xff000000);
    fj_blit(&dst, (fj_rect){-1,2,4,2}, src, NULL, 0x203040, FJ_NEAREST);
    CHECK(data[16] == 0xff003000 && data[17] == 0xff000000);
    fj_blit(&dst, dst.clip, src, &(fj_rect){INT_MAX,0,2,1}, 0xffffff, FJ_NEAREST);
    CHECK(data[0] == 0xff00ff00);
    fj_surface_free(src);
}

int main(void)
{
    unicode();
    draw();
    blend();
    lifecycle();
    fj_app *a = fj_open(FJ_MEMORY, NULL);
    CHECK(a && !fj_create(a, &(fj_window_desc){.width = 0, .height = 2}));
    fj_window *x = fj_create(a, &(fj_window_desc){.width = 20, .height = 30, .flags = FJ_HIDDEN});
    fj_window *y = fj_create(a, &(fj_window_desc){.width = 10, .height = 10});
    CHECK(x && y && !fj_present(x, NULL, 0));
    CHECK(!fj_set_title(x, "\xc0"));
    CHECK(!fj_clipboard_set(a, "\xff"));
    CHECK(fj_clipboard_set(a, "first"));
    CHECK(fj_clipboard_request(x) && !fj_clipboard_request(y));
    for (int i = 0; i < 300; ++i) {
        fj_set_state(x, i % 2 ? FJ_NORMAL : FJ_MAXIMIZED);
        fj_set_state(y, i % 2 ? FJ_NORMAL : FJ_MAXIMIZED);
    }
    fj_destroy(x);
    CHECK(fj_clipboard_request(y));
    fj_event ev;
    CHECK(fj_poll(a, &ev) == 1 && ev.type == FJ_EXPOSE && ev.window == y);
    for (int i = 0; i < 300; ++i) {
        CHECK(fj_poll(a, &ev) == 1 && ev.type == FJ_STATE && ev.window == y);
        CHECK(ev.state == (i % 2 ? FJ_NORMAL : FJ_MAXIMIZED));
    }
    CHECK(fj_poll(a, &ev) == 1 && ev.type == FJ_CLIPBOARD && ev.clipboard.length == 5);
    CHECK(fj_poll(a, &ev) == 0 && ev.type == FJ_NONE);
    fj_close(a);
    puts("PASS: UTF-8, clipping, scaling, drawing, event order and lifetimes");
}
