// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// The wasm side of the demo page. app.js reads the results directly from memory.

#include "frame.h"
#include "render.h"

#include <emscripten/emscripten.h>
#include <stddef.h>

static struct frame frame;
static uint8_t gray[FRAME_MAX * FRAME_MAX];

// Same order as INFO in app.js.
static const uint32_t info[] = {
    LINEQR_WIDTH_MAX,
    LINEQR_RING,
    LINEQR_VERSION_MAX,
    sizeof(struct lineqr),
    sizeof(((struct lineqr *)0)->ring),
    sizeof(((struct lineqr *)0)->code),
    sizeof(struct lineqr_scratch),
    LINEQR_FINDERS,
    offsetof(struct frame, find),
    offsetof(struct frame, grid),
    offsetof(struct frame, data),
    offsetof(struct frame, mods),
    offsetof(struct frame, at),
    offsetof(struct frame, bits),
};

EMSCRIPTEN_KEEPALIVE const uint32_t *demo_info(void)
{
    return info;
}

EMSCRIPTEN_KEEPALIVE const struct frame *demo_frame(void)
{
    return &frame;
}

// Buffer for a square frame of 8-bit gray, for demo_run().
EMSCRIPTEN_KEEPALIVE uint8_t *demo_gray(void)
{
    return gray;
}

EMSCRIPTEN_KEEPALIVE void demo_reset(void)
{
    frame_reset(&frame, FRAME_MAX);
}

EMSCRIPTEN_KEEPALIVE void demo_example(uint32_t k)
{
    render_example(k, gray, FRAME_MAX, FRAME_MAX);
}

EMSCRIPTEN_KEEPALIVE void demo_run(void)
{
    frame_run(&frame, gray, FRAME_MAX);
}
