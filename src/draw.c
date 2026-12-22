#include "internal.h"

fj_surface *fj_surface_new(int width, int height)
{
    size_t n;
    if (!fj_extent(width, height, &n)) {
        fj_fail("Invalid surface dimensions");
        return NULL;
    }
    fj_surface *s = calloc(1, sizeof(*s) + n);
    if (!s) {
        fj_fail("Out of memory allocating surface");
        return NULL;
    }
    *s = (fj_surface){(uint32_t *)(s + 1), width, height, width * 4, {0, 0, width, height}};
    return s;
}

void fj_surface_free(fj_surface *surface) { free(surface); }

void fj_clip(fj_surface *s, const fj_rect *rect)
{
    fj_rect bounds = {0, 0, s->w, s->h};
    if (rect) fj_intersect(*rect, bounds, &s->clip);
    else s->clip = bounds;
}

static uint32_t *row(const fj_surface *s, int y)
{
    return s->pixels + (size_t)y * (s->pitch / 4);
}

static bool clipped(const fj_surface *s, fj_rect *r)
{
    return fj_valid_surface(s) && fj_intersect(s->clip, *r, r) &&
           fj_intersect(*r, (fj_rect){0, 0, s->w, s->h}, r);
}

void fj_fill(fj_surface *s, fj_rect r, uint32_t rgb)
{
    if (!clipped(s, &r)) return;
    rgb |= 0xff000000u;
    /* Keep the bound independent of pixel stores. MSVC can then emit a
       row fill instead of reloading r.w after every pixel. */
    const int width = r.w;
    for (int y = r.y; y < r.y + r.h; ++y) {
        uint32_t *p = row(s, y) + r.x;
        for (int x = 0; x < width; ++x) p[x] = rgb;
    }
}

/* Clip the major axis first. Even a line from INT_MIN to INT_MAX only
   costs one iteration per visible column or row. */
void fj_line(fj_surface *s, int x0, int y0, int x1, int y1, uint32_t rgb)
{
    if (!fj_valid_surface(s)) return;
    fj_rect c = {0, 0, s->w, s->h};
    if (!fj_intersect(s->clip, c, &c)) return;
    bool steep = llabs((int64_t)y1 - y0) > llabs((int64_t)x1 - x0);
    int a = steep ? y0 : x0, b = steep ? x0 : y0;
    int end = steep ? y1 : x1, other = steep ? x1 : y1;
    if (a > end) { int t = a; a = end; end = t; t = b; b = other; other = t; }
    int lo = steep ? c.y : c.x, hi = lo + (steep ? c.h : c.w);
    int low = steep ? c.x : c.y, high = low + (steep ? c.w : c.h);
    int sign = other < b ? -1 : 1;
    uint64_t dx = (uint64_t)((int64_t)end - a);
    uint64_t dy = (uint64_t)llabs((int64_t)other - b);
    if (!dx) dx = 1;
    int x = a < lo ? lo : a;
    if (x > end || x >= hi) return;
    uint64_t step = (uint64_t)((int64_t)x - a) * dy + dx / 2;
    int y = (int)((int64_t)b + sign * (int64_t)(step / dx));
    step %= dx;
    for (;;) {
        if (y >= low && y < high) row(s, steep ? x : y)[steep ? y : x] = rgb | 0xff000000u;
        if (x == end || ++x >= hi) break;
        step += dy;
        if (step >= dx) { y += sign; step -= dx; }
    }
}

static uint32_t tint_pixel(uint32_t p, uint32_t tint)
{
    if ((tint & 0xffffff) == 0xffffff) return p;
    if ((p & 0xffffff) == 0xffffff) return (p & 0xff000000u) | (tint & 0xffffff);
    uint32_t result = p & 0xff000000u;
    for (unsigned k = 0; k < 24; k += 8)
        result |= (((p >> k & 255) * (tint >> k & 255) + 127) / 255) << k;
    return result;
}

static uint32_t over(uint32_t s, uint32_t d)
{
    uint32_t a = s >> 24;
    if (!a) return d;
    if (a == 255) return s;
    uint32_t rb = (s & 0xff00ff) * a + (d & 0xff00ff) * (255 - a) + 0x800080;
    uint32_t g = (s & 0xff00) * a + (d & 0xff00) * (255 - a) + 0x8000;
    rb += (rb >> 8) & 0xff00ff;
    g += g >> 8;
    return 0xff000000u | ((rb >> 8) & 0xff00ff) | ((g >> 8) & 0xff00);
}

/* Interpolate premultiplied samples so transparent pixels cannot tint
   edges. Coordinates are 8.8 fixed point, relative to pixel centers. */
static uint32_t linear(const fj_surface *s, fj_rect r, int x, int y)
{
    x = x < 0 ? 0 : x;
    y = y < 0 ? 0 : y;
    int u = x >> 8, v = y >> 8;
    int i = u + 1 < r.w ? 1 : 0;
    const uint32_t *p = row(s, r.y + v) + r.x + u;
    const uint32_t *q = v + 1 < r.h ? p + s->pitch / 4 : p;
    unsigned fx = x & 255, fy = y & 255;
    unsigned weight[4] = {(256-fx)*(256-fy), fx*(256-fy), (256-fx)*fy, fx*fy};
    uint32_t color[4] = {p[0], p[i], q[0], q[i]};
    uint32_t a = 0, red = 0, green = 0, blue = 0;
    for (int k = 0; k < 4; ++k) {
        unsigned f = weight[k] * (color[k] >> 24);
        a += f;
        red += f * ((color[k] >> 16) & 255);
        green += f * ((color[k] >> 8) & 255);
        blue += f * (color[k] & 255);
    }
    if (!a) return 0;
    return ((a + 32768) >> 16 << 24) | (red / a << 16) | (green / a << 8) | blue / a;
}

void fj_blit(fj_surface *dst, fj_rect to, const fj_surface *src,
             const fj_rect *from, uint32_t tint, fj_filter filter)
{
    fj_rect draw = to;
    if (!clipped(dst, &draw) || !fj_valid_surface(src)) return;
    fj_rect r = from ? *from : (fj_rect){0, 0, src->w, src->h};
    if (r.x < 0 || r.y < 0 || r.w < 1 || r.h < 1 ||
        r.x > src->w - r.w || r.y > src->h - r.h) return;
    for (int y = draw.y; y < draw.y + draw.h; ++y) {
        uint32_t *out = row(dst, y);
        if (to.w == r.w && to.h == r.h) {
            const uint32_t *in = row(src, r.y + y - to.y) + r.x + (draw.x - to.x);
            for (int x = draw.x; x < draw.x + draw.w; ++x)
                out[x] = over(tint_pixel(*in++, tint), out[x]);
            continue;
        }
        int v = (int)(((int64_t)(y - to.y) * 2 + 1) * r.h * 128 / to.h);
        for (int x = draw.x; x < draw.x + draw.w; ++x) {
            int u = (int)(((int64_t)(x - to.x) * 2 + 1) * r.w * 128 / to.w);
            uint32_t p = filter == FJ_LINEAR ? linear(src, r, u - 128, v - 128) :
                         row(src, r.y + (v >> 8))[r.x + (u >> 8)];
            out[x] = over(tint_pixel(p, tint), out[x]);
        }
    }
}
