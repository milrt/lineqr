// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Tests the reader with drawn codes. Usage: lineqr-test still|moving|decode|noise

#include "frame.h"
#include "lineqr_threshold.h"
#include "qrcodegen.h"
#include "render.h"

#include <stdio.h>
#include <string.h>

#define W FRAME_MAX

static uint8_t gray[W * W];
static struct frame frame;
static uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(LINEQR_VERSION_MAX)];
static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(LINEQR_VERSION_MAX)];
static int failed;

static void check(int ok, const char *what, int a, int b)
{
    if (!ok) {
        printf("FAILED: %s (%d, %d)\n", what, a, b);
        failed = 1;
    }
}

// Makes a random text that fills about half of a code of this version, and its code in qr.
static uint32_t code_make(uint32_t version, uint32_t *seed, char *text)
{
    static const char set[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    uint32_t n = 6 * version + 5;

    for (uint32_t i = 0; i < n; i++) {
        text[i] = set[render_random(seed) % 36];
    }
    text[n] = 0;
    qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_LOW, (int)version, (int)version,
                         qrcodegen_Mask_AUTO, false);
    return n;
}

static int frame_reads(const char *text, uint32_t n)
{
    return frame.len == (int32_t)n && !memcmp(frame.data, text, n);
}

static float spread(uint32_t *seed, float max)
{
    return max * ((float)(render_random(seed) >> 16) / 32768.0f - 1);
}

// In the last three turns, the corner without a finder pattern is on top.
// These read badly (see docs/design.md), so we count them separately and they may fail.
static const float turns[] = {0, 15, -30, 45, -60, 80, 90, 120, 150, 180, -150, -120};
#define TURNS 12
#define WEAK 9
static const float tilts[2][5][2] = {{{0, 0}, {10, 0}, {-10, 5}, {0, 12}, {12, -8}},
                                     {{0, 0}, {20, 0}, {-20, 10}, {0, 25}, {30, -15}}};

// Runs codes with some of the turns and all tilts.
// The reader uses the first two frames to find the code.
// Of the frames after that, at least `percent` must read.
// `speed` is about how many pixels the code moves per frame. If it moves, each frame has new data.
static void poses_run(uint32_t version, float ppm, int harsh, float speed, uint32_t from,
                      uint32_t to, int percent)
{
    uint32_t seed = version * 1000 + (uint32_t)(ppm * 10);
    uint32_t frames = speed > 0 ? 12 : 4;
    uint32_t cases = 0, never = 0, all = 0, good = 0;
    char text[200];

    for (uint32_t i = 5 * from; i < 5 * to; i++) {
        struct scene s = {.ppm = ppm, .turn = turns[i / 5], .noise = 4};
        s.pitch = tilts[harsh][i % 5][0];
        s.yaw = tilts[harsh][i % 5][1];
        s.x = spread(&seed, 10);
        s.y = spread(&seed, 10);
        struct scene moving = s;
        uint32_t n = code_make(version, &seed, text);
        uint32_t got = 0, k;

        frame_reset(&frame, W);
        for (k = 0; k < frames && render_fits(4 * version + 17, &moving, W, W); k++) {
            moving.seed = render_random(&seed);
            if (speed > 0) {
                n = code_make(version, &seed, text);
                moving.turn = s.turn + spread(&seed, 0.8f);
                moving.ppm = s.ppm * (1 + spread(&seed, 0.015f));
                moving.vx = spread(&seed, 1.7f * speed);
                moving.vy = spread(&seed, 1.7f * speed);
            }
            render(qr, &moving, gray, W, W);
            frame_run(&frame, gray, W);
            uint32_t ok = (uint32_t)frame_reads(text, n);
            got += ok;
            if (k >= 2) {
                all++;
                good += ok;
            }
            moving.x += moving.vx;
            moving.y += moving.vy;
        }
        cases += k == frames;
        never += k == frames && !got;
    }
    if (!cases) {
        return; // the code doesn't fit in the frame
    }
    printf("version %2u, %.0f px a module%s, speed %.0f%s: %u of %u frames, %u of %u poses never\n",
           (unsigned)version, (double)ppm, harsh ? ", harsh" : "", (double)speed,
           from ? ", weak turns" : "", (unsigned)good, (unsigned)all, (unsigned)never,
           (unsigned)cases);
    check(100 * good >= (uint32_t)percent * all, "too few frames read, percent", percent,
          (int)(100 * good / all));
}

static void poses(uint32_t version, float ppm, int harsh, float speed, int percent)
{
    if (version <= LINEQR_VERSION_MAX) {
        poses_run(version, ppm, harsh, speed, 0, WEAK, percent);
        poses_run(version, ppm, harsh, speed, WEAK, TURNS, 0);
    }
}

// The limits are a little below what the reader reaches today.
// 3 pixels per module is the hardest case.
static void test_still(void)
{
    static const uint8_t versions[] = {1, 2, 4, 5, 7, 11, 20};
    uint32_t most = LINEQR_RING / 12 > 3 ? LINEQR_RING / 12 : 3;

    for (uint32_t i = 0; i < sizeof(versions); i++) {
        for (uint32_t ppm = 3; ppm <= 5 && ppm <= most; ppm++) {
            poses(versions[i], (float)ppm, 0, 0, ppm == 3 ? 65 : 85);
        }
        if (most > 5) {
            poses(versions[i], (float)most, 0, 0, 85);
        }
    }
}

static void test_moving(void)
{
    poses(4, 3, 0, 3, 75);
    if (LINEQR_RING >= 64) {
        poses(4, 4, 1, 3, 90);
        poses(11, 4, 0, 3, 90);
        poses(11, 4, 1, 3, 90);
    }
}

// Turns the code in qr into what lineqr_finish() would return for a turned code.
static void code_from_qr(struct lineqr_code *c, uint32_t turn)
{
    uint32_t n = (uint32_t)qrcodegen_getSize(qr);

    memset(c, 0, sizeof(*c));
    c->n = n;
    c->turn = turn;
    for (uint32_t y = 0; y < n; y++) {
        for (uint32_t x = 0; x < n; x++) {
            uint32_t col = turn == 0 ? x : turn == 1 ? n - 1 - y : turn == 2 ? n - 1 - x : y;
            uint32_t row = turn == 0 ? y : turn == 1 ? x : turn == 2 ? n - 1 - y : n - 1 - x;
            if (qrcodegen_getModule(qr, (int)x, (int)y)) {
                c->mat[row][col >> 3] |= (uint8_t)(0x80 >> (col & 7));
            }
        }
    }
}

static struct lineqr_scratch scratch;
static uint8_t out[DATA_MAX];

// Tests every version, EC level, mask and turn, first without errors
// and then with as many wrong modules as every version of that level can correct.
static void test_versions(void)
{
    static const int fixes[4] = {3, 5, 6, 8}; // L, M, Q, H
    uint32_t seed = 1;

    for (int v = 1; v <= LINEQR_VERSION_MAX; v++) {
        for (int e = 0; e < 4; e++) {
            for (int mask = 0; mask < 8; mask++) {
                uint8_t data[2000];
                uint8_t buf[2000];
                struct lineqr_code c;
                size_t n = 1;
                // find the most bytes that fit
                while (qrcodegen_calcSegmentBufferSize(qrcodegen_Mode_BYTE, n + 1) < sizeof(buf)) {
                    memset(buf, 0, n + 1);
                    if (!qrcodegen_encodeBinary(buf, n + 1, qr, (enum qrcodegen_Ecc)e, v, v,
                                                (enum qrcodegen_Mask)mask, false)) {
                        break;
                    }
                    n += n + 1 < 64 || v < 5 ? 1 : 8;
                }
                n -= n > 9 ? 8 : 0;
                for (size_t i = 0; i < n; i++) {
                    data[i] = (uint8_t)render_random(&seed);
                }
                memcpy(buf, data, n);
                check(qrcodegen_encodeBinary(buf, n, qr, (enum qrcodegen_Ecc)e, v, v,
                                             (enum qrcodegen_Mask)mask, false),
                      "encode", v, e);
                code_from_qr(&c, (uint32_t)mask & 3);
                int len = lineqr_decode(&c, out, sizeof(out), &scratch);
                check(len == (int)n && !memcmp(out, data, n), "version, EC level", v, e);
                check(lineqr_decode(&c, out, (uint32_t)n - 1, &scratch) == LINEQR_ERR_DATA,
                      "out too small", v, e);
                for (int i = 0; i < fixes[e]; i++) {
                    uint32_t x = render_random(&seed) % c.n;
                    c.mat[render_random(&seed) % c.n][x >> 3] ^= (uint8_t)(0x80 >> (x & 7));
                }
                len = lineqr_decode(&c, out, sizeof(out), &scratch);
                check(len == (int)n && !memcmp(out, data, n), "wrong modules", v, e);
            }
        }
    }
}

// Tests each kind of segment, alone and one after the other.
static void test_segments(void)
{
    static const char *const digits[] = {"1", "42", "007", "31415926"};
    static uint8_t bufs[4][64];
    struct lineqr_code c;

    for (uint32_t i = 0; i < 4; i++) {
        struct qrcodegen_Segment segs[] = {
            qrcodegen_makeNumeric(digits[i], bufs[0]),
            qrcodegen_makeEci(26, bufs[1]),
            qrcodegen_makeAlphanumeric(i & 1 ? "A$%*+-./: Z" : "HI", bufs[2]),
            qrcodegen_makeBytes((const uint8_t *)"\0x\xff", 3, bufs[3]),
        };
        char want[64];
        int n = snprintf(want, sizeof(want), "%s%s", digits[i], i & 1 ? "A$%*+-./: Z" : "HI");
        memcpy(want + n, "\0x\xff", 3);
        n += 3;
        for (int v = LINEQR_VERSION_MAX < 3 ? LINEQR_VERSION_MAX : 3; v <= LINEQR_VERSION_MAX;
             v += 7) {
            if (!qrcodegen_encodeSegmentsAdvanced(segs, 4, qrcodegen_Ecc_LOW, v, v,
                                                  qrcodegen_Mask_AUTO, false, tmp, qr)) {
                continue;
            }
            code_from_qr(&c, i);
            int len = lineqr_decode(&c, out, sizeof(out), &scratch);
            check(len == n && !memcmp(out, want, (size_t)n), "segments", v, (int)i);
        }
    }
    c.n = 20;
    check(lineqr_decode(&c, out, sizeof(out), &scratch) == LINEQR_ERR_SIZE, "size", 20, 0);
}

// Tests a segment that ends exactly at the end of the data, complete or cut short.
// With the bytes before it, it fills all 152 data bits of version 1-L, so there is no terminator.
static void test_cut(void)
{
    static uint8_t text[] = "0123456789abcdefg";
    static uint8_t bits[] = {0xc0, 0, 0}; // for ECI: a 3-byte designator
    static uint8_t eci[] = {26};
    static const struct {
        uint32_t before; // bytes before the segment
        struct qrcodegen_Segment seg;
        int want;
    } cuts[] = {
        {16, {qrcodegen_Mode_ECI, 0, eci, 8}, 16},
        {17, {qrcodegen_Mode_ECI, 0, NULL, 0}, LINEQR_ERR_DATA},
        {15, {qrcodegen_Mode_ECI, 0, bits, 16}, LINEQR_ERR_DATA},
        {13, {qrcodegen_Mode_NUMERIC, 9, bits, 22}, LINEQR_ERR_DATA},
        {13, {qrcodegen_Mode_ALPHANUMERIC, 9, bits, 23}, LINEQR_ERR_DATA},
        {13, {qrcodegen_Mode_BYTE, 4, bits, 24}, LINEQR_ERR_DATA},
    };
    static uint8_t buf[sizeof(text)];
    struct lineqr_code c;

    for (uint32_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        struct qrcodegen_Segment segs[] = {
            qrcodegen_makeBytes(text, cuts[i].before, buf),
            cuts[i].seg,
        };
        check(qrcodegen_encodeSegmentsAdvanced(segs, 2, qrcodegen_Ecc_LOW, 1, 1,
                                               qrcodegen_Mask_AUTO, false, tmp, qr),
              "cut, encode", (int)i, 0);
        code_from_qr(&c, 0);
        int len = lineqr_decode(&c, out, sizeof(out), &scratch);
        check(len == cuts[i].want, "cut segment", (int)i, len);
    }
}

// Decodes random matrices. Any result is fine, but no access out of bounds.
// Run it with the sanitizers to catch that.
static void test_garbage(void)
{
    uint32_t seed = 7;
    struct lineqr_code c;

    for (uint32_t i = 0; i < 3000; i++) {
        c.n = 21 + 4 * (render_random(&seed) % LINEQR_VERSION_MAX);
        c.turn = i & 3;
        for (uint32_t k = 0; k < sizeof(c.mat); k++) {
            c.mat[k / LINEQR_STRIDE][k % LINEQR_STRIDE] = (uint8_t)render_random(&seed);
        }
        check(lineqr_decode(&c, out, sizeof(out), &scratch) <= (int)sizeof(out), "garbage", 0, 0);
    }
}

static void noise_fill(uint32_t kind, uint32_t *seed)
{
    uint32_t step = 1 + render_random(seed) % 40;

    for (uint32_t i = 0; i < W * W; i++) {
        uint32_t x = i % W, y = i / W;
        switch (kind) {
        case 0:
            gray[i] = (uint8_t)render_random(seed);
            break;
        case 1: // blocks of noise
            gray[i] = ((x / step * 7919 + y / step * 104729) ^ (x / step * y / step)) & 4 ? 0 : 255;
            break;
        case 2: // nested squares, so the frame is full of finder patterns
            x %= 7 * step;
            y %= 7 * step;
            x = x / step < 4 ? x / step : 6 - x / step;
            y = y / step < 4 ? y / step : 6 - y / step;
            gray[i] = (x < y ? x : y) == 1 ? 255 : 0;
            break;
        default:
            gray[i] = (uint8_t)(kind * 37);
            break;
        }
    }
}

// Returns how many frames it takes to read the code in qr, or 0 if 12 are not enough.
// The code moves a little, like in a hand.
static uint32_t frames_to_read(struct scene s, const char *text, uint32_t n)
{
    for (uint32_t k = 1; k <= 12; k++) {
        s.seed = k;
        s.x += 0.37f;
        s.y -= 0.23f;
        render(qr, &s, gray, W, W);
        frame_run(&frame, gray, W);
        if (frame_reads(text, n)) {
            return k;
        }
    }
    return 0;
}

// Frames without a code and short frames must not confuse the reader for good.
// Every code that a new reader can read must still be readable after them.
static void test_noise(void)
{
    uint32_t seed = 3;
    uint32_t codes = 0;
    char text[200];

    for (uint32_t i = 0; i < 60; i++) {
        uint32_t version = 1 + i % (LINEQR_VERSION_MAX < 11 ? LINEQR_VERSION_MAX : 11);
        struct scene s = {.ppm = LINEQR_RING < 64 ? 3 : 4, .noise = 4};
        uint32_t n = code_make(version, &seed, text);

        s.turn = (float)(10 * (i % 18)) - 30;
        if (!render_fits(4 * version + 17, &s, W, W)) {
            continue;
        }
        frame_reset(&frame, W);
        uint32_t fresh = frames_to_read(s, text, n);
        for (uint32_t k = 0; k < 4; k++) {
            noise_fill((i + k) % 4, &seed);
            frame_run(&frame, gray, k % 3 ? W : 1 + i);
        }
        uint32_t after = frames_to_read(s, text, n);
        check(after || !fresh, "no code after noise, round, version", (int)i, (int)version);
        codes += fresh != 0;
    }
    printf("%u codes read again after noise\n", (unsigned)codes);
    check(codes >= 30 || W < 160, "too few codes", (int)codes, 0);
}

// lineqr_line() must give the same result as lineqr_threshold() with lineqr_line_bits().
static void test_bits(void)
{
    static struct lineqr a, b;
    static uint8_t bits[W / 8];
    int codes = 0;

    lineqr_init(&a, W);
    lineqr_init(&b, W);
    for (uint32_t k = 0; k < 6; k++) {
        render_example(k, gray, W, W);
        lineqr_start(&a);
        lineqr_start(&b);
        for (uint32_t y = 0; y < W; y++) {
            lineqr_line(&a, &gray[y * W]);
            lineqr_threshold(&gray[y * W], 5, W, b.dark, bits);
            lineqr_line_bits(&b, bits);
        }
        const struct lineqr_code *code = lineqr_finish(&a);
        check((code != NULL) == (lineqr_finish(&b) != NULL), "bits, frame", (int)k, 0);
        check(!memcmp(&a.code, &b.code, sizeof(a.code)), "bits, code, frame", (int)k, 0);
        codes += code != NULL;
    }
    // in a very narrow frame, the modules of the example are too small to read
    check(codes >= 2 || W < 160, "the example has no code", codes, 0);
}

int main(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : "";

    printf("width %d, ring %d, version %d: %u + %u bytes\n", LINEQR_WIDTH_MAX, LINEQR_RING,
           LINEQR_VERSION_MAX, (unsigned)sizeof(struct lineqr),
           (unsigned)sizeof(struct lineqr_scratch));
    if (!strcmp(name, "still")) {
        test_still();
    } else if (!strcmp(name, "moving")) {
        test_moving();
    } else if (!strcmp(name, "decode")) {
        test_versions();
        test_segments();
        test_cut();
        test_garbage();
    } else if (!strcmp(name, "noise")) {
        test_noise();
        test_bits();
    } else {
        printf("usage: test still|moving|decode|noise\n");
        return 2;
    }
    printf("%s\n", failed ? "failed" : "ok");
    return failed;
}
