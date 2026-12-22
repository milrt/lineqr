// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Finds a code in the camera lines and reads its modules. See lineqr.h and docs/design.md.

#include "lineqr.h"
#include "lineqr_threshold.h"

#include <stddef.h>
#include <string.h>

_Static_assert(LINEQR_WIDTH_MAX % 8 == 0 && LINEQR_WIDTH_MAX > 0 && LINEQR_WIDTH_MAX <= 1016,
               "LINEQR_WIDTH_MAX is a multiple of 8, up to 1016");
_Static_assert(LINEQR_RING >= 32 && (LINEQR_RING & (LINEQR_RING - 1)) == 0,
               "LINEQR_RING is a power of 2, from 32 up");
_Static_assert(LINEQR_VERSION_MAX >= 1 && LINEQR_VERSION_MAX <= 20,
               "LINEQR_VERSION_MAX is 1 to 20");

#define FX 256
#define DARK_MIN 12 // dark is below this many 1/16 of the white level
#define DARK_MAX 14 // the limit if a bright screen makes dark modules look thin

#define W_EDGE 16       // weight of an edge in the fit
#define W_FINDER 512    // weight of a finder pattern in the fit
#define GATE 6          // the code may move this many modules between two frames
#define DONE 32767      // in yn: no rows left in this column
#define EDGES_BOTH 57   // smaller codes measure two edges per module, not one
#define PROBE_STEPS 160 // maximum steps per line, for all probes together
#define PROBE_FINE 128  // shorter probe lines (in pixels) are read in half-pixel steps

static uint32_t absdiff(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

static int32_t iabs(int32_t v)
{
    return v < 0 ? -v : v;
}

static uint32_t isqrt(uint32_t v)
{
    uint32_t r = 0;
    uint32_t bit = 1u << 30;
    while (bit > v) {
        bit >>= 2;
    }
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

// Returns (num << sh) / den, with only the top 16 bits of den. The result must stay under 2^30.
// The grid and the fits were tuned with this rounding.
// A full 64-bit division reads 7 fewer codes of the recordings.
static int32_t ratio(int64_t num, int64_t den, int sh)
{
    if (den < 0) {
        den = -den;
        num = -num;
    }
    while (den >= (1ll << 32)) {
        den >>= 16;
        num >>= 16;
    }
    while (den >= (1 << 16)) {
        den >>= 1;
        num >>= 1;
    }
    int64_t max = (1 << 30) >> sh;
    if (!den) {
        return 0;
    }
    num = num > max ? max : num < -max ? -max : num;
    return (int32_t)((uint32_t)(int32_t)num << sh) / (int32_t)den;
}

static int64_t cross(struct lineqr_pt a, struct lineqr_pt b)
{
    return (int64_t)a.x * b.y - (int64_t)a.y * b.x;
}

// The length of d, Q8.
static int32_t length(struct lineqr_pt d)
{
    int32_t x = d.x >> 4;
    int32_t y = d.y >> 4;
    return (int32_t)isqrt((uint32_t)(x * x + y * y)) << 4;
}

// Approximate length of d, up to 12% too long.
static int32_t length_fast(struct lineqr_pt d)
{
    int32_t x = iabs(d.x);
    int32_t y = iabs(d.y);
    return x > y ? x + y / 2 : y + x / 2;
}

// A pixel that must be in the ring: 1 is dark, 0 is light.
static int ring_raw(const struct lineqr *q, int32_t x, int32_t y)
{
    return (q->ring[y & (LINEQR_RING - 1)][x >> 3] >> (7 - (x & 7))) & 1;
}

// A pixel of the ring, or -1 if it is outside the frame or no longer in the ring.
static int ring_px(const struct lineqr *q, int32_t x, int32_t y)
{
    if (x < 0 || y < 0 || (uint32_t)x >= q->w || y > q->top || q->top - y >= LINEQR_RING) {
        return -1;
    }
    return ring_raw(q, x, y);
}

// Reads the module at p. One pixel is enough: a majority of 3 x 3 pixels didn't read more codes.
static int sample(const struct lineqr *q, struct lineqr_pt p)
{
    return ring_px(q, p.x >> 8, p.y >> 8);
}

// ---- the grid ----

// The grid maps modules to pixels with a projective map. It is set by its four corners cp:
// the centers of the three finder patterns and the matching point in the fourth corner.
//
// For the module (u, v), with k = n - 7, s = (u - 3) / k and t = (v - 3) / k,
// the pixel is (a s + b t + c) / (g s + h t + 1). This is Heckbert's square to quadrilateral map.
//
// hx, hy and hw hold the map for u and v in Q8, with k already included:
// hx[0..1] in Q20 pixels per module, hx[2] in Q20 pixels, hw in Q14. hy is like hx.
static void grid_set(struct lineqr *q)
{
    const struct lineqr_pt *p = q->cp;
    int32_t k = (int32_t)q->code.n - 7;
    struct lineqr_pt s = {p[0].x - p[1].x + p[2].x - p[3].x, p[0].y - p[1].y + p[2].y - p[3].y};
    struct lineqr_pt d1 = {p[1].x - p[2].x, p[1].y - p[2].y};
    struct lineqr_pt d2 = {p[3].x - p[2].x, p[3].y - p[2].y};
    int64_t den = cross(d1, d2);
    int32_t g = ratio(cross(s, d2), den, 14);
    int32_t h = ratio(cross(d1, s), den, 14);
    struct lineqr_pt a = {p[1].x - p[0].x + (int32_t)(((int64_t)g * p[1].x) >> 14),
                          p[1].y - p[0].y + (int32_t)(((int64_t)g * p[1].y) >> 14)};
    struct lineqr_pt b = {p[3].x - p[0].x + (int32_t)(((int64_t)h * p[3].x) >> 14),
                          p[3].y - p[0].y + (int32_t)(((int64_t)h * p[3].y) >> 14)};

    q->hx[0] = (a.x * 4096) / k;
    q->hx[1] = (b.x * 4096) / k;
    q->hx[2] = (p[0].x * 4096) - 3 * (q->hx[0] + q->hx[1]);
    q->hy[0] = (a.y * 4096) / k;
    q->hy[1] = (b.y * 4096) / k;
    q->hy[2] = (p[0].y * 4096) - 3 * (q->hy[0] + q->hy[1]);
    q->hw[0] = (g * 64) / k;
    q->hw[1] = (h * 64) / k;
    q->hw[2] = (1 << 14) - 3 * ((q->hw[0] + q->hw[1]) >> 6);

    struct lineqr_pt e1 = {p[1].x - p[0].x, p[1].y - p[0].y};
    struct lineqr_pt e2 = {p[3].x - p[0].x, p[3].y - p[0].y};
    q->m = (length(e1) + length(e2)) / (2 * k);
}

// The pixel of the grid point (u, v), in Q8 modules.
static struct lineqr_pt map(const struct lineqr *q, int32_t u, int32_t v)
{
    int32_t w = q->hw[2] + ((q->hw[0] * u) >> 14) + ((q->hw[1] * v) >> 14);
    int32_t x = q->hx[2] + (int32_t)(((int64_t)q->hx[0] * u + (int64_t)q->hx[1] * v) >> 8);
    int32_t y = q->hy[2] + (int32_t)(((int64_t)q->hy[0] * u + (int64_t)q->hy[1] * v) >> 8);

    if (w < (1 << 12)) {
        w = 1 << 12; // beyond the horizon of the code plane
    }
    // 1 / w in Q28, so x and y share one division
    int64_t inv = (1 << 28) / w;
    return (struct lineqr_pt){(int32_t)((x * inv) >> 26), (int32_t)((y * inv) >> 26)};
}

// ---- the fit ----

// The camera moves between frames and even during a frame, and the map of the last frame isn't
// exact. So the tracker also measures how far the code is off the grid, in modules:
// fit[0] along u and fit[1] along v.
//
// Each fit is a plane over the grid, c0 + cu U + cv V, in half modules from the center:
// U = 2u - (n - 1) and V = 2v - (n - 1).
//
// Old measurements fade out, because the sums lose 1/8 on each line.
// So the fit can follow a smooth change down the code. One map for the whole code can't do that.

static int32_t plane(const struct lineqr_fit *f, int32_t u, int32_t v)
{
    return f->c0 + ((f->cu * u + f->cv * v) >> 10);
}

static void fit_add(struct lineqr_fit *f, int32_t u, int32_t v, int32_t t, int32_t w)
{
    f->s[0] += w;
    f->s[1] += w * u;
    f->s[2] += w * v;
    f->s[3] += w * u * u;
    f->s[4] += w * u * v;
    f->s[5] += w * v * v;
    f->t[0] += w * t;
    f->t[1] += w * u * t;
    f->t[2] += w * v * t;
}

static void fit_decay(struct lineqr_fit *f)
{
    for (int i = 0; i < 6; i++) {
        f->s[i] -= f->s[i] / 8;
    }
    for (int i = 0; i < 3; i++) {
        f->t[i] -= f->t[i] / 8;
    }
}

// Least squares around the mean of the points.
// A few points in one corner only tell us c0, not the slopes.
// So we pull the slopes towards their last values (ridge), and more points weaken that pull.
// Pulling them to zero would make them too small,
// and the far end of a row would slip to the next module.
static void fit_solve(struct lineqr_fit *f, int32_t n)
{
    int32_t s0 = f->s[0];
    if (s0 < 3 * W_EDGE) {
        return;
    }
    int32_t um = f->s[1] * 16 / s0; // the means, with 4 extra bits
    int32_t vm = f->s[2] * 16 / s0;
    int32_t tm = f->t[0] * 16 / s0;
    int64_t ridge = 2 * W_EDGE * n * n;
    int64_t suu = f->s[3] - (((int64_t)f->s[1] * um) >> 4) + ridge;
    int64_t suv = f->s[4] - (((int64_t)f->s[1] * vm) >> 4);
    int64_t svv = f->s[5] - (((int64_t)f->s[2] * vm) >> 4) + ridge;
    int64_t tu = f->t[1] - (((int64_t)f->s[1] * tm) >> 4) + ((ridge * f->cu) >> 10);
    int64_t tv = f->t[2] - (((int64_t)f->s[2] * tm) >> 4) + ((ridge * f->cv) >> 10);
    int64_t det = suu * svv - suv * suv;

    f->cu = ratio(svv * tu - suv * tv, det, 10);
    f->cv = ratio(suu * tv - suv * tu, det, 10);
    f->c0 = (tm >> 4) - ((f->cu * um + f->cv * vm) >> 14);
}

// The center of module (u2 / 2, v2 / 2), corrected by the fit.
static struct lineqr_pt pos(const struct lineqr *q, int32_t u2, int32_t v2)
{
    int32_t n1 = (int32_t)q->code.n - 1;
    return map(q, u2 * 128 + plane(&q->fit[0], u2 - n1, v2 - n1),
               v2 * 128 + plane(&q->fit[1], u2 - n1, v2 - n1));
}

// ---- edges ----

// Looks for the edge between two neighbor modules with centers p0 and p1.
// If they have different colors and the color changes only once on the way,
// that change is their common edge.
//
// f gets its place on the way, 0 to 256. It is 128 if the edge is exactly where the grid has it.
// We take steps of half a pixel or less. Their number is a power of 2, so we need no division.
// The caller has just read p1: it is in the ring and has the color b1.
static int walk(const struct lineqr *q, struct lineqr_pt p0, struct lineqr_pt p1, int b1,
                int32_t *f)
{
    int b0 = sample(q, p0);

    if (b0 < 0 || b0 == b1) {
        return 0;
    }
    struct lineqr_pt d = {p1.x - p0.x, p1.y - p0.y};
    int32_t len = length_fast(d);
    int32_t sh = 1;
    if (len < FX) {
        return 0;
    }
    while (((FX / 2) << sh) < len) {
        sh++;
    }
    int32_t sx = d.x * FX >> sh;
    int32_t sy = d.y * FX >> sh;
    int32_t x = p0.x * FX;
    int32_t y = p0.y * FX;
    int32_t at = -1;
    int last = b0;

    // both ends are in the ring, so everything between them is too
    for (int32_t i = 1; i < 1 << sh; i++) {
        x += sx;
        y += sy;
        int v = ring_raw(q, x >> 16, y >> 16);
        if (v != last) {
            if (at >= 0) {
                return 0; // more than one change, so this is noise
            }
            at = i;
            last = v;
        }
    }
    if (at < 0) {
        return 0;
    }
    *f = ((2 * at - 1) << 8) >> (sh + 1); // the change is between the steps at - 1 and at
    return 1;
}

// ---- the tracker ----

// The position of grid corner j, in half modules.
static void corner(const struct lineqr *q, uint32_t j, int32_t *u2, int32_t *v2)
{
    int32_t far = 2 * ((int32_t)q->code.n - 4);
    *u2 = j == 1 || j == 2 ? far : 6;
    *v2 = j >= 2 ? far : 6;
}

// Adds a finder pattern of this frame to both fits, with a high weight.
// p is its center in the frame, and (u2, v2) is where the grid has it, in half modules.
// If it is off by a module or more, the edges have followed the wrong modules.
// Then we move the fits by whole modules.
static void anchor_fit(struct lineqr *q, int32_t u2, int32_t v2, struct lineqr_pt p)
{
    int32_t n1 = (int32_t)q->code.n - 1;
    struct lineqr_pt e = pos(q, u2, v2);
    struct lineqr_pt eu = pos(q, u2 + 2, v2);
    struct lineqr_pt ev = pos(q, u2, v2 + 2);
    struct lineqr_pt du = {eu.x - e.x, eu.y - e.y};
    struct lineqr_pt dv = {ev.x - e.x, ev.y - e.y};
    struct lineqr_pt off = {p.x - e.x, p.y - e.y};
    int64_t den = cross(du, dv);
    int32_t d[2] = {ratio(cross(off, dv), den, 8), ratio(cross(du, off), den, 8)};

    for (int i = 0; i < 2; i++) {
        struct lineqr_fit *f = &q->fit[i];
        int32_t k = (d[i] + (d[i] < 0 ? -128 : 128)) / 256;
        if (k && q->started) {
            q->st.slips++;
            f->t[0] += k * 256 * f->s[0];
            f->t[1] += k * 256 * f->s[1];
            f->t[2] += k * 256 * f->s[2];
            f->c0 += k * 256;
            d[i] -= k * 256;
        }
        fit_add(f, u2 - n1, v2 - n1, plane(f, u2 - n1, v2 - n1) + d[i], W_FINDER);
        fit_solve(f, (int32_t)q->code.n);
    }
}

// Measures the edge between two neighbor modules on a grid axis and adds it to the fit of that
// axis. p was just read and has the color b. p0 is the module before it, or after it if flip is
// set. (u, v) is where the grid has the edge, in half modules.
static void edge(struct lineqr *q, struct lineqr_fit *f, struct lineqr_pt p0, struct lineqr_pt p,
                 int b, int32_t u, int32_t v, int flip)
{
    int32_t n1 = (int32_t)q->code.n - 1;
    int32_t at;

    if (walk(q, p0, p, b, &at)) {
        at = flip ? 128 - at : at - 128;
        fit_add(f, u - n1, v - n1, plane(f, u - n1, v - n1) + at, W_EDGE);
        q->st.points++;
    }
}

// Converts a line from Q8 to quarter lines, the unit of yn.
static int16_t quarters(int32_t y)
{
    y >>= 6;
    return (int16_t)(y >= DONE ? DONE - 1 : y < -DONE ? -DONE : y);
}

static struct lineqr_pt last_pos(const struct lineqr *q, int32_t c)
{
    return (struct lineqr_pt){q->lx[c] * 8, q->ly[c] * 8};
}

// Finds the place of module (c, r) from the last module we read in column c.
// In a turned code, that one can be up to two rows below r, so we go back up.
// `down` is the step from one row to the next at this place.
static int row_pos(const struct lineqr *q, int32_t c, int32_t r, struct lineqr_pt down,
                   struct lineqr_pt *p)
{
    if (c < 0 || c >= (int32_t)q->code.n) {
        return 0;
    }
    int32_t k = (int32_t)q->rn[c] - 1 - r;
    if (k < 0 || k > 2) {
        return 0;
    }
    *p = last_pos(q, c);
    p->x -= k * down.x;
    p->y -= k * down.y;
    return 1;
}

// Reads module (c, r). For every second module, we also measure the edges to its neighbors:
// the one above, and the one on the left or right.
// Which side depends on the slope of the rows, because we need one that was already read.
// We keep the place of the last module in each column, so each module needs only one pos().
static void module_event(struct lineqr *q, int32_t c, int32_t r)
{
    int32_t n = (int32_t)q->code.n;
    struct lineqr_pt p = pos(q, 2 * c, 2 * r);
    struct lineqr_pt up = last_pos(q, c);
    int s = sample(q, p);

    q->started = 1;
    if (s < 0) {
        q->st.lost++;
    } else {
        uint32_t back = (uint32_t)(q->top - (p.y >> 8));
        q->st.back = back > q->st.back ? back : q->st.back;
        if (s) {
            q->code.mat[r][c >> 3] |= (uint8_t)(0x80 >> (c & 7));
        }
    }
    if (s >= 0 && r > 0 && !((c + r) & 1)) {
        struct lineqr_pt down = {p.x - up.x, p.y - up.y};
        struct lineqr_pt side;
        // a big code has enough edges, so we alternate between the two
        uint32_t above = n < EDGES_BOTH || (r & 2);
        uint32_t beside = n < EDGES_BOTH || !(r & 2);
        if (above) {
            edge(q, &q->fit[1], up, p, s, 2 * c, 2 * r - 1, 0);
        }
        if (beside && row_pos(q, c - 1, r, down, &side)) {
            edge(q, &q->fit[0], side, p, s, 2 * c - 1, 2 * r, 0);
        } else if (beside && row_pos(q, c + 1, r, down, &side)) {
            edge(q, &q->fit[0], side, p, s, 2 * c + 1, 2 * r, 1);
        }
    }
    if ((c == 3 || c == n - 4) && (r == 3 || r == n - 4)) {
        uint32_t j = r == 3 ? (c == 3 ? 0 : 1) : (c == 3 ? 3 : 2);
        q->ncp[j] = p;
        q->ncp_ok[j] = 1;
    }
    if (q->debug) {
        q->debug[2 * (r * n + c)] = (int16_t)(p.x >> 8);
        q->debug[2 * (r * n + c) + 1] = (int16_t)(p.y >> 8);
    }
    q->lx[c] = (int16_t)(p.x >> 3);
    q->ly[c] = (int16_t)(p.y >> 3);
    q->rn[c] = (uint8_t)(r + 1);
    // DONE if the column is finished, so track_line() only has to compare the line
    q->yn[c] = r + 1 >= n ? DONE : quarters(r > 0 ? 2 * p.y - up.y : pos(q, 2 * c, 2).y);
}

// Runs the tracker for line t, which is q->delay lines behind the camera.
// In an upright code, all modules of a row are due on the same line, and then none for some lines.
// So we read at most `max` modules per line and continue at that column on the next line.
static void track_line(struct lineqr *q, int32_t t, uint32_t max)
{
    uint32_t n = q->code.n;
    int32_t t4 = t > 8000 ? DONE - 1 : 4 * t + 3;
    uint32_t got = 0;

    for (uint32_t j = 0; j < 4; j++) {
        if (q->fseen[j] == 1 && (q->fpos[j].y >> 8) <= t) {
            int32_t u2;
            int32_t v2;
            q->fseen[j] = 2;
            corner(q, j, &u2, &v2);
            anchor_fit(q, u2, v2, q->fpos[j]);
        }
    }
    const int16_t *yn = q->yn;
    uint32_t c = q->col;
    for (uint32_t i = n; i; i--) {
        if (yn[c] <= t4) {
            while (yn[c] <= t4 && got < max) {
                module_event(q, (int32_t)c, q->rn[c]);
                got++;
            }
            if (got >= max) {
                break;
            }
        }
        if (++c == n) {
            c = 0;
        }
    }
    q->col = c;
    fit_decay(&q->fit[0]);
    fit_decay(&q->fit[1]);
    if (got) {
        fit_solve(&q->fit[0], (int32_t)n);
        fit_solve(&q->fit[1], (int32_t)n);
    }
}

static void track_start(struct lineqr *q)
{
    int32_t n = (int32_t)q->code.n;

    grid_set(q);
    int32_t m = q->m >> 8;
    memset(q->fit, 0, sizeof(q->fit));
    memset(q->code.mat, 0, sizeof(q->code.mat));
    memset(q->rn, 0, sizeof(q->rn));
    memset(q->fseen, 0, sizeof(q->fseen));
    memset(q->ncp_ok, 0, sizeof(q->ncp_ok));
    q->started = 0;
    q->col = 0;
    // A module must still be in the ring when we read it.
    // We can be up to one module late (see track_line()),
    // and walk() goes up one more module to the one above.
    q->delay = LINEQR_RING - 5 * m / 2 - 5;
    // the average number of modules per line in an upright code, and some extra
    q->max = (uint32_t)(9 * n / (8 * (m ? m : 1)) + 4);
    for (int32_t c = 0; c < n; c++) {
        q->yn[c] = quarters(map(q, c * FX, 0).y);
    }
}

// Call this when the corners have changed and no module was read yet.
// It updates the line where the first row of each column is due.
static void grid_moved(struct lineqr *q)
{
    grid_set(q);
    for (uint32_t c = 0; c < q->code.n; c++) {
        q->yn[c] = quarters(map(q, (int32_t)c * FX, 0).y);
    }
}

// Turns and scales the grid around corner a so that corner b is at p.
static void grid_stretch(struct lineqr *q, uint32_t a, uint32_t b, struct lineqr_pt p)
{
    struct lineqr_pt o = q->cp[a];
    struct lineqr_pt from = {q->cp[b].x - o.x, q->cp[b].y - o.y};
    struct lineqr_pt to = {p.x - o.x, p.y - o.y};
    int64_t den = (int64_t)from.x * from.x + (int64_t)from.y * from.y;
    int64_t re = ratio((int64_t)to.x * from.x + (int64_t)to.y * from.y, den, 14);
    int64_t im = ratio((int64_t)to.y * from.x - (int64_t)to.x * from.y, den, 14);

    for (uint32_t j = 0; j < 4; j++) {
        struct lineqr_pt d = {q->cp[j].x - o.x, q->cp[j].y - o.y};
        q->cp[j].x = o.x + (int32_t)((re * d.x - im * d.y) >> 14);
        q->cp[j].y = o.y + (int32_t)((im * d.x + re * d.y) >> 14);
    }
    grid_moved(q);
}

// Uses a finder pattern of this frame to correct the grid of a track frame.
// If early is set, we only know its rows and haven't checked its column yet, so it may be false.
//
// As long as no module was read:
// - The first finder moves the grid to where the code is now.
// - If that was an early one, the first checked one moves the grid again,
//   starting from where the last frame had it.
// - The second checked one turns and scales the grid. The code turns and changes its size a little
//   between frames, and that is enough to be a module off at the far side.
//
// All checked finders also go into the fit and into the grid of the next frame.
static void track_finder(struct lineqr *q, const struct lineqr_finder *f, uint32_t early)
{
    uint32_t none = (2 + q->code.turn) & 3; // the corner without a finder pattern
    uint32_t first = !early && q->anchor < 2;
    uint32_t best = 4;
    int32_t best_d = !q->anchor || first ? GATE * q->m : GATE * q->m / 2;
    struct lineqr_pt sh = {0, 0};

    for (uint32_t j = 0; j < 4; j++) {
        int32_t u2;
        int32_t v2;
        // an early one must be about as big as the finder of the last frame
        if (j == none || (early && 3 * iabs(f->size - q->cp_size[j]) > q->cp_size[j])) {
            continue;
        }
        corner(q, j, &u2, &v2);
        struct lineqr_pt e = map(q, u2 * 128, v2 * 128);
        struct lineqr_pt d = {f->p.x - e.x, f->p.y - e.y - (early ? q->cp_ey[j] : 0)};
        if (first) {
            d.x += q->shift.x;
            d.y += q->shift.y;
        }
        if (length_fast(d) < best_d) {
            best_d = length_fast(d);
            best = j;
            sh = d;
        }
    }
    if (best == 4) {
        return;
    }
    if (!q->started && (!q->anchor || first)) {
        struct lineqr_pt d = {sh.x - q->shift.x, sh.y - q->shift.y};
        for (uint32_t j = 0; j < 4; j++) {
            q->cp[j].x += d.x;
            q->cp[j].y += d.y;
        }
        grid_moved(q);
        q->shift = sh;
    }
    if (early) {
        q->anchor = q->anchor ? q->anchor : 1;
        return;
    }
    q->anchor = 2;
    if (!q->fseen[best]) {
        uint32_t seen = 0;
        uint32_t a = 0;
        for (uint32_t j = 0; j < 4; j++) {
            if (q->fseen[j]) {
                seen++;
                a = j;
            }
        }
        if (seen == 1 && !q->started) {
            grid_stretch(q, a, best, f->p);
        }
        q->fseen[best] = 1;
        q->fpos[best] = f->p;
        q->fey[best] = f->ey;
        q->fsize[best] = f->size;
        q->st.finders++;
    }
}

// Returns how many modules of the two timing patterns are correct, in percent.
// The matrix may be turned, so the patterns are in row 6 or n - 7 and in column 6 or n - 7.
static uint32_t timing_score(const struct lineqr *q)
{
    uint32_t n = q->code.n;
    uint32_t best = 0;

    for (uint32_t k = 0; k < 4; k++) {
        uint32_t row = k & 1 ? n - 7 : 6;
        uint32_t col = k & 2 ? n - 7 : 6;
        uint32_t ok = 0;
        for (uint32_t i = 8; i < n - 8; i++) {
            ok += ((q->code.mat[row][i >> 3] >> (7 - (i & 7))) & 1) == ((i + 1) & 1);
            ok += ((q->code.mat[i][col >> 3] >> (7 - (col & 7))) & 1) == ((i + 1) & 1);
        }
        best = ok > best ? ok : best;
    }
    return n > 16 ? best * 50 / (n - 16) : 0;
}

// Ends a track frame and sets the grid for the next one: from the finders of this frame,
// and from the tracked position of the corner without a finder.
// Returns 1 if the timing patterns look right.
static uint32_t track_finish(struct lineqr *q)
{
    uint32_t none = (2 + q->code.turn) & 3;
    uint32_t seen = 0;
    uint32_t all = 1;

    q->st.timing = timing_score(q);
    for (uint32_t j = 0; j < 4; j++) {
        seen += q->fseen[j] != 0;
        all &= q->fseen[j] || q->ncp_ok[j];
    }
    if (seen == 3 && q->st.timing < 80) {
        // The tracker lost the code, so we can't trust its fourth corner.
        // Calculate it from the three finders instead. They would give a parallelogram,
        // and we keep the corner as far off from that as it was before.
        const struct lineqr_pt *o = q->cp;
        const struct lineqr_pt *f = q->fpos;
        uint32_t a = (none + 1) & 3;
        uint32_t b = (none + 3) & 3;
        uint32_t c = (none + 2) & 3;
        q->ncp[none].x = f[a].x + f[b].x - f[c].x + o[none].x - o[a].x - o[b].x + o[c].x;
        q->ncp[none].y = f[a].y + f[b].y - f[c].y + o[none].y - o[a].y - o[b].y + o[c].y;
        all = 1;
    }
    if (seen >= 2 && all) {
        for (uint32_t j = 0; j < 4; j++) {
            q->cp[j] = q->fseen[j] ? q->fpos[j] : q->ncp[j];
            q->cp_ey[j] = q->fseen[j] ? q->fey[j] : 0;
            q->cp_size[j] = q->fseen[j] ? q->fsize[j] : q->cp_size[j];
        }
        q->miss = 0;
    } else {
        q->miss++;
    }
    q->bad = q->st.timing < 80 ? q->bad + 1 : 0;
    if (q->miss >= 2 || q->bad >= 3) {
        q->mode = LINEQR_SEARCH;
    }
    return q->st.timing >= 80;
}

// ---- the probes ----

// A probe counts the dark runs along a timing pattern, from one finder to the next.
// These are the bottom rows of both finders and the (n - 15) / 2 dark modules between them.
//
// A line that misses the timing pattern crosses data, where the runs have random lengths.
// So a run is odd if it is much longer or shorter than the last one of its color,
// and only a few odd runs are allowed.
//
// If we see the code straight from the front, the color changes are evenly spread.
// If it is tilted, their mean moves away from the middle. That gives us the perspective.

// Counts a color change at step p->i. The first one has no complete run before it.
static void probe_change(struct lineqr_probe *p)
{
    if (p->cnt) {
        uint32_t gap = (uint32_t)p->i - p->last;
        uint32_t old = p->gap[p->cur];
        if (old && 2 * absdiff(gap, old) > (gap < old ? gap : old) + 2 && p->odd < 255) {
            p->odd++;
        }
        p->gap[p->cur] = (uint16_t)gap;
    } else {
        p->first = (uint16_t)p->i;
    }
    p->last = (uint16_t)p->i;
    p->sum += p->i;
    p->cnt++;
}

// Reads up to `max` steps of a probe line and returns how many it read.
// The line was placed with the finders of the last frame. It starts at the finder of its upper end.
// By now we usually found that one again in this frame, so we move the line with it.
static uint32_t probe_line(struct lineqr *q, struct lineqr_probe *p, int32_t t, uint32_t max)
{
    // runs shorter than a third of a module are noise
    uint32_t min = (uint32_t)(p->fine ? 2 * (q->m >> 8) / 3 + 1 : (q->m + FX) / (3 * FX));
    uint32_t end = p->rev ? 1 + (uint32_t)(p - q->probe) / LINEQR_PROBES : 0;
    struct lineqr_pt sh = q->tri_seen[end] ? q->tri_sh[end] : q->shift;
    uint32_t k = 0;

    if (!p->on && !p->bad && ((p->at.y >> 8) + sh.y) >> 8 <= t) {
        p->at.x += sh.x * FX;
        p->at.y += sh.y * FX;
        p->on = 1;
    }
    if (!p->on || p->bad) {
        return 0;
    }
    struct lineqr_pt at = p->at;
    int32_t left = p->steps - p->i + 1;
    for (; k < max && left > 0 && at.y >> 16 <= t; k++, left--) {
        int v = ring_px(q, at.x >> 16, at.y >> 16);
        if (v < 0) {
            p->bad = 1;
            break;
        }
        if (v == p->cur) {
            p->same = 0;
        } else if (++p->same >= min) {
            // the first change is only the start of the line, inside the finder
            p->i = p->steps + 1 - left;
            if (p->runs) {
                probe_change(p);
            }
            p->cur = (uint8_t)v;
            p->runs = (uint8_t)(p->runs + v);
            p->same = 0;
        }
        at.x += p->step.x;
        at.y += p->step.y;
    }
    p->i = p->steps + 1 - left;
    p->at = at;
    return k;
}

// Runs the probes for line t.
// In an upright code, a timing pattern is on one line, and so are all its probes.
// So we read at most `max` steps per line and continue at that probe on the next line.
static void probe_lines(struct lineqr *q, int32_t t, uint32_t max)
{
    for (uint32_t i = 0; i < 2 * LINEQR_PROBES && max; i++) {
        max -= probe_line(q, &q->probe[q->col], t, max);
        if (max) {
            q->col = q->col + 1 < 2 * LINEQR_PROBES ? q->col + 1 : 0;
        }
    }
}

// Places the lines of a probe frame, LINEQR_PROBES for each timing pattern.
// The pattern is 3 modules from the line between the two finder centers, towards the third finder.
// We use the module size of each finder for its own end.
//
// The code turns and changes its size a little between frames,
// so we know the far end of a line less well than its start.
// That is why most lines fan out there, half a module apart.
//
// The delay gives us time to find the finder at the upper end first.
static void probe_start(struct lineqr *q)
{
    int32_t k = q->nm - 7;
    struct lineqr_pt e1 = {q->tri[1].x - q->tri[0].x, q->tri[1].y - q->tri[0].y};
    struct lineqr_pt e2 = {q->tri[2].x - q->tri[0].x, q->tri[2].y - q->tri[0].y};

    q->m = (length(e1) + length(e2)) / (2 * k);
    // If a timing pattern is on a single camera line, its probes need about 20 more lines
    // (see probe_lines()). That line must still be in the ring then.
    q->delay = 9 * (q->m >> 8) + 2;
    if (q->delay > LINEQR_RING - 24) {
        q->delay = LINEQR_RING - 24;
    }
    q->col = 0;
    memset(q->probe, 0, sizeof(q->probe));
    memset(q->tri_seen, 0, sizeof(q->tri_seen));
    for (uint32_t s = 0; s < 2; s++) {
        struct lineqr_pt a = q->tri[0];
        struct lineqr_pt b = q->tri[1 + s];
        struct lineqr_pt down = s ? e1 : e2;
        int64_t den = (int64_t)5 * k * (q->tri_size[0] + q->tri_size[2 - s]);
        for (int32_t j = 0; j < LINEQR_PROBES; j++) {
            struct lineqr_probe *p = &q->probe[s * LINEQR_PROBES + j];
            uint32_t rev = b.y < a.y;
            // Offsets from the middle of the row, in tenths of a module, at the near and the far
            // end. Two lines run along the row, at (-3, -3) and (3, 3). The others start in the
            // middle and fan out to 0, -5, 5, -10 and 10.
            int32_t fan = j < 2 ? 0 : (j & 1 ? 5 : -5) * ((j - 1) / 2);
            int32_t near = 30 + (j < 2 ? 6 * j - 3 : 0);
            int32_t far = 30 + (j < 2 ? 6 * j - 3 : fan);
            int64_t fa = (int64_t)(rev ? far : near) * q->tri_size[0];
            int64_t fb = (int64_t)(rev ? near : far) * q->tri_size[1 + s];
            struct lineqr_pt p0 = {a.x + ratio(down.x * fa, den, 0),
                                   a.y + ratio(down.y * fa, den, 0)};
            struct lineqr_pt p1 = {b.x + ratio(down.x * fb, den, 0),
                                   b.y + ratio(down.y * fb, den, 0)};
            if (rev) {
                struct lineqr_pt tmp = p0;
                p0 = p1;
                p1 = tmp;
            }
            p->rev = (uint8_t)rev;
            struct lineqr_pt d = {p1.x - p0.x, p1.y - p0.y};
            // A short line has few color changes, and we need their exact places for the
            // perspective. So we read it in half-pixel steps.
            p->steps = length(d) >> 8;
            p->fine = p->steps < PROBE_FINE;
            p->steps = p->fine ? 2 * p->steps + 2 : p->steps + 1;
            p->at = (struct lineqr_pt){p0.x * FX, p0.y * FX};
            p->step = (struct lineqr_pt){d.x * FX / p->steps, d.y * FX / p->steps};
        }
    }
}

// The code size that a probe counted, or 0 if we can't trust it.
static int32_t probe_n(const struct lineqr *q, const struct lineqr_probe *p)
{
    int32_t n = 2 * (p->runs - 2) + 15;
    // it starts and ends in a finder: two changes for each dark run except the first
    if (p->bad || p->i <= p->steps || p->runs < 5 || !(p->runs & 1) || p->cnt != 2 * p->runs - 2 ||
        8 * p->odd > p->cnt) {
        return 0;
    }
    return n <= LINEQR_N_MAX && iabs(n - q->nm) <= 8 ? n : 0;
}

// Returns the code size that most probes counted, or 0.
// g gets the perspective along each timing pattern, in Q14.
static int32_t probe_finish(const struct lineqr *q, int32_t *g)
{
    int32_t best_n = 0;
    uint32_t best = 0;
    uint32_t tie = 0;
    for (uint32_t i = 0; i < 2 * LINEQR_PROBES; i++) {
        int32_t n = probe_n(q, &q->probe[i]);
        uint32_t c = 0;
        for (uint32_t j = 0; n && j < 2 * LINEQR_PROBES; j++) {
            c += probe_n(q, &q->probe[j]) == n;
        }
        if (c > best) {
            best = c;
            best_n = n;
            tie = 0;
        } else if (c == best && n != best_n) {
            tie = 1;
        }
    }
    if (!best || tie) {
        return 0;
    }
    // On the code itself, the changes are evenly spread.
    // With a perspective g between the first and the last one, their mean is off the middle.
    // As a part of the span, that is d = A g - A g^2 / 2, with A = (n - 2) / (6 (n - 1)).
    // Here n is the number of changes. So g = x + x^2 / 2 with x = d / A.
    //
    // The first change is 3.5 modules from the finder center.
    // That is the part a of the way between the two centers.
    int32_t a = (7 << 13) / (best_n - 7);
    for (uint32_t s = 0; s < 2; s++) {
        int32_t xs[LINEQR_PROBES];
        int32_t cnt = 0;
        for (uint32_t j = 0; j < LINEQR_PROBES; j++) {
            const struct lineqr_probe *p = &q->probe[s * LINEQR_PROBES + j];
            if (probe_n(q, p) != best_n) {
                continue;
            }
            int32_t d = ratio((int64_t)(2 * p->sum - p->cnt * (p->first + p->last)) * 8192,
                              (int64_t)p->cnt * (p->last - p->first), 0);
            int32_t x = d * 6 * (p->cnt - 1) / (p->cnt - 2);
            x = p->rev ? -x : x;
            // Sort them for the median, because a line at the edge of the row sees some changes
            // late.
            int32_t k = cnt++;
            for (; k > 0 && xs[k - 1] > x; k--) {
                xs[k] = xs[k - 1];
            }
            xs[k] = x;
        }
        // a small code has too few changes to measure this, and little perspective anyway
        g[s] = 0;
        if (cnt && best_n >= 33) {
            int32_t x = (xs[(cnt - 1) / 2] + xs[cnt / 2]) / 2;
            x += (x * x) >> 15;
            g[s] = x * (1 << 14) / ((1 << 14) - 2 * a - ((x * a) >> 14));
            g[s] = g[s] > 6554 ? 6554 : g[s] < -6554 ? -6554 : g[s];
        }
    }
    return best_n;
}

// Sets the grid for the track frames from the finders t (TL, TR, BL), the size and the perspective.
// We turn the grid by quarter turns until its rows go right in the frame and its columns go down.
// Then the modules of each column arrive in order.
static void track_setup(struct lineqr *q, const struct lineqr_pt *t, const int32_t *ey, int32_t n,
                        const int32_t *g)
{
    int32_t cey[4] = {ey[0], ey[1], 0, ey[2]};
    int32_t csize[4] = {q->tri_size[0], q->tri_size[1], 0, q->tri_size[2]};
    int32_t den = (1 << 14) + g[0] + g[1];
    struct lineqr_pt br = {t[1].x + t[2].x - t[0].x + (int32_t)(((int64_t)g[0] * t[1].x) >> 14) +
                               (int32_t)(((int64_t)g[1] * t[2].x) >> 14),
                           t[1].y + t[2].y - t[0].y + (int32_t)(((int64_t)g[0] * t[1].y) >> 14) +
                               (int32_t)(((int64_t)g[1] * t[2].y) >> 14)};
    struct lineqr_pt c[4] = {
        t[0], t[1], {(br.x >> 4) * (1 << 14) / den * 16, (br.y >> 4) * (1 << 14) / den * 16}, t[2]};
    uint32_t k = 0;
    int32_t best = -0x7fffffff;

    for (uint32_t i = 0; i < 4; i++) {
        struct lineqr_pt d = {c[(i + 1) & 3].x - c[i].x, c[(i + 1) & 3].y - c[i].y};
        if (d.x - iabs(d.y) > best) {
            best = d.x - iabs(d.y);
            k = i;
        }
    }
    for (uint32_t i = 0; i < 4; i++) {
        q->cp[i] = c[(i + k) & 3];
        q->cp_ey[i] = cey[(i + k) & 3];
        q->cp_size[i] = csize[(i + k) & 3];
    }
    q->code.n = (uint32_t)n;
    q->code.turn = (4 - k) & 3;
    q->miss = 0;
    q->bad = 0;
    q->mode = LINEQR_TRACK;
}

// ---- finder patterns ----

// Looks for three finders that belong to one code:
// a corner with two legs of about the same length, at about a right angle.
// Real finders have more rows than false ones, so the rows count most.
// Sets tri (TL, TR, BL), tri_size, tri_ey and nm. Returns 1 if it found three.
static uint32_t triple(struct lineqr *q)
{
    int32_t best = 0x7fffffff;
    uint32_t found = 0;

    for (uint32_t i = 0; i < q->nfind; i++) {
        for (uint32_t j = 0; j < q->nfind; j++) {
            for (uint32_t k = j + 1; k < q->nfind; k++) {
                const struct lineqr_finder *f[3] = {&q->find[i], &q->find[j], &q->find[k]};
                if (i == j || i == k) {
                    continue;
                }
                int32_t smin = f[0]->size;
                int32_t smax = f[0]->size;
                int32_t rows = 0;
                for (int t = 0; t < 3; t++) {
                    smin = f[t]->size < smin ? f[t]->size : smin;
                    smax = f[t]->size > smax ? f[t]->size : smax;
                    rows += f[t]->rows < 307 ? (int32_t)f[t]->rows : 307;
                }
                struct lineqr_pt e1 = {f[1]->p.x - f[0]->p.x, f[1]->p.y - f[0]->p.y};
                struct lineqr_pt e2 = {f[2]->p.x - f[0]->p.x, f[2]->p.y - f[0]->p.y};
                int32_t l1 = length(e1);
                int32_t l2 = length(e2);
                int32_t lmin = l1 < l2 ? l1 : l2;
                int32_t lmax = l1 < l2 ? l2 : l1;
                if (5 * smax > 9 * smin || 5 * lmin < 6 * smax || 5 * lmax > 8 * lmin) {
                    continue;
                }
                int64_t dot = (int64_t)e1.x * e2.x + (int64_t)e1.y * e2.y;
                int32_t cos = ratio(dot < 0 ? -dot : dot, (int64_t)l1 * l2, 10);
                int32_t score = cos + (lmax - lmin) * 1024 / lmax - 2 * rows;
                if (cos > 614 || score >= best) {
                    continue;
                }
                // y points down, so TL, TR, BL go clockwise
                uint32_t sw = cross(e1, e2) < 0;
                // In a square turned by a, a row or column is 7 modules / max(|cos a|, |sin a|)
                // long.
                struct lineqr_pt e = sw ? e2 : e1;
                int32_t big = iabs(e.x) > iabs(e.y) ? iabs(e.x) : iabs(e.y);
                int32_t m = (f[0]->size + f[1]->size + f[2]->size) / 21;
                m = ratio((int64_t)m * big, sw ? l2 : l1, 0);
                int32_t nm = m ? ((l1 + l2) / 2 + m / 2) / m + 7 : 0;
                if (nm < 17 || nm > LINEQR_N_MAX + 8) {
                    continue;
                }
                best = score;
                found = 1;
                q->nm = nm;
                for (int t = 0; t < 3; t++) {
                    int s = t == 0 ? 0 : (t == 1) != sw ? 1 : 2;
                    q->tri[t] = f[s]->p;
                    q->tri_size[t] = f[s]->size;
                    q->tri_ey[t] = f[s]->ey;
                }
            }
        }
    }
    return found;
}

// Checks for 1:1:3:1:1. Each run may be off by half a module, like in ZXing.
static uint32_t finder_ratio(const uint32_t *r)
{
    uint32_t total = r[0] + r[1] + r[2] + r[3] + r[4];
    if (total < 7 || !r[0] || !r[1] || !r[3] || !r[4]) {
        return 0;
    }
    if (2 * absdiff(7 * r[0], total) < total && 2 * absdiff(7 * r[1], total) < total &&
        2 * absdiff(7 * r[2], 3 * total) < 3 * total && 2 * absdiff(7 * r[3], total) < total &&
        2 * absdiff(7 * r[4], total) < total) {
        return 1;
    }
    // A bright screen bleeds into the dark runs, so they get thinner and the light runs get wider.
    // But the distance between two edges of the same kind stays the same, so we check that instead.
    return 7 * r[0] <= total && 7 * r[4] <= total && 7 * r[2] <= 3 * total && 28 * r[0] >= total &&
           28 * r[4] >= total && 7 * r[2] >= 2 * total &&
           2 * absdiff(7 * (r[0] + r[1]), 2 * total) < total &&
           2 * absdiff(7 * (r[1] + r[2]), 4 * total) < total &&
           2 * absdiff(7 * (r[2] + r[3]), 4 * total) < total &&
           2 * absdiff(7 * (r[3] + r[4]), 2 * total) < total;
}

static void cand_add(struct lineqr *q, uint32_t x2, uint32_t y, uint32_t size)
{
    struct lineqr_cand *free = 0;
    for (uint32_t i = 0; i < LINEQR_CANDS; i++) {
        struct lineqr_cand *c = &q->cand[i];
        if (!c->n) {
            free = free ? free : c;
            continue;
        }
        if (y <= c->y_last + 2u && 7u * absdiff(x2 * c->n, c->x2_sum) <= 2u * size * c->n) {
            c->x2_sum += x2;
            c->size_sum += size;
            c->y_last = (uint16_t)y;
            c->n++;
            return;
        }
    }
    if (free) {
        free->x2_sum = x2;
        free->size_sum = size;
        free->y_first = (uint16_t)y;
        free->y_last = (uint16_t)y;
        free->n = 1;
        free->early = 0;
    }
}

// Handles a finder of this frame.
// If early is set, we only know its rows and haven't checked its column yet.
// A probe frame uses only checked finders, they come early enough.
// It notes how far each finder has moved since the last frame.
static void finder_event(struct lineqr *q, const struct lineqr_finder *f, uint32_t early)
{
    if (q->mode == LINEQR_TRACK) {
        track_finder(q, f, early);
    } else if (q->mode == LINEQR_PROBE && !early) {
        for (uint32_t j = 0; j < 3; j++) {
            struct lineqr_pt d = {f->p.x - q->tri[j].x, f->p.y - q->tri[j].y};
            struct lineqr_pt off = {d.x - q->shift.x, d.y - q->shift.y};
            if (!q->tri_seen[j] && length_fast(off) < GATE * q->m / (q->anchor ? 2 : 1)) {
                q->tri_seen[j] = 1;
                q->tri_sh[j] = d;
                if (!q->anchor) {
                    q->shift = d;
                    q->anchor = 2;
                }
                break;
            }
        }
    }
    if (early) {
        return;
    }
    for (uint32_t i = 0; i < q->nfind; i++) {
        struct lineqr_pt d = {q->find[i].p.x - f->p.x, q->find[i].p.y - f->p.y};
        if (2 * length_fast(d) < q->find[i].size) {
            return; // we already have this one
        }
    }
    q->st.finders += q->mode != LINEQR_TRACK;
    if (q->nfind < LINEQR_FINDERS) {
        q->find[q->nfind++] = *f;
        return;
    }
    // the list is full: drop the one with the fewest rows, it is most likely false
    struct lineqr_finder *low = (struct lineqr_finder *)f;
    for (uint32_t i = 0; i < LINEQR_FINDERS; i++) {
        if (q->find[i].rows < low->rows) {
            low = &q->find[i];
        }
    }
    if (low != f) {
        *low = *f;
    }
}

// Counts the dark (or light) pixels from (x, y) in steps of (dx, dy), up to max.
static uint32_t line_run(const struct lineqr *q, int32_t x, int32_t y, int32_t dx, int32_t dy,
                         int dark, uint32_t max)
{
    uint32_t n = 0;
    while (n < max && ring_px(q, x, y) == dark) {
        n++;
        x += dx;
        y += dy;
    }
    return n;
}

// A finder pattern turned by 45 degrees has only a few 1:1:3:1:1 rows, like a false one.
// But both of its diagonals are 1:1:3:1:1.
static uint32_t cand_diag(const struct lineqr *q, const struct lineqr_finder *f)
{
    int32_t x = f->p.x >> 8;
    int32_t y = f->p.y >> 8;
    uint32_t max = (uint32_t)(f->size >> 8);

    for (int32_t dx = -1; dx <= 1; dx += 2) {
        uint32_t r[5];
        uint32_t down = line_run(q, x + dx, y + 1, dx, 1, 1, max);
        int32_t n = 1 + (int32_t)down;
        r[3] = line_run(q, x + dx * n, y + n, dx, 1, 0, max);
        n += (int32_t)r[3];
        r[4] = line_run(q, x + dx * n, y + n, dx, 1, 1, max);
        uint32_t up = line_run(q, x, y, -dx, -1, 1, max);
        n = (int32_t)up;
        r[1] = line_run(q, x - dx * n, y - n, -dx, -1, 0, max);
        n += (int32_t)r[1];
        r[0] = line_run(q, x - dx * n, y - n, -dx, -1, 1, max);
        r[2] = up + down;
        if (!finder_ratio(r)) {
            return 0;
        }
    }
    return 1;
}

// Checks the column through the center of a candidate.
// A turned finder pattern has fewer and wider rows, but its column is still 1:1:3:1:1.
// Returns 1 for a finder and sets its center and size, 0 for no finder,
// and -1 if the bottom of the column hasn't arrived yet.
static int cand_cross(const struct lineqr *q, const struct lineqr_cand *c, struct lineqr_finder *f)
{
    int32_t x = (int32_t)(c->x2_sum / c->n / 2);
    int32_t y = (c->y_first + c->y_last) / 2;
    uint32_t rsize = c->size_sum / c->n;
    uint32_t max = 2 * rsize;
    uint32_t r[5];

    if (ring_px(q, x, y) != 1) {
        return 0;
    }
    uint32_t down = line_run(q, x, y + 1, 0, 1, 1, max);
    r[3] = line_run(q, x, y + 1 + (int32_t)down, 0, 1, 0, max);
    r[4] = line_run(q, x, y + 1 + (int32_t)(down + r[3]), 0, 1, 1, max);
    if (y + 1 + (int32_t)(down + r[3] + r[4]) > q->top) {
        return -1;
    }
    uint32_t up = line_run(q, x, y, 0, -1, 1, max);
    r[1] = line_run(q, x, y - (int32_t)up, 0, -1, 0, max);
    r[0] = line_run(q, x, y - (int32_t)(up + r[1]), 0, -1, 1, max);
    r[2] = up + down;
    uint32_t size = r[0] + r[1] + r[2] + r[3] + r[4];
    // In a square, the row and the column have the same length, no matter how it is turned.
    // If the code is tilted they differ, but by less than half.
    if (!finder_ratio(r) || 20 * absdiff(size, rsize) > 9 * (size > rsize ? size : rsize)) {
        return 0;
    }
    f->p.x = (int32_t)(c->x2_sum * (FX / 2) / c->n);
    f->p.y = (2 * y - (int32_t)up + (int32_t)down + 2) * (FX / 2);
    f->size = (int32_t)((rsize + size) * (FX / 2));
    return 1;
}

// Handles the candidates that have no more rows.
// One with enough rows for its size is reported right away as an early finder.
// The middle of its rows is the center.
// We check its column as soon as that is in the ring.
// One with few rows must also pass the check of the diagonals.
static void cand_done(struct lineqr *q, uint32_t y)
{
    for (uint32_t i = 0; i < LINEQR_CANDS; i++) {
        struct lineqr_cand *c = &q->cand[i];
        if (!c->n || c->y_last + 2u >= y) {
            continue;
        }
        // false ones have few rows, under 0.11 per pixel of size
        uint32_t many = 9u * c->n * c->n > c->size_sum;
        if (many || c->n >= 2) {
            struct lineqr_finder f = {
                {(int32_t)(c->x2_sum * (FX / 2) / c->n), (c->y_first + c->y_last + 1) * (FX / 2)},
                (int32_t)(c->size_sum * FX / c->n),
                (c->n * c->n << 10) / c->size_sum,
                0};
            if (many && !c->early) {
                c->early = 1;
                finder_event(q, &f, 1);
            }
            int32_t rows_y = f.p.y;
            int r = cand_cross(q, c, &f);
            if (r < 0 && y <= (c->y_first + c->y_last) / 2u + c->size_sum / c->n) {
                continue;
            }
            if (r > 0 && (many || cand_diag(q, &f))) {
                f.ey = rows_y - f.p.y;
                finder_event(q, &f, 0);
            } else if (r == 0 && 10u * c->n * c->n > 3u * c->size_sum) {
                // in a tilted code the column may fail, but with this many rows it is a finder
                finder_event(q, &f, 0);
            }
        }
        c->n = 0;
    }
}

// ---- the line ----

static void run_end(struct lineqr *q, uint32_t *r, uint32_t *nruns, uint32_t dark, uint32_t len,
                    uint32_t x_end, uint32_t y)
{
    r[0] = r[1];
    r[1] = r[2];
    r[2] = r[3];
    r[3] = r[4];
    r[4] = len;
    if (++*nruns >= 5 && dark && finder_ratio(r)) {
        cand_add(q, 2 * x_end - 2 * r[4] - 2 * r[3] - r[2], y, r[0] + r[1] + r[2] + r[3] + r[4]);
        q->bal_dark += r[0] + r[2] + r[4];
        q->bal_all += r[0] + r[1] + r[2] + r[3] + r[4];
    }
}

void lineqr_init(struct lineqr *q, uint32_t w)
{
    memset(q, 0, sizeof(*q));
    q->w = w < LINEQR_WIDTH_MAX ? w : LINEQR_WIDTH_MAX;
    q->dark = DARK_MIN;
}

// The rows of a finder pattern are 5/7 dark, that is 71%.
// A bright screen bleeds into the dark modules. The finder rows then have less dark,
// and a single dark module may read as light.
// So we adjust the dark level by the finder rows of the last frame, one step per frame.
static void dark_adjust(struct lineqr *q)
{
    if (q->bal_all >= 200) {
        if (100 * q->bal_dark < 67 * q->bal_all && q->dark < DARK_MAX) {
            q->dark++;
        } else if (100 * q->bal_dark > 73 * q->bal_all && q->dark > DARK_MIN) {
            q->dark--;
        }
    }
    q->bal_dark = 0;
    q->bal_all = 0;
}

void lineqr_start(struct lineqr *q)
{
    q->top = -1;
    q->nfind = 0;
    q->anchor = 0;
    q->delay = 0;
    memset(q->cand, 0, sizeof(q->cand));
    memset(&q->st, 0, sizeof(q->st));
    q->st.mode = q->mode;
    q->shift = (struct lineqr_pt){0, 0};
    dark_adjust(q);
    if (q->mode == LINEQR_TRACK) {
        track_start(q);
    } else if (q->mode == LINEQR_PROBE) {
        probe_start(q);
    }
}

// Runs the delayed work for line t, q->delay lines behind the camera.
static void behind(struct lineqr *q, int32_t t)
{
    if (q->mode == LINEQR_TRACK) {
        track_line(q, t, q->max);
    } else if (q->mode == LINEQR_PROBE) {
        probe_lines(q, t, PROBE_STEPS);
    }
}

// Splits line y into runs, from left to right.
// To be fast, we skip a whole byte if it has the color of the current run.
static void line_runs(struct lineqr *q, uint32_t y)
{
    const uint8_t *b = q->ring[y & (LINEQR_RING - 1)];
    uint32_t w = q->w;
    uint32_t r[5] = {0};
    uint32_t nruns = 0;
    uint32_t dark = b[0] >> 7;
    uint32_t run_x = 0;

    for (uint32_t x = 1; x < w; x++) {
        if (!(x & 7) && x + 8 <= w && b[x >> 3] == (dark ? 0xffu : 0u)) {
            x += 7;
            continue;
        }
        uint32_t d = (b[x >> 3] >> (7 - (x & 7))) & 1;
        if (d != dark) {
            run_end(q, r, &nruns, dark, x - run_x, x, y);
            dark = d;
            run_x = x;
        }
    }
    run_end(q, r, &nruns, dark, w - run_x, w, y);
}

// Call this when line y is in the ring. Looks for finder rows, then does the delayed work.
static void line_end(struct lineqr *q, uint32_t y)
{
    line_runs(q, y);
    cand_done(q, y);
    if ((int32_t)y >= q->delay) {
        behind(q, (int32_t)y - q->delay);
    }
}

// Returns where to write the bits of the next line. y gets its number.
static uint8_t *line_next(struct lineqr *q, uint32_t *y)
{
    *y = (uint32_t)++q->top;
    return q->ring[*y & (LINEQR_RING - 1)];
}

void lineqr_line(struct lineqr *q, const uint8_t *gray)
{
    uint32_t y;
    uint8_t *out = line_next(q, &y);

    lineqr_threshold(gray, 5, q->w, q->dark, out);
    line_end(q, y);
}

void lineqr_line_bits(struct lineqr *q, const uint8_t *bits)
{
    uint32_t y;
    uint8_t *out = line_next(q, &y);

    for (uint32_t i = 0; i < (q->w + 7) / 8; i++) {
        out[i] = bits[i];
    }
    line_end(q, y);
}

const struct lineqr_code *lineqr_finish(struct lineqr *q)
{
    const struct lineqr_code *code = NULL;
    int32_t g[2];

    // finish the delayed lines, then the modules that would be below the frame
    for (int32_t t = q->top - q->delay + 1; t <= q->top; t++) {
        if (t >= 0) {
            behind(q, t);
        }
    }
    if (q->mode == LINEQR_TRACK) {
        track_line(q, 0x7fffffff, 0xffffffff);
        code = track_finish(q) ? &q->code : NULL;
        if (q->mode == LINEQR_TRACK) {
            return code;
        }
    } else if (q->mode == LINEQR_PROBE) {
        probe_lines(q, q->top, 0xffffffff);
        // use the finders of this frame, or the moved ones of the last frame if we don't have all
        // three
        struct lineqr_pt old[3];
        for (uint32_t j = 0; j < 3; j++) {
            struct lineqr_pt sh = q->tri_seen[j] ? q->tri_sh[j] : q->shift;
            old[j] = (struct lineqr_pt){q->tri[j].x + sh.x, q->tri[j].y + sh.y};
        }
        int32_t old_ey[3] = {q->tri_ey[0], q->tri_ey[1], q->tri_ey[2]};
        int32_t pn = probe_finish(q, g);
        q->tri_ok = triple(q);
        if (pn) {
            track_setup(q, q->tri_ok ? q->tri : old, q->tri_ok ? q->tri_ey : old_ey, pn, g);
            return NULL;
        }
        q->mode = q->tri_ok ? LINEQR_PROBE : LINEQR_SEARCH;
        return NULL;
    }
    q->tri_ok = triple(q);
    q->mode = q->tri_ok ? LINEQR_PROBE : LINEQR_SEARCH;
    return code;
}
