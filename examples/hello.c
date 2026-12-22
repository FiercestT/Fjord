#include <fjord.h>
#include <stdio.h>

int main(void)
{
    fj_app *app = fj_open(FJ_AUTO, "org.fjord.Hello");
    if (!app) { fprintf(stderr, "%s\n", fj_error()); return 1; }
    fj_window *w = fj_create(app, &(fj_window_desc){
        .title = "Fjord", .width = 720, .height = 440
    });
    if (!w) goto failed;
    for (;;) {
        fj_event e;
        if (fj_wait(app, &e, -1) < 0) goto failed;
        if (e.type == FJ_CLOSE || (e.type == FJ_KEY_DOWN && e.key.scan == FJ_SCAN_ESCAPE)) break;
        if (e.type == FJ_RESIZE || e.type == FJ_EXPOSE) {
            fj_surface *s = fj_frame(w);
            if (!s) goto failed;
            fj_fill(s, s->clip, 0x102333);
            fj_fill(s, (fj_rect){s->w / 4, s->h / 4, s->w / 2, s->h / 2}, 0x71ddc6);
            if (!fj_present(w, NULL, 0)) goto failed;
        }
    }
    fj_close(app);
    return 0;
failed:
    fprintf(stderr, "%s\n", fj_error());
    fj_close(app);
    return 1;
}
