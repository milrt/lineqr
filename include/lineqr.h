// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// lineqr: a QR code reader for cameras that do not fit in RAM.
//
// The frame comes in line by line and is never stored.
// It keeps only the last LINEQR_RING lines, with 1 bit per pixel. No heap.
//
//     static struct lineqr q;
//     static struct lineqr_scratch scratch;
//
//     lineqr_init(&q, width);
//     for (;;) {
//         lineqr_start(&q);
//         for (each line of the frame) {
//             lineqr_line(&q, gray);
//         }
//         const struct lineqr_code *code = lineqr_finish(&q);
//         int len = code ? lineqr_decode(code, out, sizeof(out), &scratch) : 0;
//     }
//
// Use the same struct lineqr for all frames.
// It needs two frames to find a code, and reads it in every frame from the third one on.
// See docs/design.md.

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// These parameters set the RAM size, so the library and your code must use the same values:
// define them for the whole build. In Zephyr they come from Kconfig.
#ifdef CONFIG_LINEQR
#define LINEQR_WIDTH_MAX CONFIG_LINEQR_WIDTH_MAX
#define LINEQR_RING CONFIG_LINEQR_RING
#define LINEQR_VERSION_MAX CONFIG_LINEQR_VERSION_MAX
#endif
#ifndef LINEQR_WIDTH_MAX
#define LINEQR_WIDTH_MAX 480 // maximum line width in pixels, a multiple of 8 up to 1016
#endif
#ifndef LINEQR_RING
#define LINEQR_RING 64 // lines kept, a power of 2, at least 32. More lines allow bigger modules.
#endif
#ifndef LINEQR_VERSION_MAX
#define LINEQR_VERSION_MAX 20 // the largest QR version, 1 to 20
#endif

// Calculated from the parameters.
#define LINEQR_N_MAX (4 * LINEQR_VERSION_MAX + 17) // modules per side
#define LINEQR_STRIDE ((LINEQR_N_MAX + 7) / 8)     // bytes per matrix row
// Codewords of the largest version: all modules except the fixed patterns, divided by 8.
#define LINEQR_ALIGN (LINEQR_VERSION_MAX / 7 + 2)
#define LINEQR_CODEWORDS                                                                           \
    (((16 * LINEQR_VERSION_MAX + 128) * LINEQR_VERSION_MAX + 64 -                                  \
      (LINEQR_VERSION_MAX >= 2 ? (25 * LINEQR_ALIGN - 10) * LINEQR_ALIGN - 55 : 0) -               \
      (LINEQR_VERSION_MAX >= 7 ? 36 : 0)) /                                                        \
     8)

// Errors of lineqr_decode().
#define LINEQR_ERR_SIZE -1   // not a QR code size, or over LINEQR_VERSION_MAX
#define LINEQR_ERR_FORMAT -2 // can't read the format bits
#define LINEQR_ERR_ECC -3    // too many wrong modules
#define LINEQR_ERR_DATA -4   // bad or unsupported segment, or out is too small

// Frame modes.
#define LINEQR_SEARCH 0 // looks for the three finder patterns
#define LINEQR_PROBE 1  // reads the timing patterns
#define LINEQR_TRACK 2  // reads the modules

#define LINEQR_CANDS 16
#define LINEQR_FINDERS 8
#define LINEQR_PROBES 7 // lines read for each timing pattern

// The modules of a code as seen in a frame. This is the input of lineqr_decode().
struct lineqr_code {
    uint32_t n;                               // modules per side
    uint32_t turn;                            // quarter turns from the code to mat
    uint8_t mat[LINEQR_N_MAX][LINEQR_STRIDE]; // a row of bits per module row, MSB first, 1 = dark
};

// Work memory for lineqr_decode(). Nothing is kept between calls,
// but calls that run at the same time each need their own.
struct lineqr_scratch {
    uint8_t exp[255];
    uint8_t log[256];
    uint8_t raw[LINEQR_CODEWORDS];
    uint8_t data[LINEQR_CODEWORDS];
};

// From here to struct lineqr: the parts of its state.
// Positions are in pixels times 256 (Q8). Pixel x covers [x, x + 1).

struct lineqr_pt {
    int32_t x;
    int32_t y;
};

// Collects the rows of one possible finder pattern.
struct lineqr_cand {
    uint32_t x2_sum; // centers, in half pixels
    uint32_t size_sum;
    uint16_t y_first;
    uint16_t y_last;
    uint16_t n;
    uint16_t early; // already reported from its rows alone
};

struct lineqr_finder {
    struct lineqr_pt p;
    int32_t size;  // mean of its row and column size, Q8
    uint32_t rows; // rows per pixel of size, Q10. Real ones have 0.2 to 0.45.
    int32_t ey;    // center y from the rows alone, minus p.y
};

// One line along a timing pattern, read as the frame comes in.
struct lineqr_probe {
    struct lineqr_pt at;   // next position to read, pixels in Q16. Starts at the upper end.
    struct lineqr_pt step; // one step along the line, Q16
    int32_t steps;
    int32_t i;      // the next step
    int32_t sum;    // sum of the steps with a color change
    uint16_t cnt;   // color changes
    uint16_t first; // steps of the first and the last color change
    uint16_t last;
    uint16_t gap[2]; // length of the last light and the last dark run
    uint8_t runs;    // number of dark runs
    uint8_t same;
    uint8_t cur;
    uint8_t rev;  // starts at the far finder, not at tri[0]
    uint8_t bad;  // left the frame or the ring
    uint8_t odd;  // runs much longer or shorter than the last one of that color
    uint8_t on;   // already moved to where the finder is in this frame
    uint8_t fine; // half-pixel steps
};

// How far the code is off the grid along one axis,
// as a plane over the modules, fitted to the latest measurements.
struct lineqr_fit {
    int32_t s[6]; // sums of w, wU, wV, wUU, wUV, wVV
    int32_t t[3]; // sums of wt, wUt, wVt
    int32_t c0;   // the plane: c0 + (cu U + cv V) / 1024, Q8 modules
    int32_t cu;
    int32_t cv;
};

// What happened in a frame, for a viewer or a log.
struct lineqr_stats {
    uint32_t mode;    // mode of this frame
    uint32_t finders; // finders found. In track mode, only those where the grid expects them.
    uint32_t points;  // measured edges
    uint32_t lost;    // modules outside the frame or no longer in the ring
    uint32_t back;    // how many lines back we had to read at most
    uint32_t slips;   // how often a finder was a module or more off the grid
    uint32_t timing;  // correct modules in the timing patterns, percent
};

// The reader state. Don't write to any field except debug.
struct lineqr {
    uint32_t w;
    int32_t top; // newest line in the ring
    uint8_t ring[LINEQR_RING][LINEQR_WIDTH_MAX / 8];

    struct lineqr_cand cand[LINEQR_CANDS];
    uint32_t nfind;
    struct lineqr_finder find[LINEQR_FINDERS];

    uint32_t dark;     // for lineqr_threshold(). lineqr_start() can change it.
    uint32_t bal_dark; // dark pixels and all pixels in the finder rows of this frame
    uint32_t bal_all;

    uint32_t mode;
    int32_t delay;          // the probes and the tracker work this many lines behind the camera
    uint32_t anchor;        // matched a finder in this frame: 1 early, 2 checked
    struct lineqr_pt shift; // how far this frame moved the grid or the probes

    // for a probe frame: the finders of the last frame, TL, TR, BL
    struct lineqr_pt tri[3];
    int32_t tri_size[3];
    int32_t tri_ey[3];
    struct lineqr_pt tri_sh[3]; // how far each one moved in this frame
    uint8_t tri_seen[3];
    uint32_t tri_ok;
    int32_t nm; // modules per side, estimated from the finder size

    // for a track frame
    struct lineqr_pt cp[4]; // the grid corners (3, 3), (n - 4, 3), (n - 4, n - 4), (3, n - 4)
    int32_t cp_ey[4];       // ey of the finder in that corner
    int32_t cp_size[4];     // and its size
    int32_t hx[3];          // the map from the grid to pixels, see grid_set()
    int32_t hy[3];
    int32_t hw[3];
    int32_t m; // module size in pixels, Q8
    struct lineqr_fit fit[2];
    uint32_t started;         // at least one module was read
    uint32_t miss;            // frames in a row without two finders
    uint32_t bad;             // frames in a row with bad timing patterns
    struct lineqr_pt fpos[4]; // the finders of this frame, by corner
    int32_t fey[4];
    int32_t fsize[4];
    uint8_t fseen[4];        // 1: found, 2: used in the fit
    struct lineqr_pt ncp[4]; // the corners where the tracker read them
    uint8_t ncp_ok[4];
    uint32_t col; // where to continue: a column for the tracker, a line for the probes
    uint32_t max; // maximum modules to read per line
    // a frame uses the probes or the tracker, never both
    union {
        struct lineqr_probe probe[2 * LINEQR_PROBES];
        struct {
            uint8_t rn[LINEQR_N_MAX]; // next row to read in each column
            int16_t yn[LINEQR_N_MAX]; // the line where it is due, in quarter lines
            int16_t lx[LINEQR_N_MAX]; // where we read the last module of each column, 1/32 pixel
            int16_t ly[LINEQR_N_MAX];
        };
    };
    struct lineqr_code code;

    struct lineqr_stats st;
    int16_t *debug; // NULL, or a buffer for 2 * n * n values: x and y where each module was read
};

// Call this once. `w` is the line width in pixels.
// If it is over LINEQR_WIDTH_MAX, only the first LINEQR_WIDTH_MAX pixels are read.
void lineqr_init(struct lineqr *q, uint32_t w);

// Call this before the first line of each frame.
void lineqr_start(struct lineqr *q);

// Takes the next line of the frame: w pixels of 8-bit gray, 255 is white.
// A frame can have up to 1023 lines. The work per line is limited, whatever the picture shows.
void lineqr_line(struct lineqr *q, const uint8_t *gray);

// Like lineqr_line(), for a line that lineqr_threshold() already turned into w bits.
void lineqr_line_bits(struct lineqr *q, const uint8_t *bits);

// Ends the frame. Returns the code we read, or NULL.
// It points into q and is valid until the next lineqr_start(). Copy it to decode it later.
const struct lineqr_code *lineqr_finish(struct lineqr *q);

// Writes the data of a code to `out`, up to `max` bytes.
// Returns the length, or a LINEQR_ERR_*. There is no NUL at the end.
int lineqr_decode(const struct lineqr_code *code, uint8_t *out, uint32_t max,
                  struct lineqr_scratch *s);

#ifdef __cplusplus
}
#endif
