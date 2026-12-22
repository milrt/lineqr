// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Decodes the modules of a code: format, unmasking, codewords, Reed-Solomon, segments.
// The layout and the tables come from ISO/IEC 18004.

#include "lineqr.h"

struct block {
    uint8_t count; // small blocks. Large blocks have one more codeword, a data codeword.
    uint8_t total; // codewords in a small block
    uint8_t data;  // data codewords in a small block
};

struct version {
    uint16_t total;      // codewords
    uint8_t align[4];    // alignment pattern rows and columns, 0 ends the list
    struct block ecc[4]; // indexed by the 2 EC bits of the format: M, L, H, Q
};

static const struct version versions[] = {
    {26, {0, 0, 0, 0}, {{1, 26, 16}, {1, 26, 19}, {1, 26, 9}, {1, 26, 13}}},
    {44, {6, 18, 0, 0}, {{1, 44, 28}, {1, 44, 34}, {1, 44, 16}, {1, 44, 22}}},
    {70, {6, 22, 0, 0}, {{1, 70, 44}, {1, 70, 55}, {2, 35, 13}, {2, 35, 17}}},
    {100, {6, 26, 0, 0}, {{2, 50, 32}, {1, 100, 80}, {4, 25, 9}, {2, 50, 24}}},
    {134, {6, 30, 0, 0}, {{2, 67, 43}, {1, 134, 108}, {2, 33, 11}, {2, 33, 15}}},
    {172, {6, 34, 0, 0}, {{4, 43, 27}, {2, 86, 68}, {4, 43, 15}, {4, 43, 19}}},
    {196, {6, 22, 38, 0}, {{4, 49, 31}, {2, 98, 78}, {4, 39, 13}, {2, 32, 14}}},
    {242, {6, 24, 42, 0}, {{2, 60, 38}, {2, 121, 97}, {4, 40, 14}, {4, 40, 18}}},
    {292, {6, 26, 46, 0}, {{3, 58, 36}, {2, 146, 116}, {4, 36, 12}, {4, 36, 16}}},
    {346, {6, 28, 50, 0}, {{4, 69, 43}, {2, 86, 68}, {6, 43, 15}, {6, 43, 19}}},
    {404, {6, 30, 54, 0}, {{1, 80, 50}, {4, 101, 81}, {3, 36, 12}, {4, 50, 22}}},
    {466, {6, 32, 58, 0}, {{6, 58, 36}, {2, 116, 92}, {7, 42, 14}, {4, 46, 20}}},
    {532, {6, 34, 62, 0}, {{8, 59, 37}, {4, 133, 107}, {12, 33, 11}, {8, 44, 20}}},
    {581, {6, 26, 46, 66}, {{4, 64, 40}, {3, 145, 115}, {11, 36, 12}, {11, 36, 16}}},
    {655, {6, 26, 48, 70}, {{5, 65, 41}, {5, 109, 87}, {11, 36, 12}, {5, 54, 24}}},
    {733, {6, 26, 50, 74}, {{7, 73, 45}, {5, 122, 98}, {3, 45, 15}, {15, 43, 19}}},
    {815, {6, 30, 54, 78}, {{10, 74, 46}, {1, 135, 107}, {2, 42, 14}, {1, 50, 22}}},
    {901, {6, 30, 56, 82}, {{9, 69, 43}, {5, 150, 120}, {2, 42, 14}, {17, 50, 22}}},
    {991, {6, 30, 58, 86}, {{3, 70, 44}, {3, 141, 113}, {9, 39, 13}, {17, 47, 21}}},
    {1085, {6, 34, 62, 90}, {{3, 67, 41}, {3, 135, 107}, {15, 43, 15}, {15, 54, 24}}},
};

// The module at column x and row y of the code.
static uint32_t module(const struct lineqr_code *in, uint32_t x, uint32_t y)
{
    uint32_t n = in->n;
    uint32_t c = x;
    uint32_t r = y;

    if (in->turn == 1) {
        c = n - 1 - y;
        r = x;
    } else if (in->turn == 2) {
        c = n - 1 - x;
        r = n - 1 - y;
    } else if (in->turn == 3) {
        c = y;
        r = n - 1 - x;
    }
    return (in->mat[r][c >> 3] >> (7 - (c & 7))) & 1;
}

static uint32_t popcount(uint32_t v)
{
    uint32_t n = 0;
    while (v) {
        n += v & 1;
        v >>= 1;
    }
    return n;
}

// The 15-bit BCH(15,5) codeword of 5 format bits.
static uint32_t format_code(uint32_t d)
{
    uint32_t v = d << 10;
    for (int i = 14; i >= 10; i--) {
        if (v & (1u << i)) {
            v ^= 0x537u << (i - 10);
        }
    }
    return (d << 10) | v;
}

// Reads one of the two copies of the format. Returns the 5 bits (EC level and mask), or -1.
static int format_read(const struct lineqr_code *in, int copy)
{
    static const uint8_t xs[15] = {8, 8, 8, 8, 8, 8, 8, 8, 7, 5, 4, 3, 2, 1, 0};
    static const uint8_t ys[15] = {0, 1, 2, 3, 4, 5, 7, 8, 8, 8, 8, 8, 8, 8, 8};
    uint32_t f = 0;

    if (copy) {
        for (uint32_t i = 0; i < 7; i++) {
            f = (f << 1) | module(in, 8, in->n - 1 - i);
        }
        for (uint32_t i = 0; i < 8; i++) {
            f = (f << 1) | module(in, in->n - 8 + i, 8);
        }
    } else {
        for (int i = 14; i >= 0; i--) {
            f = (f << 1) | module(in, xs[i], ys[i]);
        }
    }
    f ^= 0x5412;

    int best = -1;
    uint32_t best_d = 4; // the code corrects 3 bit errors
    for (uint32_t d = 0; d < 32; d++) {
        uint32_t dist = popcount(format_code(d) ^ f);
        if (dist < best_d) {
            best_d = dist;
            best = (int)d;
        }
    }
    return best;
}

static uint32_t near(uint32_t a, uint32_t b)
{
    return a + 2 >= b && b + 2 >= a;
}

// True for modules without data: finders, separators, format, timing, version and alignment.
// i is the row.
static uint32_t reserved(const struct version *v, uint32_t n, uint32_t i, uint32_t j)
{
    if ((i < 9 && j < 9) || (i + 8 >= n && j < 9) || (i < 9 && j + 8 >= n) || i == 6 || j == 6) {
        return 1;
    }
    if (n >= 45 && ((i < 6 && j + 11 >= n) || (i + 11 >= n && j < 6))) {
        return 1;
    }
    int ai = -1;
    int aj = -1;
    int last = -1;
    for (int a = 0; a < 4 && v->align[a]; a++) {
        if (near(v->align[a], i)) {
            ai = a;
        }
        if (near(v->align[a], j)) {
            aj = a;
        }
        last = a;
    }
    if (ai < 0 || aj < 0) {
        return 0;
    }
    // the three finder corners have no alignment pattern
    return (ai > 0 && ai < last) || (aj > 0 && aj < last) || (ai == last && aj == last);
}

static uint32_t mask_bit(uint32_t mask, uint32_t i, uint32_t j)
{
    switch (mask) {
    case 0:
        return (i + j) % 2 == 0;
    case 1:
        return i % 2 == 0;
    case 2:
        return j % 3 == 0;
    case 3:
        return (i + j) % 3 == 0;
    case 4:
        return (i / 2 + j / 3) % 2 == 0;
    case 5:
        return (i * j) % 2 + (i * j) % 3 == 0;
    case 6:
        return ((i * j) % 2 + (i * j) % 3) % 2 == 0;
    default:
        return ((i * j) % 3 + (i + j) % 2) % 2 == 0;
    }
}

// Reads the codewords in the order they are placed:
// two columns at a time, up and down, from the bottom right.
static uint32_t read_raw(const struct lineqr_code *in, const struct version *v, uint32_t mask,
                         uint8_t *raw)
{
    uint32_t n = in->n;
    uint32_t bits = 0;
    int x = (int)n - 1;
    int y = (int)n - 1;
    int dir = -1;

    for (uint32_t i = 0; i < v->total; i++) {
        raw[i] = 0;
    }
    while (x > 0) {
        if (x == 6) {
            x--;
        }
        for (int k = 0; k < 2; k++) {
            uint32_t j = (uint32_t)(x - k);
            if (!reserved(v, n, (uint32_t)y, j) && bits < v->total * 8u) {
                uint32_t b = module(in, j, (uint32_t)y) ^ mask_bit(mask, (uint32_t)y, j);
                raw[bits >> 3] |= (uint8_t)(b << (7 - (bits & 7)));
                bits++;
            }
        }
        y += dir;
        if (y < 0 || y >= (int)n) {
            dir = -dir;
            x -= 2;
            y += dir;
        }
    }
    return bits;
}

static void gf_init(struct lineqr_scratch *s)
{
    uint32_t x = 1;
    for (uint32_t i = 0; i < 255; i++) {
        s->exp[i] = (uint8_t)x;
        s->log[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100) {
            x ^= 0x11d;
        }
    }
}

// The generator to the power of i. i must be under 510.
static uint8_t gf_exp(const struct lineqr_scratch *s, uint32_t i)
{
    return s->exp[i < 255 ? i : i - 255];
}

static uint8_t gf_mul(const struct lineqr_scratch *s, uint8_t a, uint8_t b)
{
    return a && b ? gf_exp(s, (uint32_t)s->log[a] + s->log[b]) : 0;
}

static uint8_t gf_div(const struct lineqr_scratch *s, uint8_t a, uint8_t b)
{
    return a ? gf_exp(s, (uint32_t)s->log[a] + 255 - s->log[b]) : 0;
}

// Evaluates the polynomial a at x. a[0] is the constant term.
static uint8_t poly_eval(const struct lineqr_scratch *s, const uint8_t *a, uint32_t len, uint8_t x)
{
    uint8_t v = 0;
    for (uint32_t i = len; i-- > 0;) {
        v = gf_mul(s, v, x) ^ a[i];
    }
    return v;
}

static uint32_t syndromes(const struct lineqr_scratch *s, const uint8_t *b, uint32_t len,
                          uint32_t npar, uint8_t *syn)
{
    uint32_t bad = 0;
    for (uint32_t i = 0; i < npar; i++) {
        uint8_t a = s->exp[i];
        uint8_t v = 0;
        for (uint32_t j = 0; j < len; j++) {
            v = gf_mul(s, v, a) ^ b[j];
        }
        syn[i] = v;
        bad |= v;
    }
    return bad;
}

#define NPAR_MAX 30 // most EC codewords per block in any version

// Reed-Solomon over GF(256) with the roots a^0 .. a^(npar-1): Berlekamp-Massey, Chien, Forney.
static int rs_correct(const struct lineqr_scratch *s, uint8_t *b, uint32_t len, uint32_t npar)
{
    uint8_t syn[NPAR_MAX];
    uint8_t lam[NPAR_MAX + 1] = {1};
    uint8_t prev[NPAR_MAX + 1] = {1};
    uint8_t tmp[NPAR_MAX + 1];
    uint8_t om[NPAR_MAX];
    uint32_t l = 0;
    uint32_t shift = 1;
    uint8_t pd = 1;

    if (npar > NPAR_MAX) {
        return LINEQR_ERR_ECC;
    }
    if (!syndromes(s, b, len, npar, syn)) {
        return 0;
    }
    for (uint32_t i = 1; i <= npar; i++) {
        lam[i] = 0;
        prev[i] = 0;
    }
    for (uint32_t k = 0; k < npar; k++) {
        uint8_t d = syn[k];
        for (uint32_t i = 1; i <= l; i++) {
            d ^= gf_mul(s, lam[i], syn[k - i]);
        }
        if (!d) {
            shift++;
            continue;
        }
        uint8_t f = gf_div(s, d, pd);
        for (uint32_t i = 0; i <= npar; i++) {
            tmp[i] = lam[i];
        }
        for (uint32_t i = 0; i + shift <= npar; i++) {
            lam[i + shift] ^= gf_mul(s, f, prev[i]);
        }
        if (2 * l <= k) {
            l = k + 1 - l;
            for (uint32_t i = 0; i <= npar; i++) {
                prev[i] = tmp[i];
            }
            pd = d;
            shift = 1;
        } else {
            shift++;
        }
    }
    if (2 * l > npar) {
        return LINEQR_ERR_ECC;
    }
    for (uint32_t i = 0; i < npar; i++) {
        om[i] = 0;
        for (uint32_t k = 0; k <= i && k <= l; k++) {
            om[i] ^= gf_mul(s, syn[i - k], lam[k]);
        }
    }

    uint32_t found = 0;
    for (uint32_t j = 0; j < len; j++) {
        uint32_t p = len - 1 - j; // b[j] is the coefficient of x^p
        uint8_t xinv = s->exp[(255 - p) % 255];
        if (poly_eval(s, lam, l + 1, xinv)) {
            continue;
        }
        // the formal derivative only has the odd terms
        uint8_t dl = 0;
        for (uint32_t i = 1; i <= l; i += 2) {
            dl ^= gf_mul(s, lam[i], s->exp[(s->log[xinv] * (i - 1)) % 255]);
        }
        if (!dl) {
            return LINEQR_ERR_ECC;
        }
        // the first root is a^0, so the error value has the factor X
        uint8_t e = gf_mul(s, s->exp[p % 255], gf_div(s, poly_eval(s, om, npar, xinv), dl));
        b[j] ^= e;
        found++;
    }
    if (found != l || syndromes(s, b, len, npar, syn)) {
        return LINEQR_ERR_ECC;
    }
    return (int)found;
}

struct bits {
    const uint8_t *d;
    uint32_t len; // in bits
    uint32_t pos;
};

static uint32_t take(struct bits *b, uint32_t n)
{
    uint32_t v = 0;
    while (n--) {
        uint32_t bit = 0;
        if (b->pos < b->len) {
            bit = (b->d[b->pos >> 3] >> (7 - (b->pos & 7))) & 1;
        }
        b->pos++;
        v = (v << 1) | bit;
    }
    return v;
}

static int put(uint8_t *out, uint32_t max, uint32_t *len, uint32_t c)
{
    if (*len >= max) {
        return LINEQR_ERR_DATA;
    }
    out[(*len)++] = (uint8_t)c;
    return 0;
}

static int segments(struct bits *b, uint32_t version, uint8_t *out, uint32_t max)
{
    static const char alnum[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    uint32_t big = version >= 10;
    uint32_t len = 0;

    while (b->pos + 4 <= b->len) {
        uint32_t mode = take(b, 4);
        if (mode == 0) {
            break;
        }
        if (mode == 7) { // ECI: skip the designator, 1, 2 or 3 bytes
            uint32_t first = take(b, 8);
            if (first & 0x80) {
                take(b, (first & 0x40) ? 16 : 8);
            }
            continue;
        }
        if (mode == 1) {
            uint32_t count = take(b, big ? 12 : 10);
            for (; count >= 3; count -= 3) {
                uint32_t v = take(b, 10);
                if (v > 999 || put(out, max, &len, '0' + v / 100) ||
                    put(out, max, &len, '0' + v / 10 % 10) || put(out, max, &len, '0' + v % 10)) {
                    return LINEQR_ERR_DATA;
                }
            }
            if (count == 2) {
                uint32_t v = take(b, 7);
                if (v > 99 || put(out, max, &len, '0' + v / 10) ||
                    put(out, max, &len, '0' + v % 10)) {
                    return LINEQR_ERR_DATA;
                }
            } else if (count == 1) {
                uint32_t v = take(b, 4);
                if (v > 9 || put(out, max, &len, '0' + v)) {
                    return LINEQR_ERR_DATA;
                }
            }
        } else if (mode == 2) {
            uint32_t count = take(b, big ? 11 : 9);
            for (; count >= 2; count -= 2) {
                uint32_t v = take(b, 11);
                if (v >= 45 * 45 || put(out, max, &len, (uint8_t)alnum[v / 45]) ||
                    put(out, max, &len, (uint8_t)alnum[v % 45])) {
                    return LINEQR_ERR_DATA;
                }
            }
            if (count) {
                uint32_t v = take(b, 6);
                if (v >= 45 || put(out, max, &len, (uint8_t)alnum[v])) {
                    return LINEQR_ERR_DATA;
                }
            }
        } else if (mode == 4) {
            uint32_t count = take(b, big ? 16 : 8);
            while (count--) {
                if (put(out, max, &len, take(b, 8))) {
                    return LINEQR_ERR_DATA;
                }
            }
        } else {
            return LINEQR_ERR_DATA; // Kanji and structured append are not supported
        }
        if (b->pos > b->len) {
            return LINEQR_ERR_DATA;
        }
    }
    return (int)len;
}

int lineqr_decode(const struct lineqr_code *code, uint8_t *out, uint32_t max,
                  struct lineqr_scratch *s)
{
    uint32_t n = code->n;

    if (n < 21 || n > LINEQR_N_MAX || (n - 17) % 4) {
        return LINEQR_ERR_SIZE;
    }
    uint32_t version = (n - 17) / 4;
    const struct version *v = &versions[version - 1];

    int f = format_read(code, 0);
    if (f < 0) {
        f = format_read(code, 1);
    }
    if (f < 0) {
        return LINEQR_ERR_FORMAT;
    }
    const struct block *sb = &v->ecc[(uint32_t)f >> 3];

    if (read_raw(code, v, (uint32_t)f & 7, s->raw) < v->total * 8u) {
        return LINEQR_ERR_SIZE;
    }

    // The blocks are interleaved: first the data codewords of all blocks, then the EC codewords.
    gf_init(s);
    uint32_t large = (v->total - sb->count * sb->total) / (sb->total + 1u);
    uint32_t blocks = sb->count + large;
    uint32_t ecc_at = sb->data * blocks + large;
    uint32_t done = 0;
    for (uint32_t i = 0; i < blocks; i++) {
        uint32_t big = i >= sb->count;
        uint32_t total = sb->total + big;
        uint32_t data = sb->data + big;
        uint8_t *dst = s->data + done;
        for (uint32_t j = 0; j < data; j++) {
            // the extra data codewords of the large blocks come after all others
            dst[j] = s->raw[j < sb->data ? j * blocks + i : sb->data * blocks + (i - sb->count)];
        }
        for (uint32_t j = 0; j < total - data; j++) {
            dst[data + j] = s->raw[ecc_at + j * blocks + i];
        }
        if (rs_correct(s, dst, total, total - data) < 0) {
            return LINEQR_ERR_ECC;
        }
        done += data;
    }

    struct bits b = {s->data, done * 8, 0};
    return segments(&b, version, out, max);
}
