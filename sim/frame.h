// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Runs a gray frame through lineqr and collects everything a viewer wants to draw.
// Shared by the sim, the web demo and the tests. You don't need its buffers just to read codes.

#pragma once

#include "lineqr.h"

#define FRAME_MAX LINEQR_WIDTH_MAX // frames can be up to this wide and this high
#define DATA_MAX 2100              // more than version 20 can hold, even with digits only

struct frame {
    int32_t len;  // length of data, a LINEQR_ERR_*, or 0 if the frame has no code
    int32_t n;    // modules per side of the code in this frame, or 0
    int32_t mode; // LINEQR_SEARCH, LINEQR_PROBE or LINEQR_TRACK
    int32_t next; // the mode of the next frame
    int32_t finders;
    int32_t points;
    int32_t lost;
    int32_t slips;
    int32_t find[LINEQR_FINDERS][2]; // finder centers, Q8 pixels, -1 for none
    int32_t grid[4][2];              // grid corners for the next frame, Q8 pixels
    uint8_t data[DATA_MAX];
    uint8_t mods[LINEQR_N_MAX * LINEQR_N_MAX];     // one byte per module, 1 is dark
    int16_t at[2 * LINEQR_N_MAX * LINEQR_N_MAX];   // x and y where each module was read
    uint8_t bits[FRAME_MAX][LINEQR_WIDTH_MAX / 8]; // the 1-bit lines from the ring
};

// Starts over, for lines of w pixels. Call it before the first frame.
void frame_reset(struct frame *f, uint32_t w);

// Runs a frame of h lines, up to FRAME_MAX. Call it for every camera frame, in order.
void frame_run(struct frame *f, const uint8_t *gray, uint32_t h);
