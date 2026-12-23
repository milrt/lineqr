# lineqr

A QR code reader in C, designed for microcontrollers that don't have enough RAM to store a full camera image.
Instead of capturing and storing a picture, it processes the image one line at a time as it comes from the camera.
The default build handles 480-pixel-wide images and QR codes up to version 20, using about 9.4 KB of RAM.

**[Try it in your browser](https://milrt.github.io/lineqr/)** with your camera or a drawn example.

- Two C files, C11, no heap, no floating point. `memset` is the only library call.
- A plain library or a Zephyr module.
- The work per line is limited, so it can keep up with a camera.
- Reads animated codes: once it has found the code, every frame can give you new data.

## Use

```c
#include <lineqr.h>

static struct lineqr reader;           // use the same one for all frames
static struct lineqr_scratch scratch;  // work memory for lineqr_decode()

lineqr_init(&reader, width);
for (;;) {
    lineqr_start(&reader);
    for (uint32_t y = 0; y < height; y++) {
        lineqr_line(&reader, camera_next_line());  // width bytes, 255 is white
    }
    const struct lineqr_code *code = lineqr_finish(&reader);
    if (code) {
        int len = lineqr_decode(code, out, sizeof(out), &scratch);
        // out has len bytes, or len is a LINEQR_ERR_*
    }
}
```

See [examples/minimal.c](examples/minimal.c) for a complete program and
[include/lineqr.h](include/lineqr.h) for the rest of the API.

**It takes three frames** to read a code for the first time. To read a still picture, pass it in
three times.

You can run `lineqr_decode()` in another thread. Give it a copy of the `struct lineqr_code` (about
1.3 KB), because the next `lineqr_start()` may clear the original. Threads that decode at the same
time each need their own `struct lineqr_scratch` and output buffer.

If another core or an interrupt receives the lines, it can call `lineqr_threshold()` there and pass
on only the bits. Your main code then uses `lineqr_line_bits()` instead of `lineqr_line()`.

## Parameters and RAM

Three defines set the RAM size at build time.

| Define | Default | |
|---|---|---|
| `LINEQR_WIDTH_MAX` | 480 | maximum line width in pixels, a multiple of 8 up to 1016. If a line is wider, the rest is ignored. |
| `LINEQR_RING` | 64 | lines kept, a power of 2, at least 32. More lines allow bigger modules. |
| `LINEQR_VERSION_MAX` | 20 | the largest QR version, 1 to 20 |

| Build | Width | Ring | Version | `struct lineqr` | `struct lineqr_scratch` | Total |
|---|---|---|---|---|---|---|
| tiny | 240 | 64 | 5 | 3,688 | 779 | 4,467 bytes |
| default | 480 | 64 | 20 | 6,692 | 2,681 | 9,373 bytes |
| wide | 640 | 128 | 20 | 13,092 | 2,681 | 15,773 bytes |

These are `sizeof` values with 32-bit pointers. You also need some stack: less than 1 KB for any
call, measured with clang for a Cortex-M33. The code takes about 17 KB on a Cortex-M33, with
`stream.c` at -O2 and `decode.c` at -Os.

## Add it to a project

**CMake**

```cmake
add_subdirectory(lineqr)
target_compile_definitions(lineqr PUBLIC LINEQR_WIDTH_MAX=240)
target_link_libraries(app lineqr)
```

**Any other build:** compile `src/stream.c` and `src/decode.c` with `include/` on the include path.

**Zephyr:** add it to your `west.yml` and set `CONFIG_LINEQR=y`. The parameters are
`CONFIG_LINEQR_WIDTH_MAX`, `CONFIG_LINEQR_RING` and `CONFIG_LINEQR_VERSION_MAX`.

```yaml
- name: lineqr
  url: https://github.com/milrt/lineqr
  revision: main # better: pin a commit
```

```sh
west build -b native_sim/native/64 lineqr/samples/decode -t run
```

## Used in: sigu

lineqr was written for [sigu](https://github.com/milrt/sigu-firmware), a Bitcoin hardware wallet that is still in development.
It is built in as a Zephyr module and scans QR codes on an nRF54L15, a small chip with 256 KB of RAM and no camera interface.

The chip's second core stands in for the missing peripheral. The FLPR, a small RISC-V processor,
reads an OV5640 sensor straight from four GPIO pins: the pixel clock and the top 3 bits of each pixel.
It runs `lineqr_threshold()` on each line and passes the bits on through a ring in shared RAM.
A Zephyr thread on the Cortex-M33 takes them with `lineqr_line_bits()` and does the rest.

That is 480 x 480 pixels at about 8 frames a second. The FLPR's program is under 1 KB,
and with its ring of 256 lines it takes about 18 KB of RAM.
A full frame would take 230 KB of RAM, which would leave the wallet with very little room to do anything else.

## Limits

- Works best with 4 to 7 pixels per module. 3 pixels work less often, and with a ring of 32 lines
  that is the maximum.
- **Hold the code upright.** Many codes can't be read if the corner without a finder pattern is on
  top (turned by about 100 to 180 degrees counterclockwise).
  [docs/design.md](docs/design.md) explains why.
- Up to 1023 lines per frame, and one code at a time.
- QR versions 1 to 20 with numeric, alphanumeric and byte data. ECI markers are skipped.
- No Kanji, structured append, Micro QR, mirrored codes or inverted codes.
- The compiler must keep the sign when it shifts negative numbers right, like gcc and clang do.

## Sim, tests and demo

```sh
cmake -B build && cmake --build build
ctest --test-dir build -j4 --output-on-failure
```

If you have SDL3 (`brew install sdl3`), this also builds `build/lineqr-sim`. It shows your webcam
picture with the grid and the modules on it. Use `-e` for the drawn example, or pass a BMP or PGM
file.

There are two fuzz targets, one for the data segments of a code and one for the tracker. They need
clang with libFuzzer. The clang from Xcode doesn't have it, so on a Mac use `brew install llvm` and
its clang:

```sh
cmake -B build-fuzz -DLINEQR_FUZZ=ON -DCMAKE_C_COMPILER=clang
cmake --build build-fuzz
build-fuzz/fuzz-segments -max_total_time=60
build-fuzz/fuzz-tracker -max_total_time=60
```

The tracker target runs about three times faster with small parameters:
`-DCMAKE_C_FLAGS="-DLINEQR_WIDTH_MAX=240 -DLINEQR_VERSION_MAX=7"`.

To build the demo page, you need Emscripten:

```sh
emcmake cmake -B build-web && cmake --build build-web
python3 -m http.server -d build-web
```

## License

MIT, see [LICENSE](LICENSE). The tests, the sim and the demo draw their codes with
[QR-Code-generator](https://github.com/nayuki/QR-Code-generator) by Project Nayuki (MIT, in
`third_party/`). The library itself doesn't use it.
