/*==============================================================================
File    ddi.c

Author  Daniel Zorychta

Brief   CRYPTO driver interface: modes of AES (ECB, CBC, CTR, XTS, GCM),
        hash, HMAC and PBKDF2. Hardware accelerators are checked at the first
        use and used when they are not busy, otherwise software is used.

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
#define BLK        _CRYPTO_AES_BLOCK_SIZE
#define XTS_BATCH  4 /* tweaks encrypted by one call (stack) */
#define HW_AES_ALL (_CRYPTO_HW__AES | _CRYPTO_HW__AES_CTR | _CRYPTO_HW__AES_GCM)
#define HW_HASH    (_CRYPTO_HW__SHA1 | _CRYPTO_HW__SHA256)

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__)
#error "XTS tweak words: little endian CPU required"
#endif

/*==============================================================================
  Local object types
==============================================================================*/
/** GCM: GHASH table (4-bit, Shoup) and blocks. */
typedef struct {
        u64_t hl[16];
        u64_t hh[16];
        u8_t y[BLK];   /* GHASH accumulator */
        u8_t j0[BLK];  /* pre-counter block */
        u8_t ctr[BLK]; /* counter */
        u8_t ks[BLK];  /* key stream, len block */
} gcm_t;

/** Self-test of hardware: data and results. */
typedef struct {
        struct _crypto_aes aes;
        u8_t data[80];
        u8_t key[100];
        u8_t ref[80];
        u8_t out[80];
        u8_t iv[BLK];
        u8_t iv2[BLK];
        u8_t tag1[BLK];
        u8_t tag2[BLK];
} test_t;

/** PBKDF2 work memory. */
typedef struct {
        struct _crypto_hash hmac;
        u32_t h[8];
        u8_t blk[_CRYPTO_HASH_BLOCK_SIZE];
        u8_t u[_CRYPTO_HASH_MAX_SIZE];
        u8_t t[_CRYPTO_HASH_MAX_SIZE];
} pbkdf2_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void hw_init(void);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(CRYPTO);

/* state of hardware: mutexes of CRYP and HASH, checked functions */
static struct {
        kmtx_t *cryp;
        kmtx_t *hash;
        u32_t hw;
        bool ready;
} state;

/* GHASH: reduction of 4 bits */
static const u16_t LAST4[16] = {0x0000, 0x1C20, 0x3840, 0x2460, 0x7080, 0x6CA0, 0x48C0, 0x54E0, 0xE100, 0xFD20, 0xD940,
        0xC560, 0x9180, 0x8DA0, 0xA9C0, 0xB5E0};

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function wipes memory (not removed by compiler optimization).
 *
 * @param  mem          memory
 * @param  len          size
 */
//==============================================================================
void _CRYPTO_wipe(void *mem, size_t len)
{
        volatile u8_t *p = mem;
        while (len--) {
                *p++ = 0;
        }
}

//==============================================================================
/**
 * @brief  Function XORs blocks: dst = a ^ b.
 */
//==============================================================================
static inline void xor_block(u8_t *dst, const u8_t *a, const u8_t *b)
{
        u32_t x[4], y[4];
        memcpy(x, a, BLK);
        memcpy(y, b, BLK);
        for (int i = 0; i < 4; i++) {
                x[i] ^= y[i];
        }
        memcpy(dst, x, BLK);
}

//==============================================================================
/**
 * @brief  Function compares memory in constant time.
 *
 * @return true when equal.
 */
//==============================================================================
static bool equal(const u8_t *a, const u8_t *b, size_t len)
{
        u8_t diff = 0;
        while (len--) {
                diff |= *a++ ^ *b++;
        }
        return diff == 0;
}

//==============================================================================
/**
 * @brief  Function reads and writes big-endian numbers.
 */
//==============================================================================
static inline u32_t get_be32(const u8_t *p)
{
        return (cast(u32_t, p[0]) << 24) | (cast(u32_t, p[1]) << 16) | (cast(u32_t, p[2]) << 8) | p[3];
}

static inline void put_be32(u8_t *p, u32_t v)
{
        p[0] = v >> 24;
        p[1] = v >> 16;
        p[2] = v >> 8;
        p[3] = v;
}

static inline u64_t get_be64(const u8_t *p)
{
        return (cast(u64_t, get_be32(p)) << 32) | get_be32(p + 4);
}

static inline void put_be64(u8_t *p, u64_t v)
{
        put_be32(p, v >> 32);
        put_be32(p + 4, v);
}

//==============================================================================
/**
 * @brief  Function adds number to 128-bit big-endian counter.
 *
 * @param  ctr          counter
 * @param  n            number
 */
//==============================================================================
static void ctr_add(u8_t *ctr, u64_t n)
{
        for (int i = BLK - 1; (i >= 0) && n; i--) {
                n += ctr[i];
                ctr[i] = n;
                n >>= 8;
        }
}

//==============================================================================
/**
 * @brief  Function creates mutex once (concurrent callers get the same mutex).
 *
 * @param  mtx          mutex
 *
 * @return One of errno value.
 */
//==============================================================================
static int mutex_once(kmtx_t **mtx)
{
        if (*mtx) {
                return ESUCC;
        }

        kmtx_t *m;
        int err = sys_mutex_create(KMTX_TYPE_NORMAL, &m);
        if (!err) {
                bool used = false;

                sys_scheduler_lock();
                if (!*mtx) {
                        *mtx = m;
                        used = true;
                }
                sys_scheduler_unlock();

                if (!used) {
                        sys_mutex_destroy(m);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function gets hardware when the function is checked and not busy.
 *
 * @param  mtx          mutex of hardware (state.cryp or state.hash)
 * @param  flag         function (_CRYPTO_HW__*)
 *
 * @return true when hardware can be used (release by hw_put()).
 */
//==============================================================================
static bool hw_get(kmtx_t **mtx, u32_t flag)
{
        hw_init();
        return (state.hw & flag) && *mtx && (sys_mutex_lock(*mtx, 0) == ESUCC);
}

//==============================================================================
/**
 * @brief  Function releases hardware.
 *
 * @param  mtx          mutex of hardware
 */
//==============================================================================
static inline void hw_put(kmtx_t *mtx)
{
        sys_mutex_unlock(mtx);
}

/*==============================================================================
  Software modes
==============================================================================*/

//==============================================================================
/**
 * @brief  Function encrypts or decrypts blocks in ECB mode by software.
 */
//==============================================================================
static void ecb_sw(const struct _crypto_aes *aes, bool encrypt, const u8_t *src, u8_t *dst, size_t len)
{
        void (*fn)(const struct _crypto_aes *, const u8_t *, u8_t *) = encrypt ? _CRYPTO_SW__aes_encrypt
                                                                               : _CRYPTO_SW__aes_decrypt;

        for (; len >= BLK; len -= BLK, src += BLK, dst += BLK) {
                fn(aes, src, dst);
        }
}

//==============================================================================
/**
 * @brief  Function encrypts or decrypts blocks in CBC mode by software.
 */
//==============================================================================
static void cbc_sw(const struct _crypto_aes *aes, bool encrypt, u8_t *iv, const u8_t *src, u8_t *dst, size_t len)
{
        u8_t next[BLK];

        for (; len >= BLK; len -= BLK, src += BLK, dst += BLK) {
                if (encrypt) {
                        xor_block(dst, src, iv);
                        _CRYPTO_SW__aes_encrypt(aes, dst, dst);
                        memcpy(iv, dst, BLK);
                } else {
                        memcpy(next, src, BLK);
                        _CRYPTO_SW__aes_decrypt(aes, src, dst);
                        xor_block(dst, dst, iv);
                        memcpy(iv, next, BLK);
                }
        }
}

//==============================================================================
/**
 * @brief  Function encrypts data in CTR mode by software (128-bit counter).
 */
//==============================================================================
static void ctr_sw(const struct _crypto_aes *aes, u8_t *ctr, const u8_t *src, u8_t *dst, size_t len)
{
        u8_t ks[BLK];

        while (len) {
                size_t n = min(len, cast(size_t, BLK));
                _CRYPTO_SW__aes_encrypt(aes, ctr, ks);
                ctr_add(ctr, 1);

                for (size_t i = 0; i < n; i++) {
                        dst[i] = src[i] ^ ks[i];
                }

                src += n;
                dst += n;
                len -= n;
        }

        _CRYPTO_wipe(ks, sizeof(ks));
}

/*==============================================================================
  AES
==============================================================================*/

//==============================================================================
/**
 * @brief  Create AES key.
 *
 * @param  aes          key object
 * @param  key          key
 * @param  key_len      key length: 16, 24 or 32 bytes
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_aes_create(_crypto_aes_t **aes, const u8_t *key, size_t key_len)
{
        if (!aes || !key || ((key_len != 16) && (key_len != 24) && (key_len != 32))) {
                return EINVAL;
        }

        int err = sys_zalloc(sizeof(struct _crypto_aes), cast(void **, aes));
        if (!err) {
                memcpy((*aes)->key, key, key_len);
                (*aes)->key_len = key_len;
                _CRYPTO_SW__aes_expand(*aes);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Destroy AES key (memory is wiped).
 *
 * @param  aes          key object (set to NULL)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_aes_destroy(_crypto_aes_t **aes)
{
        if (aes && *aes) {
                _CRYPTO_wipe(*aes, sizeof(struct _crypto_aes));
                return sys_free(cast(void **, aes));
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  AES in ECB mode.
 *
 * @param  aes          key
 * @param  encrypt      encryption (true) or decryption
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (multiple of block size)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_aes_ecb(_crypto_aes_t *aes, bool encrypt, const u8_t *src, u8_t *dst, size_t len)
{
        if (!aes || (len % BLK) || (len && (!src || !dst))) {
                return EINVAL;
        }

        if (len && hw_get(&state.cryp, _CRYPTO_HW__AES)) {
                int err = _CRYPTO_LLD__aes(aes, _CRYPTO_LLD_ECB, encrypt, NULL, src, dst, len / BLK);
                hw_put(state.cryp);

                /* error of hardware: software, data in place can be already changed */
                if (!err || (src == dst)) {
                        return err ? EIO : ESUCC;
                }
        }

        ecb_sw(aes, encrypt, src, dst, len);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  AES in CBC mode.
 *
 * @param  aes          key
 * @param  encrypt      encryption (true) or decryption
 * @param  iv           initialization vector, IV of next block on return
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (multiple of block size)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_aes_cbc(_crypto_aes_t *aes, bool encrypt, u8_t *iv, const u8_t *src, u8_t *dst, size_t len)
{
        if (!aes || !iv || (len % BLK) || (len && (!src || !dst))) {
                return EINVAL;
        }

        if (len && hw_get(&state.cryp, _CRYPTO_HW__AES)) {
                /* IV of next operation: the last cipher block (source of decryption can be overwritten) */
                u8_t next[BLK];
                if (!encrypt) {
                        memcpy(next, &src[len - BLK], BLK);
                }

                int err = _CRYPTO_LLD__aes(aes, _CRYPTO_LLD_CBC, encrypt, iv, src, dst, len / BLK);
                hw_put(state.cryp);
                if (!err) {
                        memcpy(iv, encrypt ? &dst[len - BLK] : next, BLK);
                        return ESUCC;
                } else if (src == dst) {
                        return EIO;
                }
        }

        cbc_sw(aes, encrypt, iv, src, dst, len);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  AES in CTR mode (128-bit counter, big endian).
 *
 * @param  aes          key
 * @param  ctr          counter block, counter of next block on return
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (any)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_aes_ctr(_crypto_aes_t *aes, u8_t *ctr, const u8_t *src, u8_t *dst, size_t len)
{
        if (!aes || !ctr || (len && (!src || !dst))) {
                return EINVAL;
        }

        size_t blocks = len / BLK;

        if (blocks && hw_get(&state.cryp, _CRYPTO_HW__AES_CTR)) {
                int err = ESUCC;

                /* hardware counter: low 32 bits */
                while (!err && blocks) {
                        u64_t room = 0x100000000ULL - get_be32(&ctr[12]);
                        size_t n = cast(size_t, min(cast(u64_t, blocks), room));

                        err = _CRYPTO_LLD__aes(aes, _CRYPTO_LLD_CTR, true, ctr, src, dst, n);
                        if (!err) {
                                ctr_add(ctr, n);
                                src += n * BLK;
                                dst += n * BLK;
                                len -= n * BLK;
                                blocks -= n;
                        }
                }

                hw_put(state.cryp);

                if (err && (src == dst)) {
                        return EIO;
                }
        }

        /* the rest (hardware not used, partial block) */
        ctr_sw(aes, ctr, src, dst, len);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function XORs blocks of data unit with XTS tweaks. Tweak of block is
 *         tweak of previous block multiplied by x in GF(2^128) (little endian
 *         bytes: 32-bit words of little endian CPU).
 *
 * @param  data         data unit
 * @param  size         unit size
 * @param  t0           tweak of first block
 */
//==============================================================================
static void xts_xor(u8_t *data, size_t size, const u8_t *t0)
{
        u32_t t[4];
        memcpy(t, t0, sizeof(t));

        for (; size >= BLK; size -= BLK, data += BLK) {
                u32_t d[4];
                memcpy(d, data, sizeof(d));
                d[0] ^= t[0];
                d[1] ^= t[1];
                d[2] ^= t[2];
                d[3] ^= t[3];
                memcpy(data, d, sizeof(d));

                u32_t carry = t[3] >> 31;
                t[3] = (t[3] << 1) | (t[2] >> 31);
                t[2] = (t[2] << 1) | (t[1] >> 31);
                t[1] = (t[1] << 1) | (t[0] >> 31);
                t[0] = (t[0] << 1) ^ (carry ? 0x87 : 0);
        }
}

//==============================================================================
/**
 * @brief  AES in XTS mode of data units (in place).
 *
 * @param  key1         data key
 * @param  key2         tweak key
 * @param  encrypt      encryption (true) or decryption
 * @param  data         data
 * @param  units        number of units
 * @param  unit_size    unit size (multiple of block size)
 * @param  unit         number of first unit
 * @param  iv_size      size of unit number in tweak (1..8)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_aes_xts(_crypto_aes_t *key1, _crypto_aes_t *key2, bool encrypt, u8_t *data, size_t units,
        size_t unit_size, u64_t unit, size_t iv_size)
{
        if (!key1 || !key2 || (units && !data) || (unit_size == 0) || (unit_size % BLK) || (iv_size == 0) ||
                (iv_size > 8)) {
                return EINVAL;
        }

        u8_t tweak[XTS_BATCH][BLK];
        int err = ESUCC;

        while (!err && units) {
                size_t n = min(units, cast(size_t, XTS_BATCH));

                memset(tweak, 0, sizeof(tweak));
                for (size_t u = 0; u < n; u++) {
                        for (size_t i = 0; i < iv_size; i++) {
                                tweak[u][i] = (unit + u) >> (8 * i);
                        }
                }

                err = _CRYPTO_DDI_aes_ecb(key2, true, tweak[0], tweak[0], n * BLK);

                for (size_t u = 0; !err && (u < n); u++) {
                        xts_xor(data, unit_size, tweak[u]);
                        err = _CRYPTO_DDI_aes_ecb(key1, encrypt, data, data, unit_size);
                        xts_xor(data, unit_size, tweak[u]);
                        data += unit_size;
                }

                unit += n;
                units -= n;
        }

        _CRYPTO_wipe(tweak, sizeof(tweak));

        return err;
}

/*==============================================================================
  GCM
==============================================================================*/

//==============================================================================
/**
 * @brief  Function creates GHASH table of key H.
 *
 * @param  g            GCM context
 * @param  h            hash key H
 */
//==============================================================================
static void ghash_init(gcm_t *g, const u8_t *h)
{
        u64_t vh = get_be64(h);
        u64_t vl = get_be64(h + 8);

        g->hl[8] = vl;
        g->hh[8] = vh;
        g->hl[0] = 0;
        g->hh[0] = 0;

        for (int i = 4; i > 0; i >>= 1) {
                u32_t t = (vl & 1) * 0xE1000000U;
                vl = (vh << 63) | (vl >> 1);
                vh = (vh >> 1) ^ (cast(u64_t, t) << 32);
                g->hl[i] = vl;
                g->hh[i] = vh;
        }

        for (int i = 2; i <= 8; i *= 2) {
                vh = g->hh[i];
                vl = g->hl[i];
                for (int j = 1; j < i; j++) {
                        g->hh[i + j] = vh ^ g->hh[j];
                        g->hl[i + j] = vl ^ g->hl[j];
                }
        }
}

//==============================================================================
/**
 * @brief  Function multiplies accumulator by H (GF(2^128)).
 *
 * @param  g            GCM context (y: accumulator)
 */
//==============================================================================
static void ghash_mult(gcm_t *g)
{
        const u8_t *x = g->y;
        u8_t lo = x[15] & 0x0F;
        u64_t zh = g->hh[lo];
        u64_t zl = g->hl[lo];

        for (int i = 15; i >= 0; i--) {
                lo = x[i] & 0x0F;
                u8_t hi = (x[i] >> 4) & 0x0F;
                u8_t rem;

                if (i != 15) {
                        rem = zl & 0x0F;
                        zl = (zh << 60) | (zl >> 4);
                        zh = (zh >> 4) ^ (cast(u64_t, LAST4[rem]) << 48);
                        zh ^= g->hh[lo];
                        zl ^= g->hl[lo];
                }

                rem = zl & 0x0F;
                zl = (zh << 60) | (zl >> 4);
                zh = (zh >> 4) ^ (cast(u64_t, LAST4[rem]) << 48);
                zh ^= g->hh[hi];
                zl ^= g->hl[hi];
        }

        put_be64(g->y, zh);
        put_be64(g->y + 8, zl);
}

//==============================================================================
/**
 * @brief  Function adds data to GHASH (the last block is padded by zeros).
 *
 * @param  g            GCM context
 * @param  data         data
 * @param  len          length
 */
//==============================================================================
static void ghash(gcm_t *g, const u8_t *data, size_t len)
{
        while (len) {
                size_t n = min(len, cast(size_t, BLK));
                for (size_t i = 0; i < n; i++) {
                        g->y[i] ^= data[i];
                }
                ghash_mult(g);
                data += n;
                len -= n;
        }
}

//==============================================================================
/**
 * @brief  Function increments 32-bit counter of GCM counter block.
 */
//==============================================================================
static inline void inc32(u8_t *ctr)
{
        put_be32(&ctr[12], get_be32(&ctr[12]) + 1);
}

//==============================================================================
/**
 * @brief  Function computes pre-counter block J0 of IV.
 *
 * @param  aes          key
 * @param  g            GCM context (hash key table), j0 result
 * @param  iv           IV
 * @param  iv_len       IV length
 */
//==============================================================================
static void gcm_j0(gcm_t *g, const u8_t *iv, size_t iv_len)
{
        if (iv_len == 12) {
                memcpy(g->j0, iv, 12);
                put_be32(&g->j0[12], 1);
        } else {
                memset(g->y, 0, BLK);
                ghash(g, iv, iv_len);
                memset(g->ks, 0, BLK);
                put_be64(&g->ks[8], cast(u64_t, iv_len) * 8);
                ghash(g, g->ks, BLK);
                memcpy(g->j0, g->y, BLK);
        }
}

//==============================================================================
/**
 * @brief  Function computes GCM by software.
 *
 * @param  aes          key
 * @param  g            GCM context
 * @param  encrypt      encryption
 * @param  iv           IV
 * @param  iv_len       IV length
 * @param  aad          authenticated data
 * @param  aad_len      authenticated data length
 * @param  src          source
 * @param  dst          destination
 * @param  len          length
 * @param  tag          tag (16 bytes): encryption result, decryption: computed tag
 * @param  ref          decryption: expected tag (NULL: encryption)
 * @param  ref_len      expected tag length
 *
 * @return One of errno value (EACCES: tag not valid, destination not written).
 */
//==============================================================================
static int gcm_sw(const struct _crypto_aes *aes, gcm_t *g, bool encrypt, const u8_t *iv, size_t iv_len, const u8_t *aad,
        size_t aad_len, const u8_t *src, u8_t *dst, size_t len, u8_t *tag, const u8_t *ref, size_t ref_len)
{
        memset(g->ks, 0, BLK);
        _CRYPTO_SW__aes_encrypt(aes, g->ks, g->ks);
        ghash_init(g, g->ks);
        gcm_j0(g, iv, iv_len);

        memset(g->y, 0, BLK);
        ghash(g, aad, aad_len);

        /* decryption: tag of cipher text checked before decryption */
        if (!encrypt) {
                ghash(g, src, len);
        } else {
                memcpy(g->ctr, g->j0, BLK);
                for (size_t pos = 0; pos < len; pos += BLK) {
                        size_t n = min(len - pos, cast(size_t, BLK));
                        inc32(g->ctr);
                        _CRYPTO_SW__aes_encrypt(aes, g->ctr, g->ks);
                        for (size_t i = 0; i < n; i++) {
                                dst[pos + i] = src[pos + i] ^ g->ks[i];
                        }
                }
                ghash(g, dst, len);
        }

        put_be64(&g->ks[0], cast(u64_t, aad_len) * 8);
        put_be64(&g->ks[8], cast(u64_t, len) * 8);
        ghash(g, g->ks, BLK);

        _CRYPTO_SW__aes_encrypt(aes, g->j0, tag);
        xor_block(tag, tag, g->y);

        if (!encrypt) {
                if (!equal(tag, ref, ref_len)) {
                        return EACCES;
                }

                memcpy(g->ctr, g->j0, BLK);
                for (size_t pos = 0; pos < len; pos += BLK) {
                        size_t n = min(len - pos, cast(size_t, BLK));
                        inc32(g->ctr);
                        _CRYPTO_SW__aes_encrypt(aes, g->ctr, g->ks);
                        for (size_t i = 0; i < n; i++) {
                                dst[pos + i] = src[pos + i] ^ g->ks[i];
                        }
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  AES in GCM mode.
 *
 * @param  aes          key
 * @param  encrypt      encryption (true) or decryption
 * @param  iv           initialization vector
 * @param  iv_len       initialization vector length
 * @param  aad          additional authenticated data (or NULL)
 * @param  aad_len      length of authenticated data
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (any)
 * @param  tag          tag: encryption output, decryption input
 * @param  tag_len      tag length (4..16)
 *
 * @return One of errno value (EACCES: decryption, tag not valid).
 */
//==============================================================================
int _CRYPTO_DDI_aes_gcm(_crypto_aes_t *aes, bool encrypt, const u8_t *iv, size_t iv_len, const u8_t *aad,
        size_t aad_len, const u8_t *src, u8_t *dst, size_t len, u8_t *tag, size_t tag_len)
{
        if (!aes || !iv || (iv_len == 0) || (aad_len && !aad) || (len && (!src || !dst)) || !tag || (tag_len < 4) ||
                (tag_len > BLK)) {
                return EINVAL;
        }

        u8_t computed[BLK];
        int err = ENOTSUP;

        /* hardware: IV of 12 bytes, data of whole blocks */
        if ((iv_len == 12) && ((len % BLK) == 0) && hw_get(&state.cryp, _CRYPTO_HW__AES_GCM)) {
                err = _CRYPTO_LLD__gcm(aes, encrypt, iv, aad, aad_len, src, dst, len, computed);
                hw_put(state.cryp);

                if (!err) {
                        if (encrypt) {
                                memcpy(tag, computed, tag_len);
                        } else if (!equal(computed, tag, tag_len)) {
                                _CRYPTO_wipe(dst, len);
                                err = EACCES;
                        }
                } else {
                        /* destination can contain data of not verified message */
                        _CRYPTO_wipe(dst, len);
                        err = (src == dst) ? EIO : ENOTSUP;
                }
        }

        if (err == ENOTSUP) {
                gcm_t *g;
                err = sys_malloc(sizeof(gcm_t), cast(void **, &g));
                if (!err) {
                        err = gcm_sw(aes, g, encrypt, iv, iv_len, aad, aad_len, src, dst, len, computed,
                                encrypt ? NULL : tag, tag_len);
                        if (!err && encrypt) {
                                memcpy(tag, computed, tag_len);
                        }

                        _CRYPTO_wipe(g, sizeof(gcm_t));
                        sys_free(cast(void **, &g));
                }
        }

        _CRYPTO_wipe(computed, sizeof(computed));

        return err;
}

/*==============================================================================
  Hash, HMAC, PBKDF2
==============================================================================*/

//==============================================================================
/**
 * @brief  Digest size of hash algorithm.
 *
 * @param  alg          algorithm
 *
 * @return Digest size [bytes] (0: not supported).
 */
//==============================================================================
size_t _CRYPTO_DDI_hash_size(_crypto_hash_alg_t alg)
{
        switch (alg) {
        case _CRYPTO_HASH__SHA1:
                return 20;
        case _CRYPTO_HASH__SHA256:
                return 32;
        default:
                return 0;
        }
}

//==============================================================================
/**
 * @brief  Function initializes hash context (HMAC: padded key).
 *
 * @param  ctx          context
 * @param  alg          algorithm
 * @param  key          HMAC key (NULL: hash)
 * @param  key_len      key length
 */
//==============================================================================
static void hash_init(struct _crypto_hash *ctx, _crypto_hash_alg_t alg, const u8_t *key, size_t key_len)
{
        memset(ctx, 0, sizeof(*ctx));
        ctx->hmac = key != NULL;

        if (ctx->hmac) {
                u8_t pad[_CRYPTO_HASH_BLOCK_SIZE];
                memset(pad, 0, sizeof(pad));

                if (key_len > _CRYPTO_HASH_BLOCK_SIZE) {
                        _CRYPTO_SW__hash_init(&ctx->inner, alg);
                        _CRYPTO_SW__hash_update(&ctx->inner, key, key_len);
                        _CRYPTO_SW__hash_final(&ctx->inner, pad);
                } else {
                        memcpy(pad, key, key_len);
                }

                for (int i = 0; i < _CRYPTO_HASH_BLOCK_SIZE; i++) {
                        pad[i] ^= 0x36;
                }
                _CRYPTO_SW__hash_init(&ctx->inner, alg);
                _CRYPTO_SW__hash_update(&ctx->inner, pad, sizeof(pad));

                for (int i = 0; i < _CRYPTO_HASH_BLOCK_SIZE; i++) {
                        pad[i] ^= 0x36 ^ 0x5C;
                }
                _CRYPTO_SW__hash_init(&ctx->outer, alg);
                _CRYPTO_SW__hash_update(&ctx->outer, pad, sizeof(pad));

                _CRYPTO_wipe(pad, sizeof(pad));
                ctx->ctx = ctx->inner;
        } else {
                _CRYPTO_SW__hash_init(&ctx->ctx, alg);
                ctx->inner = ctx->ctx;
        }
}

//==============================================================================
/**
 * @brief  Function finishes hash of context (context is reset).
 *
 * @param  ctx          context
 * @param  digest       result
 */
//==============================================================================
static void hash_final(struct _crypto_hash *ctx, u8_t *digest)
{
        _CRYPTO_SW__hash_final(&ctx->ctx, digest);

        if (ctx->hmac) {
                ctx->ctx = ctx->outer;
                _CRYPTO_SW__hash_update(&ctx->ctx, digest, _CRYPTO_DDI_hash_size(ctx->ctx.alg));
                _CRYPTO_SW__hash_final(&ctx->ctx, digest);
        }

        ctx->ctx = ctx->inner;
}

//==============================================================================
/**
 * @brief  Function checks hash algorithm.
 *
 * @param  alg          algorithm
 *
 * @return true when supported.
 */
//==============================================================================
static inline bool hash_alg_valid(_crypto_hash_alg_t alg)
{
        return (alg == _CRYPTO_HASH__SHA1) || (alg == _CRYPTO_HASH__SHA256);
}

//==============================================================================
/**
 * @brief  Function returns hardware flag of hash algorithm.
 */
//==============================================================================
static inline u32_t hash_hw_flag(_crypto_hash_alg_t alg)
{
        return (alg == _CRYPTO_HASH__SHA1) ? _CRYPTO_HW__SHA1 : _CRYPTO_HW__SHA256;
}

//==============================================================================
/**
 * @brief  Function computes hash or HMAC by software.
 *
 * @return One of errno value.
 */
//==============================================================================
static int hash_sw(_crypto_hash_alg_t alg, const u8_t *key, size_t key_len, const void *data, size_t len, u8_t *digest)
{
        struct _crypto_hash *ctx;
        int err = sys_malloc(sizeof(*ctx), cast(void **, &ctx));
        if (!err) {
                hash_init(ctx, alg, key, key_len);
                _CRYPTO_SW__hash_update(&ctx->ctx, data, len);
                hash_final(ctx, digest);
                _CRYPTO_wipe(ctx, sizeof(*ctx));
                sys_free(cast(void **, &ctx));
        }

        return err;
}

//==============================================================================
/**
 * @brief  Hash or HMAC of data in one part.
 *
 * @param  alg          algorithm
 * @param  key          HMAC key (NULL: hash)
 * @param  key_len      HMAC key length
 * @param  data         data
 * @param  len          data length
 * @param  digest       result (digest size)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_hash(_crypto_hash_alg_t alg, const u8_t *key, size_t key_len, const void *data, size_t len,
        u8_t *digest)
{
        if (!hash_alg_valid(alg) || !digest || (len && !data)) {
                return EINVAL;
        }

        if (len && (!key || key_len) && hw_get(&state.hash, hash_hw_flag(alg))) {
                int err = _CRYPTO_LLD__hash(alg, key, key_len, data, len, digest);
                hw_put(state.hash);
                if (!err) {
                        return ESUCC;
                }
        }

        return hash_sw(alg, key, key_len, data, len, digest);
}

//==============================================================================
/**
 * @brief  Create hash or HMAC context of multi-part data.
 *
 * @param  ctx          context
 * @param  alg          algorithm
 * @param  key          HMAC key (NULL: hash)
 * @param  key_len      HMAC key length
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_hash_create(_crypto_hash_t **ctx, _crypto_hash_alg_t alg, const u8_t *key, size_t key_len)
{
        if (!ctx || !hash_alg_valid(alg)) {
                return EINVAL;
        }

        int err = sys_malloc(sizeof(struct _crypto_hash), cast(void **, ctx));
        if (!err) {
                hash_init(*ctx, alg, key, key_len);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Destroy hash context (memory is wiped).
 *
 * @param  ctx          context (set to NULL)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_hash_destroy(_crypto_hash_t **ctx)
{
        if (ctx && *ctx) {
                _CRYPTO_wipe(*ctx, sizeof(struct _crypto_hash));
                return sys_free(cast(void **, ctx));
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Start new hash of context (key of HMAC is kept).
 *
 * @param  ctx          context
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_hash_reset(_crypto_hash_t *ctx)
{
        if (!ctx) {
                return EINVAL;
        }

        ctx->ctx = ctx->inner;
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Add data to hash.
 *
 * @param  ctx          context
 * @param  data         data
 * @param  len          data length
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_hash_update(_crypto_hash_t *ctx, const void *data, size_t len)
{
        if (!ctx || (len && !data)) {
                return EINVAL;
        }

        _CRYPTO_SW__hash_update(&ctx->ctx, data, len);
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Finish hash (context is reset).
 *
 * @param  ctx          context
 * @param  digest       result (digest size)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_hash_final(_crypto_hash_t *ctx, u8_t *digest)
{
        if (!ctx || !digest) {
                return EINVAL;
        }

        hash_final(ctx, digest);
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function computes iterations of PBKDF2 block by hardware HMAC.
 *
 * @param  alg          algorithm
 * @param  pass         password
 * @param  pass_len     password length
 * @param  w            work memory: u (first U), t (result)
 * @param  iterations   iterations
 *
 * @return One of errno value.
 */
//==============================================================================
static int pbkdf2_hw_iterations(_crypto_hash_alg_t alg, const void *pass, size_t pass_len, pbkdf2_t *w,
        u32_t iterations)
{
        const size_t hlen = _CRYPTO_DDI_hash_size(alg);
        int err = ESUCC;

        for (u32_t i = 1; !err && (i < iterations); i++) {
                err = _CRYPTO_LLD__hash(alg, pass, pass_len, w->u, hlen, w->u);
                for (size_t n = 0; n < hlen; n++) {
                        w->t[n] ^= w->u[n];
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function computes iterations of PBKDF2 block by software: HMAC of
 *         one digest is one block after each padded key (states of padded
 *         keys are computed once).
 *
 * @param  alg          algorithm
 * @param  w            work memory: hmac (padded keys), u (first U), t (result)
 * @param  iterations   iterations
 */
//==============================================================================
static void pbkdf2_sw_iterations(_crypto_hash_alg_t alg, pbkdf2_t *w, u32_t iterations)
{
        const size_t hlen = _CRYPTO_DDI_hash_size(alg);
        const size_t words = hlen / 4;

        /* block: digest, padding and length of message (padded key and digest) in bits */
        memset(w->blk, 0, sizeof(w->blk));
        w->blk[hlen] = 0x80;
        const u32_t bits = (_CRYPTO_HASH_BLOCK_SIZE + hlen) * 8;
        w->blk[62] = bits >> 8;
        w->blk[63] = bits;

        for (u32_t i = 1; i < iterations; i++) {
                memcpy(w->blk, w->u, hlen);

                memcpy(w->h, w->hmac.inner.h, sizeof(w->h));
                _CRYPTO_SW__hash_block(alg, w->h, w->blk);
                for (size_t n = 0; n < words; n++) {
                        put_be32(&w->blk[4 * n], w->h[n]);
                }

                memcpy(w->h, w->hmac.outer.h, sizeof(w->h));
                _CRYPTO_SW__hash_block(alg, w->h, w->blk);
                for (size_t n = 0; n < words; n++) {
                        put_be32(&w->u[4 * n], w->h[n]);
                        w->t[4 * n + 0] ^= w->h[n] >> 24;
                        w->t[4 * n + 1] ^= w->h[n] >> 16;
                        w->t[4 * n + 2] ^= w->h[n] >> 8;
                        w->t[4 * n + 3] ^= w->h[n];
                }
        }
}

//==============================================================================
/**
 * @brief  Key derivation by PBKDF2 with HMAC.
 *
 * @param  alg          hash algorithm
 * @param  pass         password
 * @param  pass_len     password length
 * @param  salt         salt
 * @param  salt_len     salt length
 * @param  iterations   number of iterations (at least 1)
 * @param  out          derived key
 * @param  out_len      derived key length
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_DDI_pbkdf2(_crypto_hash_alg_t alg, const void *pass, size_t pass_len, const u8_t *salt, size_t salt_len,
        u32_t iterations, u8_t *out, size_t out_len)
{
        if (!hash_alg_valid(alg) || (iterations == 0) || (pass_len && !pass) || (salt_len && !salt) || !out) {
                return EINVAL;
        }

        pbkdf2_t *w;
        int err = sys_malloc(sizeof(pbkdf2_t), cast(void **, &w));
        if (err) {
                return err;
        }

        const size_t hlen = _CRYPTO_DDI_hash_size(alg);
        bool hw = (pass_len > 0) && hw_get(&state.hash, hash_hw_flag(alg));

        /* empty password: HMAC with empty key (NULL key is plain hash) */
        hash_init(&w->hmac, alg, pass_len ? pass : cast(const u8_t *, ""), pass_len);

        for (u32_t n = 1; out_len; n++) {
                const u8_t be[4] = {n >> 24, n >> 16, n >> 8, n};

                /* U1 = HMAC(salt || n) */
                w->hmac.ctx = w->hmac.inner;
                _CRYPTO_SW__hash_update(&w->hmac.ctx, salt, salt_len);
                _CRYPTO_SW__hash_update(&w->hmac.ctx, be, sizeof(be));
                hash_final(&w->hmac, w->u);
                memcpy(w->t, w->u, hlen);

                if (hw) {
                        u8_t first[_CRYPTO_HASH_MAX_SIZE];
                        memcpy(first, w->u, hlen);

                        if (pbkdf2_hw_iterations(alg, pass, pass_len, w, iterations) != ESUCC) {
                                /* hardware failed: software from first U */
                                hw_put(state.hash);
                                hw = false;
                                memcpy(w->u, first, hlen);
                                memcpy(w->t, first, hlen);
                                pbkdf2_sw_iterations(alg, w, iterations);
                        }

                        _CRYPTO_wipe(first, sizeof(first));
                } else {
                        pbkdf2_sw_iterations(alg, w, iterations);
                }

                size_t len = min(out_len, hlen);
                memcpy(out, w->t, len);
                out += len;
                out_len -= len;
        }

        if (hw) {
                hw_put(state.hash);
        }

        _CRYPTO_wipe(w, sizeof(*w));
        sys_free(cast(void **, &w));

        return ESUCC;
}

/*==============================================================================
  Hardware check
==============================================================================*/

//==============================================================================
/**
 * @brief  Function fills test data.
 */
//==============================================================================
static void test_pattern(u8_t *buf, size_t len, u32_t seed)
{
        for (size_t i = 0; i < len; i++) {
                seed = seed * 1103515245 + 12345;
                buf[i] = seed >> 16;
        }
}

//==============================================================================
/**
 * @brief  Function checks AES ECB and CBC of hardware (keys 128 and 256 bits).
 *
 * @param  t            test memory
 *
 * @return true when results are correct.
 */
//==============================================================================
static bool test_aes(test_t *t)
{
        bool ok = true;

        for (size_t kl = 16; ok && (kl <= 32); kl += 16) {
                t->aes.key_len = kl;
                _CRYPTO_SW__aes_expand(&t->aes);

                for (int enc = 0; ok && (enc < 2); enc++) {
                        /* ECB */
                        ecb_sw(&t->aes, enc, t->data, t->ref, 64);
                        ok = (_CRYPTO_LLD__aes(&t->aes, _CRYPTO_LLD_ECB, enc, NULL, t->data, t->out, 4) == ESUCC) &&
                                (memcmp(t->ref, t->out, 64) == 0);

                        /* CBC */
                        memcpy(t->iv2, t->iv, BLK);
                        cbc_sw(&t->aes, enc, t->iv2, t->data, t->ref, 64);
                        ok = ok &&
                                (_CRYPTO_LLD__aes(&t->aes, _CRYPTO_LLD_CBC, enc, t->iv, t->data, t->out, 4) == ESUCC) &&
                                (memcmp(t->ref, t->out, 64) == 0);
                }
        }

        return ok;
}

//==============================================================================
/**
 * @brief  Function checks AES CTR of hardware.
 *
 * @param  t            test memory
 *
 * @return true when results are correct.
 */
//==============================================================================
static bool test_ctr(test_t *t)
{
        t->aes.key_len = 16;
        _CRYPTO_SW__aes_expand(&t->aes);

        /* carry from low byte to the next one */
        memcpy(t->iv2, t->iv, BLK);
        t->iv2[15] = 0xFE;
        memcpy(t->tag1, t->iv2, BLK);

        ctr_sw(&t->aes, t->tag1, t->data, t->ref, 64);

        return (_CRYPTO_LLD__aes(&t->aes, _CRYPTO_LLD_CTR, true, t->iv2, t->data, t->out, 4) == ESUCC) &&
                (memcmp(t->ref, t->out, 64) == 0);
}

//==============================================================================
/**
 * @brief  Function checks AES GCM of hardware (encryption and decryption).
 *
 * @param  t            test memory
 *
 * @return true when results are correct.
 */
//==============================================================================
static bool test_gcm(test_t *t)
{
        gcm_t *g;
        if (sys_malloc(sizeof(gcm_t), cast(void **, &g)) != ESUCC) {
                return false;
        }

        t->aes.key_len = 16;
        _CRYPTO_SW__aes_expand(&t->aes);

        /* encryption: authenticated data of 20 bytes (padded block), 64 bytes of data */
        gcm_sw(&t->aes, g, true, t->iv, 12, &t->data[64], 16, t->data, t->ref, 64, t->tag1, NULL, 0);

        bool ok = (_CRYPTO_LLD__gcm(&t->aes, true, t->iv, &t->data[64], 16, t->data, t->out, 64, t->tag2) == ESUCC) &&
                (memcmp(t->ref, t->out, 64) == 0) && (memcmp(t->tag1, t->tag2, BLK) == 0);

        /* decryption of the cipher text: data and the same tag */
        ok = ok && (_CRYPTO_LLD__gcm(&t->aes, false, t->iv, &t->data[64], 16, t->ref, t->out, 64, t->tag2) == ESUCC) &&
                (memcmp(t->data, t->out, 64) == 0) && (memcmp(t->tag1, t->tag2, BLK) == 0);

        _CRYPTO_wipe(g, sizeof(gcm_t));
        sys_free(cast(void **, &g));

        return ok;
}

//==============================================================================
/**
 * @brief  Function checks hash and HMAC of hardware.
 *
 * @param  t            test memory
 * @param  alg          algorithm
 *
 * @return true when results are correct.
 */
//==============================================================================
static bool test_hash(test_t *t, _crypto_hash_alg_t alg)
{
        static const size_t LEN[] = {3, 64, 70};
        static const size_t KEY[] = {20, 100};
        const size_t hlen = _CRYPTO_DDI_hash_size(alg);
        bool ok = true;

        for (size_t i = 0; ok && (i < ARRAY_SIZE(LEN)); i++) {
                ok = (hash_sw(alg, NULL, 0, t->data, LEN[i], t->ref) == ESUCC) &&
                        (_CRYPTO_LLD__hash(alg, NULL, 0, t->data, LEN[i], t->out) == ESUCC) &&
                        (memcmp(t->ref, t->out, hlen) == 0);
        }

        for (size_t i = 0; ok && (i < ARRAY_SIZE(KEY)); i++) {
                ok = (hash_sw(alg, t->key, KEY[i], t->data, 50, t->ref) == ESUCC) &&
                        (_CRYPTO_LLD__hash(alg, t->key, KEY[i], t->data, 50, t->out) == ESUCC) &&
                        (memcmp(t->ref, t->out, hlen) == 0);
        }

        return ok;
}

//==============================================================================
/**
 * @brief  Function enables hardware and checks its functions (results
 *         compared with software). Executed once, at the first use.
 */
//==============================================================================
static void hw_init(void)
{
        if (state.ready) {
                return;
        }

        if ((mutex_once(&state.cryp) != ESUCC) || (mutex_once(&state.hash) != ESUCC)) {
                return;
        }

        if (sys_mutex_lock(state.cryp, _MAX_DELAY_MS) != ESUCC) {
                return;
        }

        if (sys_mutex_lock(state.hash, _MAX_DELAY_MS) != ESUCC) {
                sys_mutex_unlock(state.cryp);
                return;
        }

        if (!state.ready) {
                u32_t hw = _CRYPTO_LLD__init();
                u32_t failed = 0;

                test_t *t = NULL;
                if (hw && (sys_zalloc(sizeof(test_t), cast(void **, &t)) != ESUCC)) {
                        hw = 0;
                }

                if (hw) {
                        test_pattern(t->data, sizeof(t->data), 1);
                        test_pattern(t->key, sizeof(t->key), 2);
                        test_pattern(t->aes.key, sizeof(t->aes.key), 3);
                        test_pattern(t->iv, sizeof(t->iv), 4);

                        if ((hw & _CRYPTO_HW__AES) && !test_aes(t)) {
                                failed |= _CRYPTO_HW__AES;
                        }
                        if ((hw & _CRYPTO_HW__AES_CTR) && !test_ctr(t)) {
                                failed |= _CRYPTO_HW__AES_CTR;
                        }
                        if ((hw & _CRYPTO_HW__AES_GCM) && !test_gcm(t)) {
                                failed |= _CRYPTO_HW__AES_GCM;
                        }
                        if ((hw & _CRYPTO_HW__SHA1) && !test_hash(t, _CRYPTO_HASH__SHA1)) {
                                failed |= _CRYPTO_HW__SHA1;
                        }
                        if ((hw & _CRYPTO_HW__SHA256) && !test_hash(t, _CRYPTO_HASH__SHA256)) {
                                failed |= _CRYPTO_HW__SHA256;
                        }

                        _CRYPTO_wipe(t, sizeof(test_t));
                        sys_free(cast(void **, &t));

                        state.hw = hw & ~failed;

                        printk("CRYPTO: hardware:%s%s%s%s%s%s", (state.hw & _CRYPTO_HW__AES) ? " AES" : "",
                                (state.hw & _CRYPTO_HW__AES_CTR) ? " CTR" : "",
                                (state.hw & _CRYPTO_HW__AES_GCM) ? " GCM" : "",
                                (state.hw & _CRYPTO_HW__SHA1) ? " SHA-1" : "",
                                (state.hw & _CRYPTO_HW__SHA256) ? " SHA-256" : "", state.hw ? "" : " none");

                        if (failed) {
                                printk("CRYPTO: hardware check failed (0x%X), software used", cast(unsigned, failed));
                        }
                }

                state.ready = true;
        }

        sys_mutex_unlock(state.hash);
        sys_mutex_unlock(state.cryp);
}

//==============================================================================
/**
 * @brief  Functions done by hardware (checked at first use).
 *
 * @return Flags _CRYPTO_HW__*.
 */
//==============================================================================
u32_t _CRYPTO_DDI_get_hw(void)
{
        hw_init();
        return state.hw;
}

/*==============================================================================
  End of file
==============================================================================*/
