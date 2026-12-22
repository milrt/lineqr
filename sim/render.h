// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Draws a QR code the way a camera sees it: turned, tilted, moving, a little blurred and noisy.
// Used by the tests, and by the sim and the demo if there is no camera.

#pragma once

#include <stdint.h>

struct scene {
    float ppm;   // pixels per module, seen straight from the front
    float turn;  // degrees, in the plane of the code
    float pitch; // degrees, tilted away from the camera
    float yaw;
    float x; // center of the code, in pixels from the center of the frame
    float y;
    float vx; // pixels that the code moves while the frame is read
    float vy;
    float noise;   // in gray levels, about one standard deviation
    uint32_t seed; // seed for the noise
};

// Returns the next random number. *s is the state and must not be 0.
uint32_t render_random(uint32_t *s);

// Draws the code qr (from qrcodegen) into a w x h frame of 8-bit gray.
void render(const uint8_t *qr, const struct scene *s, uint8_t *gray, uint32_t w, uint32_t h);

// Returns 1 if a code with n modules per side fits in the frame, with its quiet zone.
int render_fits(uint32_t n, const struct scene *s, uint32_t w, uint32_t h);

// Draws frame k of the example: a hand-held code with new data every few frames.
void render_example(uint32_t k, uint8_t *gray, uint32_t w, uint32_t h);
