/* Drive the real Linux translation code with a deterministic XKB map.
   This test needs XKB data but never changes the desktop keyboard layout. */
#include "test.h"
#include "linux.h"
#include <linux/input-event-codes.h>

static fj_key_event last;
static char committed[64];

const char *fj_error(void) { return "keyboard translation"; }
bool fj_fail(const char *msg, ...) { (void)msg; return false; }
void fj_keyboard(fj_window *w, fj_key_event event) { (void)w; last = event; }
void fj_text(fj_window *w, fj_event_type type, const char *text)
{
    (void)w;
    if (type != FJ_TEXT) return;
    CHECK(strlen(text) + strlen(committed) < sizeof(committed));
    strcat(committed, text);
}

static void key(fj_xkb *x, unsigned code, bool down)
{
    fj_xkb_key(x, NULL, code + 8, down, false);
    xkb_state_update_key(x->state, code + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP);
}

static void tap(fj_xkb *x, unsigned code)
{
    key(x, code, true);
    key(x, code, false);
}

static void layout(fj_xkb *x, const char *name, const char *options)
{
    struct xkb_rule_names rules = {.rules = "evdev", .model = "pc105", .layout = name, .options = options};
    struct xkb_keymap *map = xkb_keymap_new_from_names(x->context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
    CHECK(map && fj_xkb_map(x, map, xkb_state_new(map)));
    committed[0] = 0;
}

int main(void)
{
    fj_xkb x = {0};
    CHECK(fj_xkb_init(&x));
    layout(&x, "us", "");
    key(&x, KEY_RIGHTALT, true);
    CHECK(last.scan == FJ_SCAN_RALT && last.mods == FJ_RALT);
    key(&x, KEY_RIGHTALT, false);
    CHECK(!(last.mods & FJ_ALT));
    key(&x, KEY_RIGHTCTRL, true);
    key(&x, KEY_C, true);
    CHECK(last.scan == FJ_SCAN_C && last.mods == FJ_RCTRL && last.key == 'c');
    key(&x, KEY_C, false);
    key(&x, KEY_RIGHTCTRL, false);
    CHECK(!*committed && !(last.mods & FJ_CTRL));
    tap(&x, KEY_RIGHT);
    CHECK(last.scan == FJ_SCAN_RIGHT);
    key(&x, KEY_LEFTSHIFT, true);
    tap(&x, KEY_A);
    key(&x, KEY_LEFTSHIFT, false);
    CHECK(!strcmp(committed, "A"));

    layout(&x, "de", "");
    key(&x, KEY_RIGHTALT, true);
    tap(&x, KEY_Q);
    key(&x, KEY_RIGHTALT, false);
    tap(&x, KEY_Y);
    CHECK(last.scan == FJ_SCAN_Y && last.key == 'z' && !strcmp(committed, "@z"));

    if (x.compose) {
        layout(&x, "us", "compose:ralt");
        tap(&x, KEY_RIGHTALT);
        CHECK(last.key != FJ_SPECIAL(FJ_SCAN_RALT));
        tap(&x, KEY_APOSTROPHE);
        tap(&x, KEY_E);
        CHECK(!strcmp(committed, "\xc3\xa9"));
    }
    fj_xkb_free(&x);
    puts("PASS: physical keys, modifier release, layout, AltGr and Compose");
}
