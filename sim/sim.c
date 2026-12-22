// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// lineqr on the desktop. Reads codes from a webcam, a picture or a drawn example.
//
//   lineqr-sim             uses the first webcam
//   lineqr-sim -e          shows the example, without a camera
//   lineqr-sim code.bmp    reads a picture, BMP or PGM (P5)
//   lineqr-sim -p code.bmp runs 6 frames without a window and prints the results. Also with -e.
//
// The left half shows the frame, the right half the modules we read.
// Keys: q quits, b shows the 1-bit lines, p prints the status line.

#include "frame.h"
#include "render.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <string.h>

#define VIEW 480 // size of each half of the window
#define BAR 24

enum source { CAMERA, EXAMPLE, PICTURE };

static uint8_t gray[FRAME_MAX * FRAME_MAX];
static struct frame frame;
static SDL_Renderer *ren;

// Scales the square center of a picture to the frame. Each pixel is the average of its area.
static bool gray_from(SDL_Surface *any)
{
    SDL_Surface *s = SDL_ConvertSurface(any, SDL_PIXELFORMAT_XRGB8888);

    if (!s) {
        return false;
    }
    int side = s->w < s->h ? s->w : s->h;
    int left = (s->w - side) / 2;
    int top = (s->h - side) / 2;
    for (int y = 0; y < FRAME_MAX; y++) {
        int y0 = top + y * side / FRAME_MAX;
        int y1 = top + (y + 1) * side / FRAME_MAX;
        for (int x = 0; x < FRAME_MAX; x++) {
            int x0 = left + x * side / FRAME_MAX;
            int x1 = left + (x + 1) * side / FRAME_MAX;
            uint32_t sum = 0;
            uint32_t n = 0;
            for (int j = y0; j < y1 || j == y0; j++) {
                const uint32_t *row = (const uint32_t *)((const uint8_t *)s->pixels + j * s->pitch);
                for (int i = x0; i < x1 || i == x0; i++) {
                    uint32_t p = row[i];
                    sum += (77 * (p >> 16 & 255) + 150 * (p >> 8 & 255) + 29 * (p & 255)) >> 8;
                    n++;
                }
            }
            gray[y * FRAME_MAX + x] = (uint8_t)(sum / n);
        }
    }
    SDL_DestroySurface(s);
    return true;
}

// Loads a BMP, or a binary 8-bit PGM without comments.
static SDL_Surface *picture_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    int w, h, max;

    if (!f) {
        SDL_SetError("cannot open it");
        return NULL;
    }
    if (fscanf(f, "P5 %d %d %d", &w, &h, &max) != 3) {
        fclose(f);
        return SDL_LoadBMP(path);
    }
    fgetc(f);
    SDL_Surface *s = NULL;
    if (w > 0 && h > 0 && w <= 16384 && h <= 16384 && max == 255) {
        s = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_XRGB8888);
    }
    for (int y = 0; s && y < h; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + y * s->pitch);
        for (int x = 0; x < w; x++) {
            row[x] = ((uint32_t)fgetc(f) & 255) * 0x010101u;
        }
    }
    fclose(f);
    return s;
}

static void status(char *out, size_t max)
{
    static const char *const modes[] = {"search", "probe", "track"};
    int len = snprintf(out, max, "%-6s finders %d", modes[frame.mode], (int)frame.finders);

    if (frame.n) {
        len +=
            snprintf(out + len, max - (size_t)len, "  version %d  edges %d  lost %d  slips %d  ",
                     (int)(frame.n - 17) / 4, (int)frame.points, (int)frame.lost, (int)frame.slips);
        len += snprintf(out + len, max - (size_t)len, frame.len >= 0 ? "%d bytes" : "error %d",
                        (int)frame.len);
    }
    snprintf(out + len, max - (size_t)len, "  RAM %u + %u B", (unsigned)sizeof(struct lineqr),
             (unsigned)sizeof(struct lineqr_scratch));
}

// Prints a code only once, as long as it stays the same.
static void print_new(void)
{
    static uint8_t last[DATA_MAX];
    static int32_t last_len;

    if (frame.len <= 0 || (frame.len == last_len && !memcmp(last, frame.data, (size_t)last_len))) {
        return;
    }
    last_len = frame.len;
    memcpy(last, frame.data, (size_t)last_len);
    printf("QR: %.*s\n", (int)last_len, (const char *)last);
    fflush(stdout);
}

static void line(float x0, float y0, float x1, float y1)
{
    SDL_RenderLine(ren, x0, y0, x1, y1);
}

static void draw_overlay(void)
{
    const float k = (float)VIEW / FRAME_MAX;
    const float q8 = k / 256;
    int32_t n = frame.n;

    SDL_SetRenderDrawColor(ren, 255, 60, 60, 255);
    for (int i = 0; i < LINEQR_FINDERS && frame.find[i][0] >= 0; i++) {
        float x = (float)frame.find[i][0] * q8;
        float y = (float)frame.find[i][1] * q8;
        line(x - 5, y, x + 5, y);
        line(x, y - 5, x, y + 5);
    }
    if (frame.next == LINEQR_TRACK) { // the grid for the next frame
        SDL_SetRenderDrawColor(ren, 60, 130, 255, 255);
        for (int i = 0; i < 4; i++) {
            const int32_t *a = frame.grid[i];
            const int32_t *b = frame.grid[(i + 1) & 3];
            line((float)a[0] * q8, (float)a[1] * q8, (float)b[0] * q8, (float)b[1] * q8);
        }
    }
    for (int32_t i = 0; i < n * n; i++) { // where each module was read
        if (frame.len >= 0) {
            SDL_SetRenderDrawColor(ren, 0, 220, 90, 255);
        } else {
            SDL_SetRenderDrawColor(ren, 255, 160, 0, 255);
        }
        SDL_RenderPoint(ren, (float)frame.at[2 * i] * k, (float)frame.at[2 * i + 1] * k);
    }
}

static void draw_modules(void)
{
    int32_t n = frame.n;
    SDL_FRect r = {VIEW, 0, VIEW, VIEW};

    SDL_SetRenderDrawColor(ren, 64, 64, 64, 255);
    SDL_RenderFillRect(ren, &r);
    if (!n) {
        return;
    }
    float cell = (float)(VIEW / (n + 2));
    float edge = (VIEW - cell * (float)n) / 2;
    for (int32_t i = 0; i < n * n; i++) {
        uint8_t v = frame.mods[i] ? 0 : 255;
        r = (SDL_FRect){VIEW + edge + cell * (float)(i % n), edge + cell * (float)(i / n), cell,
                        cell};
        SDL_SetRenderDrawColor(ren, v, v, v, 255);
        SDL_RenderFillRect(ren, &r);
    }
}

static void draw(SDL_Texture *tex, bool bits)
{
    static uint32_t px[FRAME_MAX * FRAME_MAX];
    SDL_FRect left = {0, 0, VIEW, VIEW};
    char text[160];

    for (uint32_t i = 0; i < FRAME_MAX * FRAME_MAX; i++) {
        uint32_t x = i % FRAME_MAX;
        uint32_t v = gray[i];
        if (bits) {
            v = (frame.bits[i / FRAME_MAX][x >> 3] >> (7 - (x & 7))) & 1 ? 0 : 255;
        }
        px[i] = v * 0x010101u;
    }
    SDL_UpdateTexture(tex, NULL, px, FRAME_MAX * 4);
    SDL_SetRenderDrawColor(ren, 32, 32, 32, 255);
    SDL_RenderClear(ren);
    SDL_RenderTexture(ren, tex, NULL, &left);
    draw_overlay();
    draw_modules();
    status(text, sizeof(text));
    SDL_SetRenderDrawColor(ren, 230, 230, 230, 255);
    SDL_RenderDebugText(ren, 8, VIEW + 8, text);
    SDL_RenderPresent(ren);
}

static int fail(const char *what)
{
    fprintf(stderr, "%s: %s\n", what, SDL_GetError());
    return 1;
}

// Opens the first webcam. The system asks the user, and we get frames once they agree.
static SDL_Camera *camera_open(void)
{
    int count = 0;
    SDL_CameraID *ids = SDL_GetCameras(&count);
    SDL_Camera *cam = NULL;

    if (count > 0) {
        cam = SDL_OpenCamera(ids[0], NULL);
    } else {
        SDL_SetError("no webcam. Try -e for the example");
    }
    SDL_free(ids);
    return cam;
}

// Puts the next frame of the source into gray. Returns false if the camera has none yet.
static bool frame_next(enum source source, SDL_Camera *cam, uint32_t k)
{
    if (source == EXAMPLE) {
        render_example(k, gray, FRAME_MAX, FRAME_MAX);
    }
    if (source != CAMERA) {
        return true; // a picture never changes
    }
    SDL_Surface *s = SDL_AcquireCameraFrame(cam, NULL);
    bool ok = s && gray_from(s);
    if (s) {
        SDL_ReleaseCameraFrame(cam, s);
    }
    return ok;
}

int main(int argc, char **argv)
{
    enum source source = CAMERA;
    bool print = false;
    bool bits = false;
    SDL_Camera *cam = NULL;
    SDL_Window *win;
    char text[160];

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-e")) {
            source = EXAMPLE;
        } else if (!strcmp(argv[i], "-p")) {
            print = true;
        } else {
            SDL_Surface *s = picture_load(argv[i]);
            if (!s || !gray_from(s)) {
                return fail(argv[i]);
            }
            SDL_DestroySurface(s);
            source = PICTURE;
        }
    }
    frame_reset(&frame, FRAME_MAX);
    if (print && source != CAMERA) {
        for (uint32_t k = 0; k < 6; k++) {
            frame_next(source, NULL, k);
            frame_run(&frame, gray, FRAME_MAX);
            status(text, sizeof(text));
            printf("%s\n", text);
            print_new();
        }
        return 0;
    }
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_CAMERA)) {
        return fail("SDL");
    }
    if (!SDL_CreateWindowAndRenderer("lineqr (q quit, b 1-bit lines, p print)", 2 * VIEW,
                                     VIEW + BAR, 0, &win, &ren)) {
        return fail("window");
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING,
                                         FRAME_MAX, FRAME_MAX);
    if (!tex) {
        return fail("texture");
    }
    if (source == CAMERA && !(cam = camera_open())) {
        return fail("webcam");
    }
    for (uint32_t k = 0;; k++) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_CAMERA_DEVICE_DENIED) {
                fprintf(stderr, "webcam: no permission\n");
                SDL_Quit();
                return 1;
            }
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_Q)) {
                SDL_CloseCamera(cam);
                SDL_Quit();
                return 0;
            }
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_B) {
                bits = !bits;
            }
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_P) {
                status(text, sizeof(text));
                printf("%s\n", text);
                fflush(stdout);
            }
        }
        if (frame_next(source, cam, k)) {
            frame_run(&frame, gray, FRAME_MAX);
            print_new();
            draw(tex, bits);
        }
        SDL_Delay(source == CAMERA ? 2 : 30);
    }
}
