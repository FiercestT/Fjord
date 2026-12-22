#ifndef FJ_LINUX_H
#define FJ_LINUX_H

#include "internal.h"
#include <errno.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>

typedef struct fj_xkb {
    struct xkb_context *context;
    struct xkb_keymap *keymap;
    struct xkb_state *state;
    struct xkb_compose_state *compose;
    bool pressed[FJ_SCAN_COUNT];
} fj_xkb;

typedef struct fj_bytes {
    char *data;
    size_t length, capacity;
} fj_bytes;

bool fj_append(fj_bytes *bytes, const void *chunk, size_t n);
bool fj_xkb_init(fj_xkb *x);
bool fj_xkb_map(fj_xkb *x, struct xkb_keymap *map, struct xkb_state *state);
void fj_xkb_free(fj_xkb *x);
void fj_xkb_reset(fj_xkb *x);
fj_mod fj_xkb_mods(fj_xkb *x);
void fj_xkb_key(fj_xkb *x, fj_window *w, unsigned code, bool down, bool repeat);
int fj_shm(size_t size, uint32_t **pixels);
void fj_unmap(fj_slot *slot);

#endif
