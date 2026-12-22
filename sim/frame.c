// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

#include "frame.h"

#include <string.h>

static struct lineqr q;
static struct lineqr_scratch scratch;

void frame_reset(struct frame *f, uint32_t w)
{
    memset(f, 0, sizeof(*f));
    lineqr_init(&q, w);
    q.debug = f->at;
}

// Copies the code of this frame, one byte per module.
static void modules_copy(struct frame *f, const struct lineqr_code *c)
{
    for (uint32_t y = 0; y < c->n; y++) {
        for (uint32_t x = 0; x < c->n; x++) {
            f->mods[y * c->n + x] = (c->mat[y][x >> 3] >> (7 - (x & 7))) & 1;
        }
    }
}

void frame_run(struct frame *f, const uint8_t *gray, uint32_t h)
{
    lineqr_start(&q);
    for (uint32_t y = 0; y < h; y++) {
        lineqr_line(&q, &gray[y * q.w]);
        memcpy(f->bits[y], q.ring[y & (LINEQR_RING - 1)], sizeof(f->bits[y]));
    }
    const struct lineqr_code *code = lineqr_finish(&q);

    f->n = 0;
    f->len = 0;
    if (code) {
        f->n = (int32_t)code->n;
        f->len = lineqr_decode(code, f->data, sizeof(f->data), &scratch);
        modules_copy(f, code);
    }
    f->mode = (int32_t)q.st.mode;
    f->next = (int32_t)q.mode;
    f->finders = (int32_t)q.st.finders;
    f->points = (int32_t)q.st.points;
    f->lost = (int32_t)q.st.lost;
    f->slips = (int32_t)q.st.slips;
    for (uint32_t i = 0; i < LINEQR_FINDERS; i++) {
        f->find[i][0] = i < q.nfind ? q.find[i].p.x : -1;
        f->find[i][1] = i < q.nfind ? q.find[i].p.y : -1;
    }
    for (uint32_t i = 0; i < 4; i++) {
        f->grid[i][0] = q.cp[i].x;
        f->grid[i][1] = q.cp[i].y;
    }
}
