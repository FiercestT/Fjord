/* Drag to paint. Right-click or press C to clear. Type to set the title.
   The canvas survives exposure and resizing. Only changed strokes are sent. */
#include <fjord.h>
#include <stdio.h>
#include <string.h>

static void stroke(fj_surface *s, int x, int y, int u, int v, unsigned color)
{
    for (int j = -2; j <= 2; ++j)
        for (int i = -2; i <= 2; ++i)
            if (i*i + j*j <= 5) fj_line(s, x+i, y+j, u+i, v+j, color);
}

int main(void)
{
    fj_app *app = fj_open(FJ_AUTO, "org.fjord.Paint");
    if (!app) { fprintf(stderr, "%s\n", fj_error()); return 1; }
    fj_window *w = fj_create(app, &(fj_window_desc){
        .width = 840, .height = 520, .title = "Fjord   /   Drag to paint, right-click to clear"
    });
    fj_surface *canvas = NULL;
    bool dragging = false;
    int x = 0, y = 0, result = 1;
    if (!w) goto done;
    fj_set_cursor(w, FJ_CROSSHAIR);
    for (;;) {
        fj_event e;
        if (fj_wait(app, &e, -1) < 0) break;
        if (e.type == FJ_CLOSE || (e.type == FJ_KEY_DOWN && e.key.scan == FJ_SCAN_ESCAPE)) {
            result = 0;
            break;
        }
        if (e.type == FJ_TEXT) fj_set_title(w, e.text);
        if (e.type == FJ_MOUSE_UP || e.type == FJ_CAPTURE_LOST || e.type == FJ_FOCUS_OUT) {
            dragging = false;
            fj_capture(w, false);
        }
        bool clear = (e.type == FJ_MOUSE_DOWN && e.mouse.button == FJ_BUTTON_RIGHT) ||
                     (e.type == FJ_KEY_DOWN && e.key.key == 'c');
        if (e.type == FJ_MOUSE_DOWN && e.mouse.button == FJ_BUTTON_LEFT) {
            x = e.mouse.x;
            y = e.mouse.y;
            fj_capture(w, true);
            dragging = true;
        }
        bool paint = dragging && (e.type == FJ_MOUSE_DOWN || e.type == FJ_MOUSE_MOVE);
        if (!clear && !paint && e.type != FJ_EXPOSE && e.type != FJ_RESIZE) continue;
        fj_surface *s = fj_frame(w);
        if (!s) break;
        bool full = !canvas || canvas->w != s->w || canvas->h != s->h || clear ||
                    e.type == FJ_RESIZE || e.type == FJ_EXPOSE;
        if (!canvas || canvas->w != s->w || canvas->h != s->h) {
            fj_surface *next = fj_surface_new(s->w, s->h);
            if (!next) break;
            fj_fill(next, next->clip, 0x112232);
            if (canvas) fj_blit(next, canvas->clip, canvas, NULL, 0xffffff, FJ_NEAREST);
            fj_surface_free(canvas);
            canvas = next;
        }
        if (clear) fj_fill(canvas, canvas->clip, 0x112232);
        fj_rect damage = canvas->clip;
        if (paint) {
            int u = e.mouse.x, v = e.mouse.y;
            stroke(canvas, x, y, u, v, (e.mods & FJ_SHIFT) ? 0xff995b : 0x66dcca);
            if (!full) damage = (fj_rect){(x < u ? x : u)-2, (y < v ? y : v)-2,
                                         (x < u ? u-x : x-u)+5, (y < v ? v-y : y-v)+5};
            x = u;
            y = v;
        }
        if (fj_intersect(damage, canvas->clip, &damage)) {
            for (int j = damage.y; j < damage.y + damage.h; ++j)
                memcpy(s->pixels + (size_t)j*(s->pitch/4) + damage.x,
                       canvas->pixels + (size_t)j*(canvas->pitch/4) + damage.x, (size_t)damage.w*4);
        }
        if (!fj_present(w, &damage, 1)) break;
    }
done:
    if (result) fprintf(stderr, "%s\n", fj_error());
    fj_surface_free(canvas);
    fj_close(app);
    return result;
}
