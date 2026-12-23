// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Fuzzes the reader with frames of a moving code.
// With random pixels it would never leave the search mode.
// So the input is not the picture. It says where the code is and what is wrong with it.
// We draw the code with integers and directly as bits, which is much faster than render().

#include "lineqr.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define FRAMES 6

// The fuzz input. If it is too short, the rest is 0.
struct input {
    uint8_t width[2];
    uint8_t version;
    uint8_t seed; // seed for the data modules
    int8_t a;     // one pixel to the right is (a, b) / 256 modules
    int8_t b;
    int8_t skew[2]; // one pixel down is (-b, a) plus this
    struct {
        int8_t x; // the code moves by this many eighths of a module
        int8_t y;
        int8_t da; // da and db turn it and change its size
        int8_t db;
        int8_t tilt;    // changes the size from top to bottom
        uint8_t height; // in units of 4 lines, 0 for a square frame
        uint8_t line;   // from this line on, every 8th line is XORed with flip
        uint8_t flip;
    } frame[FRAMES];
};

static uint8_t modules[LINEQR_N_MAX][LINEQR_N_MAX];

static void finder(uint32_t x0, uint32_t y0)
{
    for (uint32_t y = 0; y < 8; y++) {
        for (uint32_t x = 0; x < 8; x++) {
            uint32_t dx = x < 3 ? 3 - x : x - 3;
            uint32_t dy = y < 3 ? 3 - y : y - 3;
            uint32_t d = dx > dy ? dx : dy;
            // the separator goes on the side facing the code
            uint32_t col = x0 ? x0 + 6 - x : x;
            uint32_t row = y0 ? y0 + 6 - y : y;
            modules[row][col] = d != 2 && d != 4;
        }
    }
}

// Draws the finder and timing patterns of a code, and random modules everywhere else.
static void code_draw(uint32_t n, uint32_t seed)
{
    for (uint32_t y = 0; y < n; y++) {
        for (uint32_t x = 0; x < n; x++) {
            seed = seed * 1664525u + 1013904223u;
            modules[y][x] = x == 6 || y == 6 ? !((x + y) & 1) : seed >> 31;
        }
    }
    finder(0, 0);
    finder(n - 7, 0);
    finder(0, n - 7);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static struct lineqr q;
    static struct lineqr_scratch scratch;
    static int16_t debug[2 * LINEQR_N_MAX * LINEQR_N_MAX];
    static uint8_t out[64];
    struct input in = {0};

    memcpy(&in, data, size < sizeof(in) ? size : sizeof(in));
    uint32_t w = LINEQR_WIDTH_MAX - (in.width[0] | (uint32_t)in.width[1] << 8) % LINEQR_WIDTH_MAX;
    uint32_t n = 21 + 4 * (in.version % LINEQR_VERSION_MAX);
    int32_t a = in.a;
    int32_t b = in.b;
    int32_t u0 = (int32_t)n * 128; // the module at the center of the frame, Q8
    int32_t v0 = u0;

    code_draw(n, in.seed);
    lineqr_init(&q, w);
    q.debug = debug;
    for (uint32_t k = 0; k < FRAMES; k++) {
        uint32_t h = in.frame[k].height ? 4u * in.frame[k].height : w;

        a += in.frame[k].da / 16;
        b += in.frame[k].db / 16;
        u0 += in.frame[k].x * 32;
        v0 += in.frame[k].y * 32;
        lineqr_start(&q);
        for (uint32_t y = 0; y < h; y++) {
            uint8_t bits[LINEQR_WIDTH_MAX / 8] = {0};
            int32_t down = (int32_t)y - (int32_t)w / 2;
            // tilt changes the size by up to 1/8 at the top and bottom of a square frame
            int32_t scale = 256 + in.frame[k].tilt * down / (int32_t)(2 * w);
            int32_t du = a * scale;
            int32_t dv = b * scale;
            int32_t u = u0 * 256 + down * (in.skew[0] / 4 - b) * 256 - (int32_t)w / 2 * du;
            int32_t v = v0 * 256 + down * (in.skew[1] / 4 + a) * 256 - (int32_t)w / 2 * dv;

            for (uint32_t x = 0; x < w; x++, u += du, v += dv) {
                uint32_t col = (uint32_t)(u >> 16); // left of the code this wraps to a large number
                uint32_t row = (uint32_t)(v >> 16);
                if (col < n && row < n && modules[row][col]) {
                    bits[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
                }
            }
            if (in.frame[k].flip && y >= in.frame[k].line && !(y & 7)) {
                for (uint32_t i = 0; i < sizeof(bits); i++) {
                    bits[i] ^= in.frame[k].flip;
                }
            }
            lineqr_line_bits(&q, bits);
        }
        const struct lineqr_code *code = lineqr_finish(&q);
        if (code && lineqr_decode(code, out, sizeof(out), &scratch) > (int)sizeof(out)) {
            abort();
        }
    }
    return 0;
}
