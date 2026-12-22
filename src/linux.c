#include "linux.h"
#include <fcntl.h>
#include <xkbcommon/xkbcommon-keysyms.h>

/* A selection may arrive in many small chunks. Bound the allocation as
   well as the payload. A failed transfer must never yield a partial paste. */
bool fj_append(fj_bytes *b, const void *chunk, size_t n)
{
    if (n > FJ_CLIP_LIMIT - b->length || (n && memchr(chunk, 0, n))) return false;
    size_t need = b->length + n + 1;
    if (need > b->capacity) {
        size_t cap = b->capacity ? b->capacity * 2 : need;
        if (cap < need) cap = need;
        if (cap > FJ_CLIP_LIMIT + 1) cap = FJ_CLIP_LIMIT + 1;
        char *more = realloc(b->data, cap);
        if (!more) return false;
        b->data = more;
        b->capacity = cap;
    }
    if (n) memcpy(b->data + b->length, chunk, n);
    b->length += n;
    b->data[b->length] = 0;
    return true;
}

int fj_shm(size_t size, uint32_t **pixels)
{
    int fd = memfd_create("fjord", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) == 0) {
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
        void *mapping = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mapping != MAP_FAILED) {
            *pixels = mapping;
            return fd;
        }
    }
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
}

void fj_unmap(fj_slot *slot)
{
    munmap(slot->surface.pixels, (size_t)slot->surface.pitch * slot->surface.h);
}

bool fj_xkb_init(fj_xkb *x)
{
    x->context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!x->context) return fj_fail("Cannot create xkbcommon context");
    const char *locale = getenv("LC_ALL");
    if (!locale || !*locale) locale = getenv("LC_CTYPE");
    if (!locale || !*locale) locale = getenv("LANG");
    if (!locale || !*locale) locale = "C";
    struct xkb_compose_table *table = xkb_compose_table_new_from_locale(
        x->context, locale, XKB_COMPOSE_COMPILE_NO_FLAGS);
    if (table) {
        x->compose = xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS);
        xkb_compose_table_unref(table);
    }
    return true;
}

void fj_xkb_reset(fj_xkb *x)
{
    memset(x->pressed, 0, sizeof(x->pressed));
    if (x->compose) xkb_compose_state_reset(x->compose);
}

bool fj_xkb_map(fj_xkb *x, struct xkb_keymap *map, struct xkb_state *state)
{
    if (!map || !state) {
        xkb_state_unref(state);
        xkb_keymap_unref(map);
        return fj_fail("Cannot load the keyboard map");
    }
    xkb_state_unref(x->state);
    xkb_keymap_unref(x->keymap);
    x->keymap = map;
    x->state = state;
    fj_xkb_reset(x);
    return true;
}

void fj_xkb_free(fj_xkb *x)
{
    xkb_compose_state_unref(x->compose);
    xkb_state_unref(x->state);
    xkb_keymap_unref(x->keymap);
    xkb_context_unref(x->context);
}

fj_mod fj_xkb_mods(fj_xkb *x)
{
    static const struct { const char *name; fj_mod bit; } names[] = {
        {XKB_MOD_NAME_CTRL, FJ_LCTRL}, {XKB_MOD_NAME_SHIFT, FJ_LSHIFT},
        {XKB_MOD_NAME_ALT, FJ_LALT}, {XKB_MOD_NAME_LOGO, FJ_LSUPER},
        {XKB_MOD_NAME_CAPS, FJ_CAPS}, {XKB_MOD_NAME_NUM, FJ_NUM}, {"Mod5", FJ_ALTGR}
    };
    fj_mod mods = 0;
    for (int i = 0; i < 8; ++i)
        if (x->pressed[FJ_SCAN_LCTRL + i]) mods |= (fj_mod)(1u << i);
    if (x->state) for (size_t i = 0; i < FJ_COUNT(names); ++i) {
        if (i < 4 && (mods & (names[i].bit << 4))) continue;
        if (xkb_state_mod_name_is_active(x->state, names[i].name, XKB_STATE_MODS_EFFECTIVE) > 0)
            mods |= names[i].bit;
    }
    return mods;
}

void fj_xkb_key(fj_xkb *x, fj_window *w, unsigned code, bool down, bool repeat)
{
    if (!x->state || code < 8) return;
    fj_scan scan = fj_pc_scan(code - 8);
    if (scan) {
        repeat |= down && x->pressed[scan];
        x->pressed[scan] = down;
    }
    fj_mod mods = fj_xkb_mods(x);
    if (!down && scan >= FJ_SCAN_LCTRL && scan <= FJ_SCAN_RSUPER) {
        /* The server sends its new modifier mask after this event. Do not
           turn a released right modifier into a spurious left modifier. */
        unsigned index = (scan - FJ_SCAN_LCTRL) % 4;
        mods &= (fj_mod)~(0x11u << index);
        if (x->pressed[FJ_SCAN_LCTRL + index]) mods |= (fj_mod)(1u << index);
        if (x->pressed[FJ_SCAN_RCTRL + index]) mods |= (fj_mod)(16u << index);
        if (scan == FJ_SCAN_RALT) mods &= (fj_mod)~FJ_ALTGR;
    }
    xkb_keysym_t sym = xkb_state_key_get_one_sym(x->state, code);
    xkb_layout_index_t layout = xkb_state_key_get_layout(x->state, code);
    const xkb_keysym_t *base;
    fj_key key = 0, symbol = xkb_keysym_to_utf32(sym);
    if (layout != XKB_LAYOUT_INVALID && xkb_keymap_key_get_syms_by_level(x->keymap, code, layout, 0, &base) > 0)
        key = xkb_keysym_to_utf32(base[0]);
    if (key < 32 || key == 127 || (scan >= FJ_SCAN_KP_DIVIDE && scan <= FJ_SCAN_KP_PERIOD))
        key = 0;
    if (symbol < 32 || symbol == 127) symbol = 0;
    if (sym == XKB_KEY_Multi_key) {
        /* Compose is often mapped onto a physical Alt or Super key. Feed
           it to the compose state instead of treating it as a shortcut. */
        key = FJ_SPECIAL(FJ_SCAN_UNKNOWN);
        if (scan >= FJ_SCAN_LCTRL && scan <= FJ_SCAN_RSUPER)
            mods &= (fj_mod)~(1u << (scan - FJ_SCAN_LCTRL));
    }
    fj_keyboard(w, (fj_key_event){scan, key, symbol, mods, down, repeat});
    if (!down || (mods & (FJ_CTRL | FJ_SUPER)) || ((mods & FJ_ALT) && !(mods & FJ_ALTGR))) return;

    char text[128] = {0};
    if (x->compose && xkb_compose_state_feed(x->compose, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
        switch (xkb_compose_state_get_status(x->compose)) {
        case XKB_COMPOSE_COMPOSING: fj_text(w, FJ_EDIT, ""); return;
        case XKB_COMPOSE_CANCELLED: xkb_compose_state_reset(x->compose); return;
        case XKB_COMPOSE_COMPOSED:
            xkb_compose_state_get_utf8(x->compose, text, sizeof(text));
            xkb_compose_state_reset(x->compose);
            fj_text(w, FJ_TEXT, text);
            return;
        default: break;
        }
    }
    if (xkb_state_key_get_utf8(x->state, code, text, sizeof(text)) > 0) fj_text(w, FJ_TEXT, text);
}
