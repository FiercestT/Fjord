#ifndef FJ_WAYLAND_H
#define FJ_WAYLAND_H

#include "linux.h"
#include <wayland-client.h>

typedef struct {
    struct wl_data_offer *proxy;
    const char *mime;
    bool image;
} fj_offer;

typedef struct {
    struct wl_data_device_manager *manager;
    struct wl_data_device *device;
    struct wl_data_source *source;
    fj_offer *next, *selection, *drag;
    uint32_t serial;
    int input, output;
    fj_bytes received;
    size_t sent, length;
    uint64_t deadline;
} fj_wl_clipboard;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm;
    struct zxdg_decoration_manager_v1 *decorations;
    struct wp_fractional_scale_manager_v1 *scales;
    struct wp_viewporter *viewporter;
    struct wl_seat *seat;
    uint32_t seat_name;
    struct fj_output *outputs;
    struct wl_keyboard *keyboard;
    struct wl_pointer *pointer;
    struct wl_surface *cursor_surface;
    struct wl_cursor_theme *theme;
    int cursor_scale, cursor_id;
    uint32_t enter_serial;
    fj_window *mouse, *focus, *input_focus;
    fj_xkb keys;
    int rate, delay;
    uint32_t repeat_key;
    uint64_t repeat_at;
    float scroll[2];
    int discrete[2];
    struct zwp_text_input_manager_v3 *input_manager;
    struct zwp_text_input_v3 *input;
    char *preedit, *commit;
    fj_wl_clipboard clip;
} way_app;

void fj_wl_data_device(fj_app *a);
void fj_wl_data_free(fj_app *a);
bool fj_wl_copy(fj_app *a, const char *text);
bool fj_wl_paste(fj_app *a);
void fj_wl_cancel(fj_app *a);
void fj_wl_transfer(fj_app *a, int input, int output);

#endif
