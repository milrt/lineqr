// SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
// SPDX-License-Identifier: MIT

// Fuzzes only the segment parser of lineqr_decode().
// Random modules never get that far, because Reed-Solomon refuses them.
// So we include the source file to call its static functions.
// Input: the version, the size of out in units of 4 bytes, then the data codewords.

#include "../src/decode.c"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *in, size_t size)
{
    if (size < 3 || size - 2 > LINEQR_CODEWORDS) {
        return 0;
    }
    uint32_t version = 1 + in[0] % LINEQR_VERSION_MAX;
    uint32_t max = 4u * in[1];
    size_t n = size - 2;
    // on the heap with the exact size, so ASan catches every overflow
    uint8_t *data = malloc(n);
    uint8_t *out = malloc(max ? max : 1);

    if (!data || !out) {
        abort();
    }
    memcpy(data, in + 2, n);
    struct bits b = {data, (uint32_t)n * 8, 0};
    int len = segments(&b, version, out, max);
    if (len < 0 ? len != LINEQR_ERR_DATA : (uint32_t)len > max || b.pos > b.len) {
        abort(); // the length is wrong, or it read past the end of the data
    }
    free(out);
    free(data);
    return 0;
}
