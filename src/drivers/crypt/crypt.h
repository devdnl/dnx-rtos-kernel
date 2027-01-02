/*==============================================================================
File    crypt.h

Author  Daniel Zorychta

Brief   Block device encryption: internal interfaces (sector cipher, LUKS1).
        Cryptographic functions of the CRYPTO driver (crypto_ddi.h).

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

#ifndef _CRYPT_H_
#define _CRYPT_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "crypt_ioctl.h"
#include "crypto_ddi.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define CRYPT_SECTOR_SIZE    512
#define CRYPT_MAX_KEY_BYTES  64 /* volume key: AES-256 in XTS mode */
#define CRYPT_MAX_PASSPHRASE 8192

/*==============================================================================
  Exported object types
==============================================================================*/
/** Sector encryption modes (dm-crypt cipher modes of AES). */
typedef enum {
        CRYPT_MODE__XTS_PLAIN64,
        CRYPT_MODE__XTS_PLAIN,
        CRYPT_MODE__CBC_ESSIV_SHA256,
        CRYPT_MODE__CBC_PLAIN64,
        CRYPT_MODE__CBC_PLAIN,
} crypt_mode_t;

/** Sector cipher (dm-crypt compatible, 512-byte sectors), keys of CRYPTO driver. */
typedef struct {
        _crypto_aes_t *key; /* data key (XTS: first half of the key) */
        _crypto_aes_t *iv;  /* XTS: tweak key (second half), ESSIV: hash of the key */
        u8_t mode;          /* crypt_mode_t */
} crypt_cipher_t;

/*==============================================================================
  Exported functions
==============================================================================*/
/*
 * Sector cipher (cipher.c).
 */
extern int _CRYPT_CIPHER__get_mode(const char *name, const char *mode, size_t key_bytes, crypt_mode_t *out);
extern int _CRYPT_CIPHER__init(crypt_cipher_t *c, crypt_mode_t mode, const u8_t *key, size_t key_bytes);
extern void _CRYPT_CIPHER__deinit(crypt_cipher_t *c);
extern int _CRYPT_CIPHER__crypt(const crypt_cipher_t *c, bool encrypt, u8_t *data, size_t sectors, u64_t sector);
extern int _CRYPT_HASH__get_alg(const char *name, _crypto_hash_alg_t *alg);

/*
 * Common functions (crypt.c).
 */
extern void _CRYPT_wipe(void *mem, size_t len);

/*
 * LUKS1 (luks1.c). Operations use work buffer (size: multiple of sector, at
 * least one sector), random data are read from file.
 */
typedef struct {
        kfile_t *dev;    /* device (whole volume) */
        u8_t *buf;       /* work buffer */
        size_t buf_size; /* work buffer size */
        const char *random;
} crypt_luks1_io_t;

typedef struct {
        crypt_mode_t mode;
        u32_t key_bytes;
        u32_t payload; /* data offset [sectors] */
        u8_t key[CRYPT_MAX_KEY_BYTES];
        int slot;
} crypt_luks1_volume_t;

extern int _CRYPT_LUKS1__open(const crypt_luks1_io_t *io, const void *pass, size_t pass_len, int slot,
        crypt_luks1_volume_t *vol);
extern int _CRYPT_LUKS1__format(const crypt_luks1_io_t *io, const CRYPT_format_t *fmt);
extern int _CRYPT_LUKS1__add_key(const crypt_luks1_io_t *io, CRYPT_add_key_t *add);
extern int _CRYPT_LUKS1__kill_slot(const crypt_luks1_io_t *io, const CRYPT_key_t *key);
extern int _CRYPT_LUKS1__info(const crypt_luks1_io_t *io, CRYPT_info_t *info);

#ifdef __cplusplus
}
#endif

#endif /* _CRYPT_H_ */
/*==============================================================================
  End of file
==============================================================================*/
