#include "internal.h"

static bool scalar(uint32_t cp)
{
    return cp <= 0x10ffff && (cp < 0xd800 || cp > 0xdfff);
}

/* On malformed input consume one byte. Never probe past a NUL or count. */
static uint32_t decode(const char **cursor, size_t *left)
{
    const unsigned char *s = (const unsigned char *)*cursor;
    if ((left && !*left) || !*s) return 0;
    unsigned char first = *s++;
    ++*cursor;
    if (left) --*left;
    if (first < 0x80) return first;
    if (first < 0xc2 || first > 0xf4) return UINT32_MAX;
    size_t n = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    if (left && n > *left) return UINT32_MAX;
    uint32_t code = first & (0x3f >> n);
    for (size_t i = 0; i < n; ++i) {
        if ((s[i] & 0xc0) != 0x80) return UINT32_MAX;
        code = (code << 6) | (s[i] & 0x3f);
    }
    if ((n == 2 && code < 0x800) || (n == 3 && code < 0x10000) || !scalar(code))
        return UINT32_MAX;
    *cursor += n;
    if (left) *left -= n;
    return code;
}

bool fj_valid_utf8(const char *s)
{
    while (*s) if (decode(&s, NULL) == UINT32_MAX) return false;
    return true;
}

uint32_t fj_utf8_next(const char **s, size_t *left)
{
    uint32_t cp = decode(s, left);
    return cp == UINT32_MAX ? 0xfffd : cp;
}

size_t fj_utf8_encode(uint32_t cp, char out[4])
{
    if (!scalar(cp)) cp = 0xfffd;
    if (cp < 128) { out[0] = (char)cp; return 1; }
    int n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    for (int i = n - 1; i; --i) {
        out[i] = (char)(0x80 | (cp & 63));
        cp >>= 6;
    }
    out[0] = (char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | cp);
    return (size_t)n;
}

fj_key fj_us_key(fj_scan scan, fj_mod mods)
{
    bool shift = (mods & FJ_SHIFT) != 0;
    if (!scan) return 0;
    if (scan >= FJ_SCAN_A && scan <= FJ_SCAN_Z)
        return (shift != !!(mods & FJ_CAPS) ? 'A' : 'a') + (scan - FJ_SCAN_A);
    if (scan >= FJ_SCAN_1 && scan <= FJ_SCAN_0)
        return (shift ? "!@#$%^&*()" : "1234567890")[scan - FJ_SCAN_1];
    if (scan >= FJ_SCAN_SPACE && scan <= FJ_SCAN_SLASH)
        return (shift ? " _+{}|~:\"~<>?" : " -=[]\\#;'`,./")[scan - FJ_SCAN_SPACE];
    return FJ_SPECIAL(scan);
}

static unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* The original AT make codes are also the first Linux evdev key codes.
   Windows translates the E0 prefix separately. */
fj_scan fj_pc_scan(unsigned code)
{
    static const uint8_t scans[] = {
        0, 41, 30,31,32,33,34,35,36,37,38,39, 45,46,42,43,
        20,26,8,21,23,28,24,12,18,19,47,48,40,224,
        4,22,7,9,10,11,13,14,15,51,52,53,225,49,
        29,27,6,25,5,17,16,54,55,56,229,85,226,44,57,
        58,59,60,61,62,63,64,65,66,67,83,71,95,96,97,86,
        92,93,94,87,89,90,91,98,99,0,0,100,68,69,
        0,0,0,0,0,0,0,88,228,84,70,230,0,74,82,75,
        80,79,77,81,78,73,76,0,0,0,0,0,103,0,72,
        0,0,0,0,0,227,231,101
    };
    if (code >= 183 && code <= 194) return (fj_scan)(FJ_SCAN_F13 + code - 183);
    return code < FJ_COUNT(scans) ? (fj_scan)scans[code] : FJ_SCAN_UNKNOWN;
}

static bool same_name(const char *a, const char *b)
{
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b)) { ++a; ++b; }
    return !*a && !*b;
}

fj_key fj_key_from_name(const char *name)
{
    static const struct { const char *name; fj_scan scan; } names[] = {
        {"Enter", FJ_SCAN_ENTER}, {"Return", FJ_SCAN_ENTER}, {"Esc", FJ_SCAN_ESCAPE},
        {"Escape", FJ_SCAN_ESCAPE}, {"Backspace", FJ_SCAN_BACKSPACE}, {"Tab", FJ_SCAN_TAB},
        {"Insert", FJ_SCAN_INSERT}, {"Delete", FJ_SCAN_DELETE}, {"Home", FJ_SCAN_HOME},
        {"End", FJ_SCAN_END}, {"PageUp", FJ_SCAN_PAGEUP}, {"PageDown", FJ_SCAN_PAGEDOWN},
        {"Up", FJ_SCAN_UP}, {"Down", FJ_SCAN_DOWN}, {"Left", FJ_SCAN_LEFT}, {"Right", FJ_SCAN_RIGHT},
        {"LAlt", FJ_SCAN_LALT}, {"RAlt", FJ_SCAN_RALT}, {"Left Alt", FJ_SCAN_LALT},
        {"Right Alt", FJ_SCAN_RALT}, {"LCtrl", FJ_SCAN_LCTRL}, {"RCtrl", FJ_SCAN_RCTRL},
        {"Left Ctrl", FJ_SCAN_LCTRL}, {"Right Ctrl", FJ_SCAN_RCTRL},
        {"LShift", FJ_SCAN_LSHIFT}, {"RShift", FJ_SCAN_RSHIFT},
        {"Left Shift", FJ_SCAN_LSHIFT}, {"Right Shift", FJ_SCAN_RSHIFT},
        {"LSuper", FJ_SCAN_LSUPER}, {"RSuper", FJ_SCAN_RSUPER},
        {"Keypad +", FJ_SCAN_KP_PLUS}, {"Keypad -", FJ_SCAN_KP_MINUS},
        {"Keypad Enter", FJ_SCAN_KP_ENTER}, {"Menu", FJ_SCAN_MENU}
    };
    if (!name || !*name) return 0;
    const char *p = name;
    uint32_t cp = decode(&p, NULL);
    if (!*p) return cp >= 32 && cp != UINT32_MAX ? lower(cp) : 0;
    if (same_name(name, "Space")) return ' ';
    if (same_name(name, "Plus")) return '+';
    if (same_name(name, "Minus")) return '-';
    if (lower((unsigned char)name[0]) == 'f' && name[1] >= '1' && name[1] <= '9') {
        unsigned n = name[1] - '0';
        p = name + 2;
        if (*p >= '0' && *p <= '9') n = n * 10 + (*p++ - '0');
        if (!*p && n <= 24) return FJ_SPECIAL(n <= 12 ? FJ_SCAN_F1 + n - 1 : FJ_SCAN_F13 + n - 13);
    }
    for (size_t i = 0; i < FJ_COUNT(names); ++i)
        if (same_name(name, names[i].name)) return FJ_SPECIAL(names[i].scan);
    return 0;
}
