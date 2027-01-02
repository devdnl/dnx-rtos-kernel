/*==============================================================================
File    crypto_int.h

Author  Daniel Zorychta

Brief   CRYPTO driver: internal interfaces (software implementation, low
        level driver of hardware accelerators).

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

#ifndef _CRYPTO_INT_H_
#define _CRYPTO_INT_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "crypto_ddi.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define _CRYPTO_AES_MAX_ROUNDS 14

/* modes of _CRYPTO_LLD__aes() */
#define _CRYPTO_LLD_ECB 0
#define _CRYPTO_LLD_CBC 1
#define _CRYPTO_LLD_CTR 2

/*==============================================================================
  Exported object types
==============================================================================*/
/** AES key: key and software key schedules. */
struct _crypto_aes {
        u32_t ek[4 * (_CRYPTO_AES_MAX_ROUNDS + 1)]; /* encryption */
        u32_t dk[4 * (_CRYPTO_AES_MAX_ROUNDS + 1)]; /* decryption (equivalent inverse cipher) */
        u8_t key[32];
        u8_t key_len;
        u8_t rounds;
};

/** Software hash state. */
typedef struct {
        u32_t h[8];
        u64_t len;
        u8_t buf[_CRYPTO_HASH_BLOCK_SIZE];
        u8_t alg;
} _crypto_sw_hash_t;

/** Hash or HMAC context of multi-part data. */
struct _crypto_hash {
        _crypto_sw_hash_t ctx;   /* current hash */
        _crypto_sw_hash_t inner; /* HMAC: state after inner padded key (start of hash) */
        _crypto_sw_hash_t outer; /* HMAC: state after outer padded key */
        bool hmac;
};

/*==============================================================================
  Exported functions
==============================================================================*/
/*
 * Software AES (sw_aes.c).
 */
extern void _CRYPTO_SW__aes_expand(struct _crypto_aes *aes);
extern void _CRYPTO_SW__aes_encrypt(const struct _crypto_aes *aes, const u8_t *in, u8_t *out);
extern void _CRYPTO_SW__aes_decrypt(const struct _crypto_aes *aes, const u8_t *in, u8_t *out);

/*
 * Software SHA-1 and SHA-256 (sw_hash.c).
 */
extern void _CRYPTO_SW__hash_init(_crypto_sw_hash_t *ctx, _crypto_hash_alg_t alg);
extern void _CRYPTO_SW__hash_update(_crypto_sw_hash_t *ctx, const void *data, size_t len);
extern void _CRYPTO_SW__hash_final(_crypto_sw_hash_t *ctx, u8_t *digest);
extern void _CRYPTO_SW__hash_block(_crypto_hash_alg_t alg, u32_t *h, const u8_t *blk);

/*
 * Common functions (ddi.c).
 */
extern void _CRYPTO_wipe(void *mem, size_t len);

/*
 * Low level driver of hardware accelerators (<arch>/crypto_lld.c, noarch: no
 * hardware). Functions are called by one thread at a time (CRYP functions and
 * HASH functions separately), results are checked by the software
 * implementation at the first use.
 */

/**
 * @brief  Enable hardware.
 * @return Flags _CRYPTO_HW__* of present functions.
 */
extern u32_t _CRYPTO_LLD__init(void);

/**
 * @brief  AES of whole blocks: ECB, CBC (IV), CTR (counter, low 32 bits must
 *         not overflow in the operation).
 * @param  aes          key
 * @param  mode         _CRYPTO_LLD_ECB, _CRYPTO_LLD_CBC, _CRYPTO_LLD_CTR
 * @param  encrypt      encryption
 * @param  iv           IV or counter (not changed)
 * @param  src          source
 * @param  dst          destination
 * @param  blocks       number of blocks
 * @return One of errno value.
 */
extern int _CRYPTO_LLD__aes(const struct _crypto_aes *aes, int mode, bool encrypt, const u8_t *iv, const u8_t *src,
        u8_t *dst, size_t blocks);

/**
 * @brief  AES-GCM with IV of 12 bytes and data of whole blocks.
 * @param  aes          key
 * @param  encrypt      encryption
 * @param  iv           IV (12 bytes)
 * @param  aad          authenticated data
 * @param  aad_len      authenticated data length (any)
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (multiple of block size)
 * @param  tag          computed tag (16 bytes)
 * @return One of errno value.
 */
extern int _CRYPTO_LLD__gcm(const struct _crypto_aes *aes, bool encrypt, const u8_t *iv, const u8_t *aad,
        size_t aad_len, const u8_t *src, u8_t *dst, size_t len, u8_t *tag);

/**
 * @brief  Hash or HMAC of data (at least one byte).
 * @param  alg          algorithm
 * @param  key          HMAC key (NULL: hash)
 * @param  key_len      key length
 * @param  data         data
 * @param  len          data length
 * @param  digest       result
 * @return One of errno value.
 */
extern int _CRYPTO_LLD__hash(_crypto_hash_alg_t alg, const u8_t *key, size_t key_len, const void *data, size_t len,
        u8_t *digest);

#ifdef __cplusplus
}
#endif

#endif /* _CRYPTO_INT_H_ */
/*==============================================================================
  End of file
==============================================================================*/
