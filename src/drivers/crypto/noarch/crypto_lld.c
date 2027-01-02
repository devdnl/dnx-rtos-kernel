/*==============================================================================
File    crypto_lld.c

Author  Daniel Zorychta

Brief   CRYPTO driver: low level driver of CPUs without cryptographic
        accelerators (software implementation is used).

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

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Enable hardware.
 *
 * @return Flags _CRYPTO_HW__* of present functions (none).
 */
//==============================================================================
u32_t _CRYPTO_LLD__init(void)
{
        return 0;
}

//==============================================================================
/**
 * @brief  AES of whole blocks (not supported).
 */
//==============================================================================
int _CRYPTO_LLD__aes(const struct _crypto_aes *aes, int mode, bool encrypt, const u8_t *iv, const u8_t *src, u8_t *dst,
        size_t blocks)
{
        UNUSED_ARG7(aes, mode, encrypt, iv, src, dst, blocks);
        return ENOTSUP;
}

//==============================================================================
/**
 * @brief  AES-GCM (not supported).
 */
//==============================================================================
int _CRYPTO_LLD__gcm(const struct _crypto_aes *aes, bool encrypt, const u8_t *iv, const u8_t *aad, size_t aad_len,
        const u8_t *src, u8_t *dst, size_t len, u8_t *tag)
{
        UNUSED_ARG8(aes, encrypt, iv, aad, aad_len, src, dst, len);
        UNUSED_ARG1(tag);
        return ENOTSUP;
}

//==============================================================================
/**
 * @brief  Hash or HMAC (not supported).
 */
//==============================================================================
int _CRYPTO_LLD__hash(_crypto_hash_alg_t alg, const u8_t *key, size_t key_len, const void *data, size_t len,
        u8_t *digest)
{
        UNUSED_ARG6(alg, key, key_len, data, len, digest);
        return ENOTSUP;
}

/*==============================================================================
  End of file
==============================================================================*/
