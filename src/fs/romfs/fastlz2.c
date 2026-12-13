/*==============================================================================
File    fastlz2.c

Author  Daniel Zorychta

Brief   FastLZ level 2 decoder (in-place decoding of romfs blocks).

        Decoder of FastLZ 0.5.0 (https://github.com/ariya/FastLZ) rewritten
        for in-place decoding: bytes are copied one by one forward, so the
        input can be placed at the end of the output buffer.

        MIT License

        Copyright (C) 2005-2020 Ariya Hidayat <ariya.hidayat@gmail.com> (FastLZ)
        Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

        Permission is hereby granted, free of charge, to any person obtaining
        a copy of this software and associated documentation files (the
        "Software"), to deal in the Software without restriction, including
        without limitation the rights to use, copy, modify, merge, publish,
        distribute, sublicense, and/or sell copies of the Software, and to
        permit persons to whom the Software is furnished to do so, subject to
        the following conditions:

        The above copyright notice and this permission notice shall be included
        in all copies or substantial portions of the Software.

        THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
        OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
        FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
        THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
        OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
        ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
        OTHER DEALINGS IN THE SOFTWARE.

==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "fastlz2.h"
#include <iso646.h>

/*==============================================================================
  Local macros
==============================================================================*/
#define FLZ_MAX_L2_DISTANCE 8191

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  FastLZ level 2 decompression (decoder of FastLZ 0.5.0 by Ariya
 *         Hidayat, MIT License, https://github.com/ariya/FastLZ).
 *
 * Bytes are copied one by one forward, so the input can be placed at the end
 * of the output buffer (in-place decoding): the output never overwrites input
 * not read yet when the encoder (mkfpkg.py) checked the block. Reads and writes
 * never leave input and output buffers, also for corrupted data.
 *
 * @param  in           compressed data
 * @param  len          length of compressed data
 * @param  out          output buffer
 * @param  maxout       size of output buffer
 *
 * @return Number of decoded bytes, 0 on error.
 */
//==============================================================================
uint32_t fastlz2_decompress(const uint8_t *in, uint32_t len, uint8_t *out, uint32_t maxout)
{
        if ((len == 0) or ((in[0] >> 5) != 1)) {
                return 0; // not level 2
        }

        uint32_t ip = 1;
        uint32_t op = 0;
        uint32_t ctrl = in[0] & 31;

        for (;;) {
                if (ctrl >= 32) {
                        uint32_t n = (ctrl >> 5) - 1;
                        uint32_t distance = ((ctrl & 31) << 8) + 1;
                        uint8_t code;

                        if (n == (7 - 1)) {
                                do {
                                        if ((ip + 2) > len) {
                                                return 0;
                                        }

                                        code = in[ip++];
                                        n += code;
                                } while (code == 255);
                        }

                        if (ip >= len) {
                                return 0;
                        }

                        code = in[ip++];
                        distance += code;
                        n += 3;

                        /* match from 16-bit distance */
                        if ((code == 255) and (distance == ((31 << 8) + 1 + 255))) {
                                if ((ip + 2) >= len) {
                                        return 0;
                                }

                                distance = ((uint32_t)in[ip] << 8) + in[ip + 1] + FLZ_MAX_L2_DISTANCE + 1;
                                ip += 2;
                        }

                        if ((distance > op) or (n > (maxout - op))) {
                                return 0;
                        }

                        for (; n > 0; n--, op++) {
                                out[op] = out[op - distance];
                        }

                } else {
                        ctrl++;

                        if ((ctrl > (maxout - op)) or (ctrl > (len - ip))) {
                                return 0;
                        }

                        for (; ctrl > 0; ctrl--) {
                                out[op++] = in[ip++];
                        }
                }

                if (ip >= len) {
                        break;
                }

                ctrl = in[ip++];
        }

        return op;
}

/*==============================================================================
  End of file
==============================================================================*/
