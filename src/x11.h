#ifndef FJ_X11_H
#define FJ_X11_H

#include "linux.h"
#include <xcb/xcb.h>

enum {
    PROTOCOLS, DELETE_WINDOW, UTF8, NAME, PID, ICON, MOTIF, STATE, HORZ, VERT,
    MOVE_RESIZE, CHANGE_STATE, CLIPBOARD, TARGETS, TEXT_UTF8, TEXT_PLAIN,
    PNG, BMP, JPEG, WEBP, INCR, TRANSFER, ATOMS
};

typedef struct {
    xcb_connection_t *c;
    xcb_screen_t *screen;
    xcb_gcontext_t gc;
    xcb_atom_t atom[ATOMS];
    xcb_cursor_t cursor[8];
    fj_xkb keys;
    int32_t keyboard;
    uint8_t xkb_event, shm_event;
    size_t max_bytes;
    float scale;
    xcb_window_t owner, requester, receiver;
    xcb_atom_t target, property, sending;
    fj_bytes received;
    bool incremental;
    char *outgoing;
    size_t offset, total;
    uint64_t send_deadline;
} x11_app;

bool fj_x11_paste(fj_app *a);
void fj_x11_cancel(fj_app *a);
bool fj_x11_copy(fj_app *a, const char *text);
bool fj_x11_selection(fj_app *a, xcb_generic_event_t *ev);
void fj_x11_finish_send(x11_app *p);

#endif
