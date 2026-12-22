#include "test.h"
#ifdef _WIN32
#include <windows.h>
static DWORD WINAPI wake(void *data)
{
    Sleep(30);
    CHECK(fj_wake(data));
    return 0;
}
#else
#include <pthread.h>
#include <time.h>
static void *wake(void *data)
{
    struct timespec delay = {0, 30000000};
    nanosleep(&delay, NULL);
    CHECK(fj_wake(data));
    return NULL;
}
#endif

static fj_event until(fj_app *app, fj_window *w, fj_event_type type)
{
    fj_event event;
    uint64_t deadline = fj_time_ns() + UINT64_C(3500000000);
    while (fj_time_ns() < deadline) {
        int n = fj_wait(app, &event, 200);
        CHECK(n >= 0);
        if (n && event.type == type && event.window == w) return event;
    }
    fprintf(stderr, "Timed out waiting for event %d\n", type);
    exit(1);
}

/* Give the compositor time to send its initial configuration and release
   buffers. Kiosk shells are entitled to choose a different window size. */
static void service(fj_app *app, fj_window *w, int ms)
{
    uint64_t end = fj_time_ns() + (uint64_t)ms * 1000000;
    do {
        fj_event e;
        int rc = fj_wait(app, &e, 5);
        CHECK(rc >= 0 && (!rc || e.window == w));
        if (rc && (e.type == FJ_EXPOSE || e.type == FJ_RESIZE)) {
            fj_surface *s = fj_frame(w);
            fj_size size = fj_get_size(w);
            CHECK(s && s->w == size.pixel_width && s->h == size.pixel_height);
            fj_fill(s, s->clip, 0x152a3d);
            CHECK(fj_present(w, NULL, 0));
        }
    } while (fj_time_ns() < end);
}

#ifdef _WIN32
static void check_borderless(fj_app *app)
{
    if (fj_driver(app) != FJ_WIN32) return;
    fj_window_desc desc = {.title = "Fjord borderless", .width = 360, .height = 230,
                           .flags = FJ_BORDERLESS | FJ_HIDDEN};
    fj_window *w = fj_create(app, &desc);
    CHECK(w);
    HWND hwnd = (HWND)fj_get_native(w).window;
    fj_surface *s = fj_frame(w);
    CHECK(s);
    fj_fill(s, s->clip, 0x152a3d);
    CHECK(fj_present(w, NULL, 0));
    fj_show(w, true);
    until(app, w, FJ_EXPOSE);
    bool layered = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) != 0;
    for (int i = 0; i < 3; ++i) {
        fj_set_state(w, i == 1 ? FJ_MAXIMIZED : FJ_NORMAL);
        RECT before, after, client;
        CHECK(GetWindowRect(hwnd, &before) && GetClientRect(hwnd, &client));
        CHECK(before.right - before.left == client.right);
        CHECK(before.bottom - before.top == client.bottom);
        s = fj_frame(w);
        CHECK(s && s->w == client.right && s->h == client.bottom);
        fj_fill(s, s->clip, 0x152a3d);
        CHECK(fj_present(w, NULL, 0));
        s = fj_frame(w);
        CHECK(s);
        fj_rect changes[] = {{0, 0, 2, 3}, {s->w - 2, s->h - 3, 4, 5}};
        fj_fill(s, changes[0], 0x124578);
        fj_fill(s, changes[1], 0x876543);
        CHECK(fj_present(w, changes, 2));
        CHECK(GetWindowRect(hwnd, &after) && EqualRect(&before, &after));
        if (layered) CHECK(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED);
    }
    fj_set_state(w, FJ_MINIMIZED);
    s = fj_frame(w);
    CHECK(s);
    fj_fill(s, s->clip, 0x254261);
    CHECK(fj_present(w, NULL, 0));
    fj_set_state(w, FJ_NORMAL);
    /* SetLayeredWindowAttributes conflicts with direct layer updates. A
       later partial present must recover the complete image on a normal DC. */
    if (layered) CHECK(SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA));
    s = fj_frame(w);
    CHECK(s && s->pixels[0] == 0xff254261u);
    fj_rect r = {30, 30, 4, 4};
    fj_fill(s, r, 0x364871);
    CHECK(fj_present(w, &r, 1));
    CHECK(!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED));
    HDC dc = GetDC(hwnd);
    CHECK(dc);
    if (PtVisible(dc, 31, 31) && PtVisible(dc, 61, 61)) {
        CHECK(GetPixel(dc, 31, 31) == RGB(0x36,0x48,0x71));
        CHECK(GetPixel(dc, 61, 61) == RGB(0x25,0x42,0x61));
    }
    ReleaseDC(hwnd, dc);
    fj_destroy(w);
}

static void check_win32(fj_app *app, fj_window *w)
{
    if (fj_driver(app) != FJ_WIN32) return;
    HWND hwnd = (HWND)fj_get_native(w).window;
    CHECK(IsWindow(hwnd));
    CHECK(!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED));
    fj_surface *s = fj_frame(w);
    CHECK(s);
    fj_rect r[] = {{12,15,9,11}, {12,s->h-26,9,11}};
    fj_fill(s, r[0], 0x16826a);
    fj_fill(s, r[1], 0xd4a448);
    CHECK(fj_present(w, r, 2));
    /* On a non-interactive CI desktop GDI may clip all reads. */
    HDC dc = GetDC(hwnd);
    if (PtVisible(dc, 15, r[0].y) && PtVisible(dc, 15, r[1].y)) {
        CHECK(GetPixel(dc, 15, r[0].y) == RGB(0x16,0x82,0x6a));
        CHECK(GetPixel(dc, 15, r[1].y) == RGB(0xd4,0xa4,0x48));
    }
    ReleaseDC(hwnd, dc);
    /* Signed coordinates and UTF-16 pairs use the real window procedure.
       SendMessage targets our HWND only and does not synthesize user input. */
    SendMessageW(hwnd, WM_CHAR, 0xd83c, 0);
    SendMessageW(hwnd, WM_CHAR, 0xdf0a, 0);
    fj_event text = until(app, w, FJ_TEXT);
    CHECK(!strcmp(text.text, "\xf0\x9f\x8c\x8a"));
    SendMessageW(hwnd, WM_SYSKEYDOWN, VK_MENU, 0x01380001);
    SendMessageW(hwnd, WM_SYSKEYUP, VK_MENU, (LPARAM)0xc1380001u);
    fj_event down = until(app, w, FJ_KEY_DOWN);
    fj_event up = until(app, w, FJ_KEY_UP);
    CHECK(down.key.scan == FJ_SCAN_RALT && (down.key.mods & FJ_RALT));
    CHECK(up.key.scan == FJ_SCAN_RALT && !(up.key.mods & FJ_ALT));
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    until(app, w, FJ_CLOSE);
    CHECK(IsWindow(hwnd));
}
#endif

int main(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : "auto";
    fj_backend driver = !strcmp(name,"memory") ? FJ_MEMORY : !strcmp(name,"x11") ? FJ_X11 :
                        !strcmp(name,"wayland") ? FJ_WAYLAND : FJ_AUTO;
    fj_app *a = fj_open(driver, "org.fjord.Smoke");
    CHECK(a && (driver == FJ_AUTO || fj_driver(a) == driver));
    fj_window_desc desc = {.title = "Fjord", .width = 360, .height = 230,
                           .flags = FJ_HIDDEN, .user = a};
    fj_window *w = fj_create(a, &desc);
    CHECK(w && fj_user(w) == a);
    CHECK(driver == FJ_MEMORY || fj_get_native(w).window);
    CHECK(fj_set_title(w, "Fjord \xe2\x86\x92 \xf0\x9f\x8c\x8a"));
    fj_show(w, true);
    until(a, w, FJ_EXPOSE);
    fj_surface *s = fj_frame(w);
    CHECK(s && s->w >= 64 && s->h >= 64 && s->pitch == s->w * 4);
    fj_fill(s, s->clip, 0x152a3d);
    CHECK(fj_present(w, NULL, 0));
    if (driver != FJ_MEMORY) service(a, w, 65);
    for (int i = 0; i < 48; ++i) {
        s = fj_frame(w);
        CHECK(s);
        for (int j = 0; j < i; ++j) CHECK(s->pixels[j] == (0xff00aa00u | (unsigned)j));
        s->pixels[i] = 0xff00aa00u | (unsigned)i;
        fj_rect change = {i, 0, 1, 1};
        CHECK(fj_present(w, &change, 1));
    }
    if (driver != FJ_MEMORY) service(a, w, 45);
#ifdef _WIN32
    check_win32(a, w);
#endif
    CHECK(fj_set_size(w, 400, 275));
    if (fj_get_state(w) == FJ_NORMAL)
        CHECK(until(a, w, FJ_RESIZE).size.width == 400);
    if (driver != FJ_MEMORY) service(a, w, 30);
    fj_window *other = fj_create(a, &desc);
    CHECK(other);
    fj_show(other, true);
    fj_destroy(other);
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, wake, a, 0, NULL);
    CHECK(thread);
#else
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, wake, a));
#endif
    until(a, NULL, FJ_WAKE);
#ifdef _WIN32
    CHECK(WaitForSingleObject(thread, 2000) == WAIT_OBJECT_0);
    CloseHandle(thread);
#else
    CHECK(!pthread_join(thread, NULL));
#endif
    /* Only write the real clipboard if the test explicitly runs on a
       disposable desktop. Never replace the developer's clipboard. */
    if (driver == FJ_MEMORY || (argc > 2 && !strcmp(argv[2], "--clipboard"))) {
        const char *text = "Fjord \xe2\x98\x83";
        CHECK(fj_clipboard_set(a, text));
        CHECK(fj_clipboard_request(w));
        fj_event e = until(a, w, FJ_CLIPBOARD);
        CHECK(e.clipboard.text && !strcmp(text, e.clipboard.text));
    }
    if (driver != FJ_MEMORY) {
        fj_show(w, false);
        service(a, w, 20);
        fj_show(w, true);
        service(a, w, 55);
    }
    fj_destroy(w);
#ifdef _WIN32
    check_borderless(a);
#endif
    fj_event e;
    uint64_t now = fj_time_ns();
    CHECK(fj_wait(a, &e, 10) == 0);
    CHECK(fj_time_ns() - now >= 5000000);
    fj_close(a);
    printf("PASS %s: create, present, damage, retained pixels, worker wake, teardown\n", name);
    return 0;
}
