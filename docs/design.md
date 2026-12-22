# How lineqr works

Most readers store the whole picture, find the code and then read its modules. A picture of 480 x
480 pixels takes 230 KB. lineqr only keeps the last 64 lines with 1 bit per pixel, which is 3.8 KB.

When the bottom of a code arrives, its top is long gone. So each module must be read while its line
passes, and for that we need to know where every module is before the code even starts. We know it
from the frame before.

## Three modes

Each frame is in one of three modes. `lineqr_finish()` picks the mode for the next frame.

**Search** looks for finder patterns. Each line is split into dark and light runs. Five runs of
about 1:1:3:1:1 are one row of a finder. Rows below each other form a candidate, and the column
through its center confirms it. At the end of the frame we look for three finders that belong to one
code: they form a right angle with two legs of about the same length.

**Probe** reads the two timing patterns between the finders. The code has moved a little since the
last frame, so we try 7 lines for each pattern. Counting the color changes on a line gives the
number of modules per side, and we use the size that most lines agree on. If the changes are not
evenly spread, the code is tilted, and we can calculate by how much.

**Track** reads the modules. It has a grid from the first line on: a projective map through the
centers of the three finders and the matching point in the fourth corner. The tracker works some
lines behind the camera, so that everything it needs is already in the ring.

- The first finder of the frame moves the grid to where the code is now. The second one turns and
  scales it.
- Two neighbor modules with different colors have an edge between them. The real position of that
  edge tells us how far the grid is off. For each axis, we fit a plane to the latest edges and
  use it to correct the position of the next modules.
- We read one pixel per module, at its center.

If the timing patterns of a frame look right, `lineqr_finish()` returns a `struct lineqr_code`. The
finders of a track frame set the grid for the next one. After two frames in a row without enough
finders, or three with bad timing patterns, the reader goes back to searching.

## Dark or light

A pixel is dark if it is below a part of the white level, between 12/16 and 14/16. The white level
jumps up to a lighter pixel at once and falls slowly along the line.

A bright screen bleeds into the dark modules. We notice that in the finder rows: they should be 5/7
dark. If they are lighter, we raise the limit, by at most one step per frame.

## Limited work per line

A camera doesn't wait. In an upright code, all modules of a row are on the same line. So the tracker
reads only a limited number of modules per line and continues on the next line. The probes have a
limit on their steps in the same way.

## Decoding

`lineqr_decode()` only needs the modules, not the picture or the reader. It reads the format bits,
removes the mask, collects the codewords, corrects errors with Reed-Solomon (Berlekamp-Massey,
Chien, Forney) and reads the data segments.

## Known weakness: codes that are upside down

The corner without a finder has nothing we can measure. We calculate its position from the other
three corners and the tilt, and the result is a little off.

In an upright code this corner comes last, and by then the edges have corrected the grid. If it
comes first, nothing has corrected the grid yet, and we may read the first rows one module off. The
tests count these turns separately ("weak turns"). Between a tenth and more than 80 percent of their
frames fail, depending on the size and the movement.

If your camera is mounted upside down, turn the picture in the sensor.

## Numbers

All math uses integers. Positions are pixels times 256 (Q8), and the grid keeps 1/w in Q28.
`ratio()` in `stream.c` divides with only the top 16 bits of the divisor. The fits were tuned
with its rounding, so a more exact division is not better.

`struct lineqr_stats` counts what happened in a frame. You can point `debug` to a buffer to get the
position where each module was read. The sim and the demo use both.
