// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

#include "render.h"

#include "lineqr.h"
#include "qrcodegen.h"

#include <math.h>
#include <stdio.h>

#define DEG 0.0174532925f
#define QUIET 4
#define LIGHT 230.0f
#define DARK 30.0f

// Maps the code plane to the frame like a pinhole camera: a homogeneous 3 x 3 matrix.
struct view {
    float m[9];
};

uint32_t render_random(uint32_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

// Maps modules, counted from the center of the code, to pixels.
// The focal length is 1.2 times the width.
static struct view view_of(const struct scene *s, uint32_t w, uint32_t h)
{
    float ca = cosf(s->turn * DEG), sa = sinf(s->turn * DEG);
    float cp = cosf(s->pitch * DEG), sp = sinf(s->pitch * DEG);
    float cy = cosf(s->yaw * DEG), sy = sinf(s->yaw * DEG);
    float f = 1.2f * (float)w;
    float cx = (float)w / 2 + s->x;
    float cz = (float)h / 2 + s->y;
    struct view v;

    for (int i = 0; i < 2; i++) {
        // one module along x (i = 0) or y (i = 1): turn it in the plane, then pitch, then yaw
        float x = s->ppm * (i ? -sa : ca);
        float y = s->ppm * (i ? ca : sa);
        float z = y * sp;
        float rx = x * cy + z * sy;
        float ry = y * cp;
        float rz = z * cy - x * sy;
        v.m[i] = f * rx + cx * rz;
        v.m[3 + i] = f * ry + cz * rz;
        v.m[6 + i] = rz;
    }
    v.m[2] = cx * f;
    v.m[5] = cz * f;
    v.m[8] = f;
    return v;
}

// The inverse map, except for a constant factor.
static struct view view_inverse(const struct view *v)
{
    const float *a = v->m;
    return (struct view){
        {a[4] * a[8] - a[5] * a[7], a[2] * a[7] - a[1] * a[8], a[1] * a[5] - a[2] * a[4],
         a[5] * a[6] - a[3] * a[8], a[0] * a[8] - a[2] * a[6], a[2] * a[3] - a[0] * a[5],
         a[3] * a[7] - a[4] * a[6], a[1] * a[6] - a[0] * a[7], a[0] * a[4] - a[1] * a[3]}};
}

int render_fits(uint32_t n, const struct scene *s, uint32_t w, uint32_t h)
{
    struct view v = view_of(s, w, h);
    float half = (float)n / 2 + QUIET;

    for (int i = 0; i < 4; i++) {
        float u = i & 1 ? half : -half;
        float t = i & 2 ? half : -half;
        float z = v.m[6] * u + v.m[7] * t + v.m[8];
        float x = (v.m[0] * u + v.m[1] * t + v.m[2]) / z;
        float y = (v.m[3] * u + v.m[4] * t + v.m[5]) / z;
        if (x < 0 || y < 0 || x >= (float)w || y >= (float)h) {
            return 0;
        }
    }
    return 1;
}

// Roughly normal distribution with a standard deviation of 1.
static float noise(uint32_t *seed)
{
    uint32_t sum = 0;
    for (int i = 0; i < 4; i++) {
        sum += render_random(seed) >> 16;
    }
    return ((float)sum / 65536.0f - 2.0f) * 1.732f;
}

void render(const uint8_t *qr, const struct scene *s, uint8_t *gray, uint32_t w, uint32_t h)
{
    // Take 9 points per pixel. The weights blur a little, like a lens. They add up to 1024.
    static const float step[3] = {-0.6f, 0, 0.6f};
    static const uint32_t weight[3] = {7, 18, 7};
    struct view v = view_of(s, w, h);
    struct view inv = view_inverse(&v);
    float half = (float)qrcodegen_getSize(qr) / 2;
    uint32_t seed = s->seed * 2654435761u + 1;

    for (uint32_t y = 0; y < h; y++) {
        // the camera reads line by line while the code moves
        float mx = s->vx * (float)y / (float)h;
        float my = s->vy * (float)y / (float)h;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t dark = 0;
            for (int i = 0; i < 9; i++) {
                float px = (float)x + 0.5f + step[i % 3] - mx;
                float py = (float)y + 0.5f + step[i / 3] - my;
                float z = inv.m[6] * px + inv.m[7] * py + inv.m[8];
                float u = (inv.m[0] * px + inv.m[1] * py + inv.m[2]) / z + half;
                float t = (inv.m[3] * px + inv.m[4] * py + inv.m[5]) / z + half;
                if (u >= 0 && t >= 0 && u < 2 * half && t < 2 * half &&
                    qrcodegen_getModule(qr, (int)u, (int)t)) {
                    dark += weight[i % 3] * weight[i / 3];
                }
            }
            float g = LIGHT - (LIGHT - DARK) * (float)dark / 1024;
            g *= 0.75f + 0.35f * (float)x / (float)w; // the light comes from one side
            g += s->noise * noise(&seed);
            gray[y * w + x] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
        }
    }
}

void render_example(uint32_t k, uint8_t *gray, uint32_t w, uint32_t h)
{
    static uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    char text[80];
    float t = (float)k;
    int version = LINEQR_VERSION_MAX < 4 ? LINEQR_VERSION_MAX : 4;

    snprintf(text, sizeof(text),
             LINEQR_VERSION_MAX < 4 ? "part %u" : "lineqr example, part %u of 9",
             (unsigned)(k / 30 % 9 + 1));
    qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_LOW, version, version, qrcodegen_Mask_AUTO,
                         true);
    float side = (float)(qrcodegen_getSize(qr) + 2 * QUIET);
    float ppm = 0.62f * (float)w / side;
    float ring_ppm = (float)LINEQR_RING / 12;
    struct scene s = {
        .ppm = (ppm < ring_ppm ? ppm : ring_ppm) * (1 + 0.08f * sinf(t * 0.021f)),
        .turn = 14 * sinf(t * 0.013f),
        .pitch = 12 * sinf(t * 0.017f),
        .yaw = 12 * cosf(t * 0.011f),
        .x = 0.06f * (float)w * sinf(t * 0.019f),
        .y = 0.06f * (float)h * cosf(t * 0.023f),
        .noise = 4,
        .seed = k,
    };
    render(qr, &s, gray, w, h);
}
