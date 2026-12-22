// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// A minimal example of lineqr. It draws a code instead of using a camera.
// This is also the Zephyr sample, see samples/decode.

#include <lineqr.h>

#include <stdio.h>

#define WIDTH 160
#define HEIGHT 160
#define PX 4    // pixels per module
#define EDGE 30 // pixels left of the code and above it

static const char *const picture[] = {
    "####### ##    ### #######", "#     # #  # # #  #     #", "# ### # #  #   ## # ### #",
    "# ### # ###### ## # ### #", "# ### # #  # ###  # ### #", "#     #   ### ### #     #",
    "####### # # # # # #######", "        ###    #         ", " ## # ##   #      # #####",
    "   ##   ## # #  ###   ###", " ## # # # ##  #  # #  ###", "  # ##    ## ####   #    ",
    "##  ###  ## # # # #    ##", " # #   # ##  ## ###   ###", "#   # ## #    # # #   ###",
    " ###     ###### ## #   # ", "# # # ## # # # ######    ", "        # #### ##   # ## ",
    "####### # #  # ## # ## ##", "#     #  ###  # #   ## ##", "# ### # # # ##  #####   #",
    "# ### #   ## ##     ##   ", "# ### # # ####     ## # #", "#     # # ##   ## ###  # ",
    "#######  #   #### ###  ##",
};
#define N (sizeof(picture) / sizeof(picture[0]))

// A real program would get the next line from its camera here.
static void camera_line(uint32_t y, uint8_t *gray)
{
    for (uint32_t x = 0; x < WIDTH; x++) {
        uint32_t col = (x - EDGE) / PX; // left of the code this wraps to a large number
        uint32_t row = (y - EDGE) / PX;
        gray[x] = col < N && row < N && picture[row][col] == '#' ? 40 : 220;
    }
}

// A few KB, so keep it static and not on the stack.
static struct lineqr reader;
static struct lineqr_scratch scratch;

int main(void)
{
    uint8_t gray[WIDTH];
    uint8_t text[64];

    printf("lineqr uses %u + %u bytes\n", (unsigned)sizeof(reader), (unsigned)sizeof(scratch));
    lineqr_init(&reader, WIDTH);
    for (int frame = 1; frame <= 5; frame++) {
        lineqr_start(&reader);
        for (uint32_t y = 0; y < HEIGHT; y++) {
            camera_line(y, gray);
            lineqr_line(&reader, gray);
        }
        const struct lineqr_code *code = lineqr_finish(&reader);
        int len = code ? lineqr_decode(code, text, sizeof(text), &scratch) : 0;
        if (len > 0) {
            printf("frame %d: %.*s\n", frame, len, (const char *)text);
            return 0;
        }
        printf("frame %d: no code yet\n", frame);
    }
    return 1;
}
