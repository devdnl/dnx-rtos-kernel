/*==============================================================================
File    crypto_lld.c

Author  Daniel Zorychta

Brief   CRYPTO driver: cryptographic processor (CRYP: AES ECB, CBC, CTR, GCM)
        and hash processor (HASH: SHA-1, SHA-256, HMAC) of STM32F4, STM32F7
        and STM32H7 (CPUs which have them). Data are written by the CPU
        (polling), 8-bit data type (bytes in memory order).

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
#include "../crypto_int.h"

#if defined(ARCH_stm32f4)
#include "stm32f4/stm32f4xx.h"
#elif defined(ARCH_stm32f7)
#include "stm32f7/stm32f7xx.h"
#elif defined(ARCH_stm32h7)
#include "stm32h7/stm32h7xx.h"
#endif

/*==============================================================================
  Local macros
==============================================================================*/
#define TIMEOUT_MS 10

/* STM32F4 device headers: data input register named DR, GCM mode as ALGOMODE_3 */
#if defined(CRYP) && defined(ARCH_stm32f4)
#define CRYP_DIN CRYP->DR
#elif defined(CRYP)
#define CRYP_DIN CRYP->DIN
#endif

#if defined(CRYP) && !defined(CRYP_CR_ALGOMODE_AES_GCM)
#define CRYP_CR_ALGOMODE_AES_GCM CRYP_CR_ALGOMODE_3
#endif
#define WORDS_BLOCK 4

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

#if defined(CRYP) || defined(HASH)
//==============================================================================
/**
 * @brief  Function reads word of memory (any alignment, memory order).
 */
//==============================================================================
static inline u32_t rd32(const u8_t *p)
{
        u32_t w;
        memcpy(&w, p, sizeof(w));
        return w;
}

//==============================================================================
/**
 * @brief  Function writes word to memory (any alignment, memory order).
 */
//==============================================================================
static inline void wr32(u8_t *p, u32_t w)
{
        memcpy(p, &w, sizeof(w));
}

//==============================================================================
/**
 * @brief  Function reads big-endian word.
 */
//==============================================================================
static inline u32_t be32(const u8_t *p)
{
        return __REV(rd32(p));
}

//==============================================================================
/**
 * @brief  Function waits for bits of register.
 *
 * @param  reg          register
 * @param  mask         bits
 * @param  set          wait for set bits (true) or cleared bits (false)
 *
 * @return true on success, false on timeout.
 */
//==============================================================================
static bool wait_bits(volatile u32_t *reg, u32_t mask, bool set)
{
        clock_t tref = sys_get_uptime_ms();
        u32_t n = 0;

        while (((*reg & mask) == mask) != set) {
                if (((++n & 0xFF) == 0) && sys_is_time_expired(tref, TIMEOUT_MS)) {
                        return ((*reg & mask) == mask) == set;
                }
        }

        return true;
}
#endif

//==============================================================================
/**
 * @brief  Enable hardware.
 *
 * @return Flags _CRYPTO_HW__* of present functions.
 */
//==============================================================================
u32_t _CRYPTO_LLD__init(void)
{
        u32_t hw = 0;

#if defined(CRYP)
        SET_BIT(RCC->AHB2ENR, RCC_AHB2ENR_CRYPEN);
        (void)READ_BIT(RCC->AHB2ENR, RCC_AHB2ENR_CRYPEN);
        SET_BIT(RCC->AHB2RSTR, RCC_AHB2RSTR_CRYPRST);
        CLEAR_BIT(RCC->AHB2RSTR, RCC_AHB2RSTR_CRYPRST);
        hw |= _CRYPTO_HW__AES | _CRYPTO_HW__AES_CTR;
#if !defined(STM32F415xx) && !defined(STM32F417xx)
        hw |= _CRYPTO_HW__AES_GCM; /* first CRYP version (F415/F417) has no GCM */
#endif
#endif

#if defined(HASH)
        SET_BIT(RCC->AHB2ENR, RCC_AHB2ENR_HASHEN);
        (void)READ_BIT(RCC->AHB2ENR, RCC_AHB2ENR_HASHEN);
        SET_BIT(RCC->AHB2RSTR, RCC_AHB2RSTR_HASHRST);
        CLEAR_BIT(RCC->AHB2RSTR, RCC_AHB2RSTR_HASHRST);
        hw |= _CRYPTO_HW__SHA1;
#if !defined(STM32F415xx) && !defined(STM32F417xx)
        hw |= _CRYPTO_HW__SHA256; /* first HASH version (F415/F417) has no SHA-256 */
#endif
#endif

        return hw;
}

#if defined(CRYP)
//==============================================================================
/**
 * @brief  Function writes key registers (CRYP disabled).
 *
 * @param  aes          key
 *
 * @return Key size bits of CR register.
 */
//==============================================================================
static u32_t cryp_key(const struct _crypto_aes *aes)
{
        const u8_t *k = aes->key;

        switch (aes->key_len) {
        case 32:
                CRYP->K0LR = be32(&k[0]);
                CRYP->K0RR = be32(&k[4]);
                k += 8;
                /* fall through */
        case 24:
                CRYP->K1LR = be32(&k[0]);
                CRYP->K1RR = be32(&k[4]);
                k += 8;
                /* fall through */
        default:
                CRYP->K2LR = be32(&k[0]);
                CRYP->K2RR = be32(&k[4]);
                CRYP->K3LR = be32(&k[8]);
                CRYP->K3RR = be32(&k[12]);
                break;
        }

        return (aes->key_len == 32) ? CRYP_CR_KEYSIZE_1 : ((aes->key_len == 24) ? CRYP_CR_KEYSIZE_0 : 0);
}

//==============================================================================
/**
 * @brief  Function writes IV registers (CRYP disabled).
 *
 * @param  iv           IV (16 bytes)
 */
//==============================================================================
static void cryp_iv(const u8_t *iv)
{
        CRYP->IV0LR = be32(&iv[0]);
        CRYP->IV0RR = be32(&iv[4]);
        CRYP->IV1LR = be32(&iv[8]);
        CRYP->IV1RR = be32(&iv[12]);
}

//==============================================================================
/**
 * @brief  Function writes block to input FIFO.
 *
 * @param  blk          block
 *
 * @return true on success, false on timeout.
 */
//==============================================================================
static bool cryp_write(const u8_t *blk)
{
        if (!wait_bits(&CRYP->SR, CRYP_SR_IFEM, true)) {
                return false;
        }

        for (int i = 0; i < WORDS_BLOCK; i++) {
                CRYP_DIN = rd32(&blk[4 * i]);
        }

        return true;
}

//==============================================================================
/**
 * @brief  Function reads block of output FIFO.
 *
 * @param  blk          block
 *
 * @return true on success, false on timeout.
 */
//==============================================================================
static bool cryp_read(u8_t *blk)
{
        for (int i = 0; i < WORDS_BLOCK; i++) {
                if (!wait_bits(&CRYP->SR, CRYP_SR_OFNE, true)) {
                        return false;
                }
                wr32(&blk[4 * i], CRYP->DOUT);
        }

        return true;
}

//==============================================================================
/**
 * @brief  Function processes blocks (CRYP enabled): block is written, the
 *         next block is written before the result is read (input FIFO has two
 *         blocks).
 *
 * @param  src          source
 * @param  dst          destination
 * @param  blocks       number of blocks
 *
 * @return true on success, false on timeout.
 */
//==============================================================================
static bool cryp_blocks(const u8_t *src, u8_t *dst, size_t blocks)
{
        u8_t last[_CRYPTO_AES_BLOCK_SIZE];

        for (size_t i = 0; i < blocks; i++) {
                if (!cryp_write(&src[i * _CRYPTO_AES_BLOCK_SIZE])) {
                        return false;
                }

                /* in place: next source block is read before the result is written */
                if (i > 0) {
                        if (!cryp_read(last)) {
                                return false;
                        }
                        memcpy(&dst[(i - 1) * _CRYPTO_AES_BLOCK_SIZE], last, sizeof(last));
                }
        }

        bool ok = (blocks == 0) || cryp_read(&dst[(blocks - 1) * _CRYPTO_AES_BLOCK_SIZE]);

        return ok && wait_bits(&CRYP->SR, CRYP_SR_BUSY, false);
}

//==============================================================================
/**
 * @brief  Function disables CRYP and flushes FIFOs.
 */
//==============================================================================
static void cryp_stop(void)
{
        CRYP->CR = 0;
        CRYP->CR = CRYP_CR_FFLUSH;
        CRYP->CR = 0;
}
#endif

//==============================================================================
/**
 * @brief  AES of whole blocks: ECB, CBC, CTR.
 *
 * @param  aes          key
 * @param  mode         _CRYPTO_LLD_ECB, _CRYPTO_LLD_CBC, _CRYPTO_LLD_CTR
 * @param  encrypt      encryption
 * @param  iv           IV or counter
 * @param  src          source
 * @param  dst          destination
 * @param  blocks       number of blocks
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_LLD__aes(const struct _crypto_aes *aes, int mode, bool encrypt, const u8_t *iv, const u8_t *src, u8_t *dst,
        size_t blocks)
{
#if defined(CRYP)
        static const u32_t ALGO[] = {
                [_CRYPTO_LLD_ECB] = CRYP_CR_ALGOMODE_AES_ECB,
                [_CRYPTO_LLD_CBC] = CRYP_CR_ALGOMODE_AES_CBC,
                [_CRYPTO_LLD_CTR] = CRYP_CR_ALGOMODE_AES_CTR,
        };

        if ((mode < _CRYPTO_LLD_ECB) || (mode > _CRYPTO_LLD_CTR) || ((mode != _CRYPTO_LLD_ECB) && !iv)) {
                return EINVAL;
        }

        bool ok = true;

        cryp_stop();

        u32_t cr = cryp_key(aes) | CRYP_CR_DATATYPE_1;

        /* decryption of ECB and CBC: key preparation */
        bool dir = !encrypt && (mode != _CRYPTO_LLD_CTR);
        if (dir) {
                CRYP->CR = cr | CRYP_CR_ALGOMODE_AES_KEY | CRYP_CR_ALGODIR;
                CRYP->CR = cr | CRYP_CR_ALGOMODE_AES_KEY | CRYP_CR_ALGODIR | CRYP_CR_CRYPEN;
                ok = wait_bits(&CRYP->SR, CRYP_SR_BUSY, false);
                CRYP->CR = cr;
                cr |= CRYP_CR_ALGODIR;
        }

        if (ok) {
                if (mode != _CRYPTO_LLD_ECB) {
                        cryp_iv(iv);
                }

                cr |= ALGO[mode];
                CRYP->CR = cr;
                CRYP->CR = cr | CRYP_CR_FFLUSH;
                CRYP->CR = cr | CRYP_CR_CRYPEN;

                ok = cryp_blocks(src, dst, blocks);
        }

        cryp_stop();

        return ok ? ESUCC : ETIME;
#else
        UNUSED_ARG7(aes, mode, encrypt, iv, src, dst, blocks);
        return ENOTSUP;
#endif
}

//==============================================================================
/**
 * @brief  AES-GCM with IV of 12 bytes and data of whole blocks.
 *
 * @param  aes          key
 * @param  encrypt      encryption
 * @param  iv           IV (12 bytes)
 * @param  aad          authenticated data
 * @param  aad_len      authenticated data length (any)
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (multiple of block size)
 * @param  tag          computed tag (16 bytes)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_LLD__gcm(const struct _crypto_aes *aes, bool encrypt, const u8_t *iv, const u8_t *aad, size_t aad_len,
        const u8_t *src, u8_t *dst, size_t len, u8_t *tag)
{
#if defined(CRYP)
        u8_t blk[_CRYPTO_AES_BLOCK_SIZE];
        bool ok = true;

        cryp_stop();

        u32_t cr = cryp_key(aes) | CRYP_CR_DATATYPE_1 | CRYP_CR_ALGOMODE_AES_GCM | (encrypt ? 0 : CRYP_CR_ALGODIR);

        /* counter of the first block of data: IV || 2 (J0 + 1) */
        memcpy(blk, iv, 12);
        blk[12] = 0;
        blk[13] = 0;
        blk[14] = 0;
        blk[15] = 2;
        cryp_iv(blk);

        /* init phase: hash key, CRYPEN is cleared at the end */
        CRYP->CR = cr;
        CRYP->CR = cr | CRYP_CR_FFLUSH;
        CRYP->CR = cr | CRYP_CR_CRYPEN;
        ok = wait_bits(&CRYP->CR, CRYP_CR_CRYPEN, false);

        /* header phase: authenticated data, the last block padded by zeros */
        if (ok && aad_len) {
                CRYP->CR = cr | CRYP_CR_GCM_CCMPH_0;
                CRYP->CR = cr | CRYP_CR_GCM_CCMPH_0 | CRYP_CR_CRYPEN;

                for (size_t pos = 0; ok && (pos < aad_len); pos += _CRYPTO_AES_BLOCK_SIZE) {
                        size_t n = min(aad_len - pos, cast(size_t, _CRYPTO_AES_BLOCK_SIZE));
                        memset(blk, 0, sizeof(blk));
                        memcpy(blk, &aad[pos], n);
                        ok = cryp_write(blk);
                }

                ok = ok && wait_bits(&CRYP->SR, CRYP_SR_IFEM, true) && wait_bits(&CRYP->SR, CRYP_SR_BUSY, false);
        }

        /* payload phase */
        if (ok) {
                CRYP->CR = cr | CRYP_CR_GCM_CCMPH_1;
                CRYP->CR = cr | CRYP_CR_GCM_CCMPH_1 | CRYP_CR_CRYPEN;
                ok = cryp_blocks(src, dst, len / _CRYPTO_AES_BLOCK_SIZE);
        }

        /* final phase (ALGODIR 0): lengths in bits (64-bit big endian), tag */
        if (ok) {
                cr &= ~CRYP_CR_ALGODIR;
                CRYP->CR = cr | CRYP_CR_GCM_CCMPH_0 | CRYP_CR_GCM_CCMPH_1;
                CRYP->CR = cr | CRYP_CR_GCM_CCMPH_0 | CRYP_CR_GCM_CCMPH_1 | CRYP_CR_CRYPEN;

                u64_t abits = cast(u64_t, aad_len) * 8;
                u64_t pbits = cast(u64_t, len) * 8;
                CRYP_DIN = __REV(cast(u32_t, abits >> 32));
                CRYP_DIN = __REV(cast(u32_t, abits));
                CRYP_DIN = __REV(cast(u32_t, pbits >> 32));
                CRYP_DIN = __REV(cast(u32_t, pbits));

                ok = cryp_read(tag);
        }

        cryp_stop();
        memset(blk, 0, sizeof(blk));

        return ok ? ESUCC : ETIME;
#else
        UNUSED_ARG8(aes, encrypt, iv, aad, aad_len, src, dst, len);
        UNUSED_ARG1(tag);
        return ENOTSUP;
#endif
}

#if defined(HASH)
//==============================================================================
/**
 * @brief  Function writes message (key or data) and starts digest
 *         calculation.
 *
 * @param  buf          message
 * @param  len          message length
 */
//==============================================================================
static void hash_message(const u8_t *buf, size_t len)
{
        const u32_t nblw = (len % 4) * 8;

        HASH->STR = nblw;

        size_t i = 0;
        for (; (i + 4) <= len; i += 4) {
                HASH->DIN = rd32(&buf[i]);
        }

        if (len % 4) {
                u32_t w = 0;
                memcpy(&w, &buf[i], len % 4);
                HASH->DIN = w;
        }

        HASH->STR = nblw | HASH_STR_DCAL;
}
#endif

//==============================================================================
/**
 * @brief  Hash or HMAC of data (at least one byte).
 *
 * @param  alg          algorithm
 * @param  key          HMAC key (NULL: hash)
 * @param  key_len      key length
 * @param  data         data
 * @param  len          data length
 * @param  digest       result
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPTO_LLD__hash(_crypto_hash_alg_t alg, const u8_t *key, size_t key_len, const void *data, size_t len,
        u8_t *digest)
{
#if defined(HASH)
        u32_t cr = HASH_CR_DATATYPE_1;

        if (alg == _CRYPTO_HASH__SHA256) {
                cr |= HASH_CR_ALGO_1 | HASH_CR_ALGO_0;
        } else if (alg != _CRYPTO_HASH__SHA1) {
                return EINVAL;
        }

        if (key) {
                cr |= HASH_CR_MODE;
                if (key_len > _CRYPTO_HASH_BLOCK_SIZE) {
                        cr |= HASH_CR_LKEY;
                }
        }

        HASH->CR = cr;
        HASH->CR = cr | HASH_CR_INIT;

        bool ok = true;

        /* HMAC: inner key, data, outer key */
        if (key) {
                hash_message(key, key_len);
                ok = wait_bits(&HASH->SR, HASH_SR_BUSY, false);
        }

        if (ok) {
                hash_message(data, len);
                ok = wait_bits(&HASH->SR, HASH_SR_BUSY, false);
        }

        if (ok && key) {
                hash_message(key, key_len);
                ok = wait_bits(&HASH->SR, HASH_SR_BUSY, false);
        }

        ok = ok && wait_bits(&HASH->SR, HASH_SR_DCIS, true);

        if (ok) {
                if (alg == _CRYPTO_HASH__SHA1) {
                        for (int i = 0; i < 5; i++) {
                                wr32(&digest[4 * i], __REV(HASH->HR[i]));
                        }
                } else {
                        for (int i = 0; i < 8; i++) {
                                wr32(&digest[4 * i], __REV(HASH_DIGEST->HR[i]));
                        }
                }
        }

        return ok ? ESUCC : ETIME;
#else
        UNUSED_ARG6(alg, key, key_len, data, len, digest);
        return ENOTSUP;
#endif
}

/*==============================================================================
  End of file
==============================================================================*/
