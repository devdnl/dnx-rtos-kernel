/*==============================================================================
File    crypto_ddi.h

Author  Daniel Zorychta

Brief   Cryptographic functions for drivers (CRYPTO driver interface): AES
        (ECB, CBC, CTR, XTS, GCM), SHA-1, SHA-256, HMAC, PBKDF2. Hardware
        accelerators are used when present (otherwise software).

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

/*
 * Functions can be used without instance of the CRYPTO driver (/dev/crypto
 * node is for applications). Functions return errno value (ESUCC on success);
 * drivers of drvset partition get ENODEV when the kernel is built without the
 * CRYPTO driver. Buffers can have any alignment, source and destination can
 * be the same buffer (in place).
 */

#ifndef _CRYPTO_DDI_H_
#define _CRYPTO_DDI_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define _CRYPTO_AES_BLOCK_SIZE  16
#define _CRYPTO_HASH_MAX_SIZE   32
#define _CRYPTO_HASH_BLOCK_SIZE 64
#define _CRYPTO_GCM_TAG_SIZE    16

/* hardware functions (_CRYPTO_DDI_get_hw()) */
#define _CRYPTO_HW__AES     (1 << 0) /* AES ECB, CBC (XTS by ECB) */
#define _CRYPTO_HW__AES_CTR (1 << 1)
#define _CRYPTO_HW__AES_GCM (1 << 2)
#define _CRYPTO_HW__SHA1    (1 << 3) /* SHA-1 and HMAC-SHA1 */
#define _CRYPTO_HW__SHA256  (1 << 4) /* SHA-256 and HMAC-SHA256 */

/*==============================================================================
  Exported object types
==============================================================================*/
/** Hash algorithms. */
typedef enum {
        _CRYPTO_HASH__SHA1,
        _CRYPTO_HASH__SHA256,
} _crypto_hash_alg_t;

/** AES key (key schedules; opaque). */
typedef struct _crypto_aes _crypto_aes_t;

/** Hash or HMAC context of multi-part data (opaque). */
typedef struct _crypto_hash _crypto_hash_t;

/*==============================================================================
  Exported functions
==============================================================================*/
/**
 * @brief  Create AES key.
 * @param  aes          key object
 * @param  key          key
 * @param  key_len      key length: 16, 24 or 32 bytes
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_aes_create(_crypto_aes_t **aes, const u8_t *key, size_t key_len);

/**
 * @brief  Destroy AES key (memory is wiped).
 * @param  aes          key object (set to NULL)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_aes_destroy(_crypto_aes_t **aes);

/**
 * @brief  AES in ECB mode.
 * @param  aes          key
 * @param  encrypt      encryption (true) or decryption
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (multiple of block size)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_aes_ecb(_crypto_aes_t *aes, bool encrypt, const u8_t *src, u8_t *dst, size_t len);

/**
 * @brief  AES in CBC mode.
 * @param  aes          key
 * @param  encrypt      encryption (true) or decryption
 * @param  iv           initialization vector (16 bytes), IV of next block on return
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (multiple of block size)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_aes_cbc(_crypto_aes_t *aes, bool encrypt, u8_t *iv, const u8_t *src, u8_t *dst, size_t len);

/**
 * @brief  AES in CTR mode (128-bit counter, big endian).
 * @param  aes          key
 * @param  ctr          counter block (16 bytes), counter of next block on return
 *                      (the last partial block uses one counter)
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (any)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_aes_ctr(_crypto_aes_t *aes, u8_t *ctr, const u8_t *src, u8_t *dst, size_t len);

/**
 * @brief  AES in XTS mode of data units (in place), tweak of unit is its
 *         number (little endian, iv_size bytes, other bytes zero; dm-crypt
 *         plain64: 8, plain: 4).
 * @param  key1         data key
 * @param  key2         tweak key
 * @param  encrypt      encryption (true) or decryption
 * @param  data         data
 * @param  units        number of units
 * @param  unit_size    unit size (multiple of block size)
 * @param  unit         number of first unit
 * @param  iv_size      size of unit number in tweak (1..8)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_aes_xts(_crypto_aes_t *key1, _crypto_aes_t *key2, bool encrypt, u8_t *data, size_t units,
        size_t unit_size, u64_t unit, size_t iv_size);

/**
 * @brief  AES in GCM mode.
 * @param  aes          key
 * @param  encrypt      encryption (true) or decryption
 * @param  iv           initialization vector
 * @param  iv_len       initialization vector length (12 recommended)
 * @param  aad          additional authenticated data (or NULL)
 * @param  aad_len      length of authenticated data
 * @param  src          source
 * @param  dst          destination
 * @param  len          length (any)
 * @param  tag          tag: encryption output, decryption input
 * @param  tag_len      tag length (4..16)
 * @return One of errno value (EACCES: decryption, tag not valid).
 */
extern int _CRYPTO_DDI_aes_gcm(_crypto_aes_t *aes, bool encrypt, const u8_t *iv, size_t iv_len, const u8_t *aad,
        size_t aad_len, const u8_t *src, u8_t *dst, size_t len, u8_t *tag, size_t tag_len);

/**
 * @brief  Digest size of hash algorithm.
 * @param  alg          algorithm
 * @return Digest size [bytes] (0: not supported).
 */
extern size_t _CRYPTO_DDI_hash_size(_crypto_hash_alg_t alg);

/**
 * @brief  Hash or HMAC of data in one part.
 * @param  alg          algorithm
 * @param  key          HMAC key (NULL: hash)
 * @param  key_len      HMAC key length
 * @param  data         data
 * @param  len          data length
 * @param  digest       result (digest size)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_hash(_crypto_hash_alg_t alg, const u8_t *key, size_t key_len, const void *data, size_t len,
        u8_t *digest);

/**
 * @brief  Create hash or HMAC context of multi-part data (software).
 * @param  ctx          context
 * @param  alg          algorithm
 * @param  key          HMAC key (NULL: hash)
 * @param  key_len      HMAC key length
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_hash_create(_crypto_hash_t **ctx, _crypto_hash_alg_t alg, const u8_t *key, size_t key_len);

/**
 * @brief  Destroy hash context (memory is wiped).
 * @param  ctx          context (set to NULL)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_hash_destroy(_crypto_hash_t **ctx);

/**
 * @brief  Start new hash of context (key of HMAC is kept).
 * @param  ctx          context
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_hash_reset(_crypto_hash_t *ctx);

/**
 * @brief  Add data to hash.
 * @param  ctx          context
 * @param  data         data
 * @param  len          data length
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_hash_update(_crypto_hash_t *ctx, const void *data, size_t len);

/**
 * @brief  Finish hash (context is reset).
 * @param  ctx          context
 * @param  digest       result (digest size)
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_hash_final(_crypto_hash_t *ctx, u8_t *digest);

/**
 * @brief  Key derivation by PBKDF2 with HMAC.
 * @param  alg          hash algorithm
 * @param  pass         password
 * @param  pass_len     password length
 * @param  salt         salt
 * @param  salt_len     salt length
 * @param  iterations   number of iterations (at least 1)
 * @param  out          derived key
 * @param  out_len      derived key length
 * @return One of errno value.
 */
extern int _CRYPTO_DDI_pbkdf2(_crypto_hash_alg_t alg, const void *pass, size_t pass_len, const u8_t *salt,
        size_t salt_len, u32_t iterations, u8_t *out, size_t out_len);

/**
 * @brief  Functions done by hardware (checked at first use).
 * @return Flags _CRYPTO_HW__*.
 */
extern u32_t _CRYPTO_DDI_get_hw(void);

#ifdef __cplusplus
}
#endif

#endif /* _CRYPTO_DDI_H_ */
/*==============================================================================
  End of file
==============================================================================*/
