/*==============================================================================
File    cipher.c

Author  Daniel Zorychta

Brief   Sector cipher of the CRYPT driver: AES modes of Linux dm-crypt with
        512-byte sectors (xts-plain64, xts-plain, cbc-essiv:sha256,
        cbc-plain64, cbc-plain) by functions of the CRYPTO driver.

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
#include "crypt.h"

/*==============================================================================
  Local macros
==============================================================================*/

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/
static const struct {
        const char *name;
        crypt_mode_t mode;
} MODES[] = {
        {"xts-plain64", CRYPT_MODE__XTS_PLAIN64},
        {"xts-plain", CRYPT_MODE__XTS_PLAIN},
        {"cbc-essiv:sha256", CRYPT_MODE__CBC_ESSIV_SHA256},
        {"cbc-plain64", CRYPT_MODE__CBC_PLAIN64},
        {"cbc-plain", CRYPT_MODE__CBC_PLAIN},
};

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function returns true if mode is XTS.
 *
 * @param  mode         mode
 *
 * @return XTS mode.
 */
//==============================================================================
static inline bool is_xts(crypt_mode_t mode)
{
        return (mode == CRYPT_MODE__XTS_PLAIN64) || (mode == CRYPT_MODE__XTS_PLAIN);
}

//==============================================================================
/**
 * @brief  Function returns size of sector number in IV (plain: 32 bits,
 *         plain64 and ESSIV: 64 bits).
 *
 * @param  mode         mode
 *
 * @return Size [bytes].
 */
//==============================================================================
static inline size_t iv_size(crypt_mode_t mode)
{
        return ((mode == CRYPT_MODE__XTS_PLAIN) || (mode == CRYPT_MODE__CBC_PLAIN)) ? 4 : 8;
}

//==============================================================================
/**
 * @brief  Function returns hash algorithm of name (cryptsetup hash names).
 *
 * @param  name         name ("sha1", "sha256")
 * @param  alg          algorithm
 *
 * @return One of errno value (ENOTSUP: not supported).
 */
//==============================================================================
int _CRYPT_HASH__get_alg(const char *name, _crypto_hash_alg_t *alg)
{
        if (isstreq(name, "sha256")) {
                *alg = _CRYPTO_HASH__SHA256;
        } else if (isstreq(name, "sha1")) {
                *alg = _CRYPTO_HASH__SHA1;
        } else {
                return ENOTSUP;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function returns sector cipher mode of cipher specification
 *         (cryptsetup: cipher name and mode) and checks key size.
 *
 * @param  name         cipher name ("aes")
 * @param  mode         cipher mode (e.g. "xts-plain64")
 * @param  key_bytes    volume key size [bytes]
 * @param  out          mode
 *
 * @return One of errno value (ENOTSUP: cipher not supported, EINVAL: key size
 *         not valid for cipher).
 */
//==============================================================================
int _CRYPT_CIPHER__get_mode(const char *name, const char *mode, size_t key_bytes, crypt_mode_t *out)
{
        if (!isstreq(name, "aes")) {
                return ENOTSUP;
        }

        for (size_t i = 0; i < ARRAY_SIZE(MODES); i++) {
                if (isstreq(mode, MODES[i].name)) {
                        size_t aes_key = is_xts(MODES[i].mode) ? (key_bytes / 2) : key_bytes;

                        if ((is_xts(MODES[i].mode) && (key_bytes % 2)) ||
                                ((aes_key != 16) && (aes_key != 24) && (aes_key != 32))) {
                                return EINVAL;
                        }

                        *out = MODES[i].mode;
                        return ESUCC;
                }
        }

        return ENOTSUP;
}

//==============================================================================
/**
 * @brief  Function initializes sector cipher.
 *
 * @param  c            sector cipher (zeros or initialized)
 * @param  mode         mode
 * @param  key          volume key
 * @param  key_bytes    volume key size
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPT_CIPHER__init(crypt_cipher_t *c, crypt_mode_t mode, const u8_t *key, size_t key_bytes)
{
        int err;

        /* keys of previous initialization (structure initialized by zeros) */
        _CRYPT_CIPHER__deinit(c);
        c->mode = mode;

        if (is_xts(mode)) {
                size_t half = key_bytes / 2;
                err = _CRYPTO_DDI_aes_create(&c->key, key, half);
                if (!err) {
                        err = _CRYPTO_DDI_aes_create(&c->iv, &key[half], half);
                }
        } else {
                err = _CRYPTO_DDI_aes_create(&c->key, key, key_bytes);

                if (!err && (mode == CRYPT_MODE__CBC_ESSIV_SHA256)) {
                        u8_t salt[32];
                        err = _CRYPTO_DDI_hash(_CRYPTO_HASH__SHA256, NULL, 0, key, key_bytes, salt);
                        if (!err) {
                                err = _CRYPTO_DDI_aes_create(&c->iv, salt, sizeof(salt));
                        }
                        _CRYPT_wipe(salt, sizeof(salt));
                }
        }

        if (err) {
                _CRYPT_CIPHER__deinit(c);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function releases keys of sector cipher (memory is wiped).
 *
 * @param  c            sector cipher
 */
//==============================================================================
void _CRYPT_CIPHER__deinit(crypt_cipher_t *c)
{
        _CRYPTO_DDI_aes_destroy(&c->key);
        _CRYPTO_DDI_aes_destroy(&c->iv);
}

//==============================================================================
/**
 * @brief  Function encrypts or decrypts sectors in place.
 *
 * @param  c            sector cipher
 * @param  encrypt      encryption (true) or decryption (false)
 * @param  data         data (any alignment)
 * @param  sectors      number of sectors
 * @param  sector       number of first sector (IV)
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPT_CIPHER__crypt(const crypt_cipher_t *c, bool encrypt, u8_t *data, size_t sectors, u64_t sector)
{
        if (is_xts(c->mode)) {
                return _CRYPTO_DDI_aes_xts(c->key, c->iv, encrypt, data, sectors, CRYPT_SECTOR_SIZE, sector,
                        iv_size(c->mode));
        }

        int err = ESUCC;

        for (; !err && sectors; sectors--, sector++, data += CRYPT_SECTOR_SIZE) {
                u8_t iv[_CRYPTO_AES_BLOCK_SIZE];
                memset(iv, 0, sizeof(iv));

                for (size_t i = 0; i < iv_size(c->mode); i++) {
                        iv[i] = sector >> (8 * i);
                }

                if (c->mode == CRYPT_MODE__CBC_ESSIV_SHA256) {
                        err = _CRYPTO_DDI_aes_ecb(c->iv, true, iv, iv, sizeof(iv));
                }

                if (!err) {
                        err = _CRYPTO_DDI_aes_cbc(c->key, encrypt, iv, data, data, CRYPT_SECTOR_SIZE);
                }
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
