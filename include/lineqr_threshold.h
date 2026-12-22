// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Turns a line of gray pixels into a line of bits. lineqr_line() calls it for every line.
// It is static inline and doesn't need the rest of the library.
// So another core or an interrupt can run it next to the camera and pass on only the bits.

#pragma once

#include <stdint.h>

#define LINEQR_WHITE_SHIFT 10 // fraction bits of the white level
#define LINEQR_WHITE_DECAY 7  // the white level falls by 1/128 per pixel

// Turns w pixels into w bits. The first pixel goes to bit 7, and 1 means dark.
// We use 3 bits of gray per pixel, starting at bit `shift`: 5 for 8-bit gray. 7 is white.
// A pixel is dark if it is below dark/16 of the white level. Pass the dark field of struct lineqr.
// Nothing is kept from line to line.
static inline void lineqr_threshold(const uint8_t *px, uint32_t shift, uint32_t w, uint32_t dark,
                                    uint8_t *out)
{
    uint32_t top[8]; // for each gray level: 16 times the threshold if that level is white
    uint32_t x = 0;

    for (uint32_t v = 0; v < 8; v++) {
        top[v] = (v << LINEQR_WHITE_SHIFT) * dark;
    }
    uint32_t thr = top[7];

    // The white level jumps up to a lighter pixel at once and falls slowly. The threshold follows
    // it. We don't use the local mean: it is low inside a code, so the blurred edge of a thin dark
    // line would read as light. This loop runs for every pixel, so it has no multiply and writes
    // whole bytes.
    while (x < w) {
        uint32_t acc = 1; // this bit reaches 256 when the byte is full

        do {
            uint32_t v = ((uint32_t)px[x] >> shift) & 7u;

            thr = top[v] > thr ? top[v] : thr - (thr >> LINEQR_WHITE_DECAY);
            acc = (acc << 1) | ((v << (LINEQR_WHITE_SHIFT + 4)) < thr);
        } while (++x < w && acc < 256);
        while (acc < 256) {
            acc <<= 1;
        }
        *out++ = (uint8_t)acc;
    }
}
