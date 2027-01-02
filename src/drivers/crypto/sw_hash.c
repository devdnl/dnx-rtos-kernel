/*==============================================================================
File    sw_hash.c

Author  Daniel Zorychta

Brief   Hash functions SHA-1 and SHA-256 (FIPS 180-4), software
        implementation of the CRYPTO driver.

        Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

        This program is free software; you can redistribute it and/or modify
        it under the terms of the GNU General Public License version 2 as
        published by the Free Software Foundation.

        The dnx RTOS is distributed in the hope that it will be useful,
        but WITHOUT ANY WARRANTY; without even the implied warranty of
        MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
        GNU General Public License for more details.

        Programs using the kernel by system calls are not covered by the license,
        drivers and file systems of drvset partition: exception, see the license
        file: LICENSES/LicenseRef-dnx-RTOS.txt.

==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "crypto_int.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

/*==============================================================================
  Local object types
==============================================================================*/
/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/
static const u32_t SHA256_K[64] = {0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4,
        0xAB1C5ED5, 0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
        0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA, 0x983E5152,
        0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967, 0x27B70A85, 0x2E1B2138,
        0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85, 0xA2BFE8A1, 0xA81A664B, 0xC24B8B70,
        0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070, 0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5,
        0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3, 0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA,
        0xA4506CEB, 0xBEF9A3F7, 0xC67178F2};

static const u32_t SHA256_H0[8] = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB,
        0x5BE0CD19};

static const u32_t SHA1_H0[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function loads big-endian 32-bit word.
 *
 * @param  p            data
 *
 * @return Word.
 */
//==============================================================================
static inline u32_t load32(const u8_t *p)
{
        return (cast(u32_t, p[0]) << 24) | (cast(u32_t, p[1]) << 16) | (cast(u32_t, p[2]) << 8) | p[3];
}

//==============================================================================
/**
 * @brief  Function processes one block of SHA-256.
 *
 * @param  h            hash state
 * @param  blk          64-byte block
 */
//==============================================================================
static void sha256_block(u32_t *h, const u8_t *blk)
{
        u32_t w[16];
        u32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];

        for (int i = 0; i < 64; i++) {
                if (i < 16) {
                        w[i] = load32(&blk[4 * i]);
                } else {
                        u32_t w15 = w[(i - 15) & 15];
                        u32_t w2 = w[(i - 2) & 15];
                        u32_t s0 = ROR(w15, 7) ^ ROR(w15, 18) ^ (w15 >> 3);
                        u32_t s1 = ROR(w2, 17) ^ ROR(w2, 19) ^ (w2 >> 10);
                        w[i & 15] += s0 + w[(i - 7) & 15] + s1;
                }

                u32_t t1 = k + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + SHA256_K[i] + w[i & 15];
                u32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));

                k = g;
                g = f;
                f = e;
                e = d + t1;
                d = c;
                c = b;
                b = a;
                a = t1 + t2;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += k;
}

//==============================================================================
/**
 * @brief  Function processes one block of SHA-1.
 *
 * @param  h            hash state
 * @param  blk          64-byte block
 */
//==============================================================================
static void sha1_block(u32_t *h, const u8_t *blk)
{
        u32_t w[16];
        u32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];

        for (int i = 0; i < 80; i++) {
                if (i < 16) {
                        w[i] = load32(&blk[4 * i]);
                } else {
                        u32_t t = w[(i - 3) & 15] ^ w[(i - 8) & 15] ^ w[(i - 14) & 15] ^ w[i & 15];
                        w[i & 15] = ROL(t, 1);
                }

                u32_t f, k;
                if (i < 20) {
                        f = (b & c) | (~b & d);
                        k = 0x5A827999;
                } else if (i < 40) {
                        f = b ^ c ^ d;
                        k = 0x6ED9EBA1;
                } else if (i < 60) {
                        f = (b & c) | (b & d) | (c & d);
                        k = 0x8F1BBCDC;
                } else {
                        f = b ^ c ^ d;
                        k = 0xCA62C1D6;
                }

                u32_t t = ROL(a, 5) + f + e + k + w[i & 15];
                e = d;
                d = c;
                c = ROL(b, 30);
                b = a;
                a = t;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
}

//==============================================================================
/**
 * @brief  Function processes one block of hash.
 *
 * @param  alg          algorithm
 * @param  h            hash state
 * @param  blk          64-byte block
 */
//==============================================================================
void _CRYPTO_SW__hash_block(_crypto_hash_alg_t alg, u32_t *h, const u8_t *blk)
{
        if (alg == _CRYPTO_HASH__SHA1) {
                sha1_block(h, blk);
        } else {
                sha256_block(h, blk);
        }
}

//==============================================================================
/**
 * @brief  Function initializes hash context.
 *
 * @param  ctx          context
 * @param  alg          algorithm
 */
//==============================================================================
void _CRYPTO_SW__hash_init(_crypto_sw_hash_t *ctx, _crypto_hash_alg_t alg)
{
        memset(ctx, 0, sizeof(*ctx));
        ctx->alg = alg;

        if (alg == _CRYPTO_HASH__SHA1) {
                memcpy(ctx->h, SHA1_H0, sizeof(SHA1_H0));
        } else {
                memcpy(ctx->h, SHA256_H0, sizeof(SHA256_H0));
        }
}

//==============================================================================
/**
 * @brief  Function adds data to hash.
 *
 * @param  ctx          context
 * @param  data         data
 * @param  len          data length
 */
//==============================================================================
void _CRYPTO_SW__hash_update(_crypto_sw_hash_t *ctx, const void *data, size_t len)
{
        void (*block)(u32_t *, const u8_t *) = (ctx->alg == _CRYPTO_HASH__SHA1) ? sha1_block : sha256_block;
        const u8_t *src = data;
        size_t pos = ctx->len % _CRYPTO_HASH_BLOCK_SIZE;

        ctx->len += len;

        if (pos) {
                size_t n = min(len, _CRYPTO_HASH_BLOCK_SIZE - pos);
                memcpy(&ctx->buf[pos], src, n);
                src += n;
                len -= n;

                if ((pos + n) < _CRYPTO_HASH_BLOCK_SIZE) {
                        return;
                }

                block(ctx->h, ctx->buf);
        }

        for (; len >= _CRYPTO_HASH_BLOCK_SIZE; len -= _CRYPTO_HASH_BLOCK_SIZE, src += _CRYPTO_HASH_BLOCK_SIZE) {
                block(ctx->h, src);
        }

        memcpy(ctx->buf, src, len);
}

//==============================================================================
/**
 * @brief  Function finishes hash.
 *
 * @param  ctx          context (not usable after call)
 * @param  digest       digest (size of algorithm)
 */
//==============================================================================
void _CRYPTO_SW__hash_final(_crypto_sw_hash_t *ctx, u8_t *digest)
{
        u64_t bits = ctx->len * 8;
        u8_t pad[_CRYPTO_HASH_BLOCK_SIZE + 8];
        size_t pos = ctx->len % _CRYPTO_HASH_BLOCK_SIZE;
        size_t n = ((pos < 56) ? 56 : 120) - pos;

        memset(pad, 0, n);
        pad[0] = 0x80;
        for (int i = 0; i < 8; i++) {
                pad[n + i] = bits >> (56 - 8 * i);
        }

        _CRYPTO_SW__hash_update(ctx, pad, n + 8);

        size_t words = (ctx->alg == _CRYPTO_HASH__SHA1) ? 5 : 8;
        for (size_t i = 0; i < words; i++) {
                digest[4 * i + 0] = ctx->h[i] >> 24;
                digest[4 * i + 1] = ctx->h[i] >> 16;
                digest[4 * i + 2] = ctx->h[i] >> 8;
                digest[4 * i + 3] = ctx->h[i];
        }

        _CRYPTO_wipe(ctx, sizeof(*ctx));
}

/*==============================================================================
  End of file
==============================================================================*/
