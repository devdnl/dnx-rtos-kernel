/*==============================================================================
File    crypto_ioctl.h

Author  Daniel Zorychta

Brief   Cryptographic functions for applications (/dev/crypto, cryptodev API).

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

/**
@defgroup drv-crypto CRYPTO Driver

\section drv-crypto-desc Description
Driver gives applications access to cryptographic functions of the kernel by
the API of cryptodev (OpenBSD /dev/crypto, cryptodev-linux): sessions of
algorithm and key (@ref CIOCGSESSION), operations of session (@ref CIOCCRYPT,
@ref CIOCAUTHCRYPT), end of session (@ref CIOCFSESSION). Programs written for
cryptodev-linux (e.g. devcrypto engine of OpenSSL) are source compatible:
header `<crypto/cryptodev.h>` of libc.

The same functions are used by other drivers (e.g. CRYPT, encrypted block
devices) by the driver interface `crypto_ddi.h`.

Algorithms:
\li `CRYPTO_AES_ECB`, `CRYPTO_AES_CBC`, `CRYPTO_AES_CTR` (128-bit counter, big
    endian), key 16, 24 or 32 bytes, @ref CIOCCRYPT,
\li `CRYPTO_AES_GCM` (tag 4..16 bytes, IV 12 bytes or other length),
    @ref CIOCAUTHCRYPT,
\li `CRYPTO_SHA1`, `CRYPTO_SHA2_256` (hash), `CRYPTO_SHA1_HMAC`,
    `CRYPTO_SHA2_256_HMAC` (key up to 512 bytes), @ref CIOCCRYPT with field
    `mac` (result), multi-part data with `COP_FLAG_UPDATE` and `COP_FLAG_FINAL`.

Session uses one algorithm (`cipher` or `mac`, combined sessions are not
supported). Session belongs to the process which created it, sessions of
finished processes are released by the driver.

Hardware accelerators of the CPU are used when present (STM32F4/F7/H7 CRYP
and HASH): each function is checked at the first use (results compared with
software implementation), functions of failed checks and functions busy by
other operation use the software implementation. Session information
(@ref CIOCGSESSINFO) shows the implementation (driver name `-stm32` and flag
`SIOP_FLAG_KERNEL_DRIVER_ONLY` for hardware, `-dnx` for software).

\section drv-crypto-sup-arch Supported architectures
\li noarch (software), hardware: stm32f4, stm32f7, stm32h7 (CPUs with CRYP
    and HASH)

\section drv-crypto-ddesc Details
\subsection drv-crypto-ddesc-num Meaning of major and minor numbers
Only major 0 and minor 0 are used.

\subsection drv-crypto-ddesc-init Driver initialization
@code
driver_init("CRYPTO", 0, 0, "/dev/crypto", NULL);
@endcode

\subsection drv-crypto-ddesc-release Driver release
@code
driver_release("CRYPTO", 0, 0);
@endcode

\subsection drv-crypto-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_CRYPTO__CONFIGURE_STR, program `modprobe -c`)
is a list of `key=value` pairs separated by commas.

| Key        | Value  | Omitted | Description |
|------------|--------|---------|-------------|
| `sessions` | number | 16      | maximal number of sessions 1..256 |

\subsection drv-crypto-ddesc-example Example
@code
#include <crypto/cryptodev.h>

int fd = open("/dev/crypto", O_RDWR);

struct session_op sess = {.cipher = CRYPTO_AES_CBC, .key = key, .keylen = 16};
ioctl(fd, CIOCGSESSION, &sess);

struct crypt_op op = {.ses = sess.ses, .op = COP_ENCRYPT, .len = 64, .src = in, .dst = out, .iv = iv};
ioctl(fd, CIOCCRYPT, &op);

ioctl(fd, CIOCFSESSION, &sess.ses);
close(fd);
@endcode

@{
*/

#ifndef _CRYPTO_IOCTL_H_
#define _CRYPTO_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Maximal HMAC key length. */
#define CRYPTO_HMAC_MAX_KEY_LEN 512

/** Maximal cipher key length. */
#define CRYPTO_CIPHER_MAX_KEY_LEN 64

/** Block size of AES. */
#define AES_BLOCK_LEN 16

/** Maximal block size of cipher. */
#define EALG_MAX_BLOCK_LEN 16

/** Maximal result of hash/MAC. */
#define AALG_MAX_RESULT_LEN 64

/** Maximal length of algorithm name. */
#define CRYPTODEV_MAX_ALG_NAME 64

#define HASH_MAX_LEN 64

/** Algorithm uses hardware (driver available only in kernel). */
#define SIOP_FLAG_KERNEL_DRIVER_ONLY 1

/** Operations. */
#define COP_ENCRYPT 0
#define COP_DECRYPT 1

/** Flags of operations. */
#define COP_FLAG_NONE           (0 << 0) /*!< Hash: one part (reset, data, result). */
#define COP_FLAG_UPDATE         (1 << 0) /*!< Hash: part of data. */
#define COP_FLAG_FINAL          (1 << 1) /*!< Hash: the last part of data and result. */
#define COP_FLAG_WRITE_IV       (1 << 2) /*!< Cipher: IV of next operation is written to iv. */
#define COP_FLAG_NO_ZC          (1 << 3) /*!< No zero copy (ignored). */
#define COP_FLAG_AEAD_TLS_TYPE  (1 << 4) /*!< Not supported. */
#define COP_FLAG_AEAD_SRTP_TYPE (1 << 5) /*!< Not supported. */
#define COP_FLAG_RESET          (1 << 6) /*!< Hash: reset before data (with COP_FLAG_UPDATE). */

/** CRIOGET (clone of descriptor) is not needed. */
#define CRIOGET_NOT_NEEDED 1

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-crypto-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPTO__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/**
 *  @brief  Create session (CIOCGSESSION).
 *  @param  [WR][RD] struct session_op * algorithm (cipher or mac) and key,
 *          session identifier (ses)
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set:
 *          EINVAL (algorithm or key), ENOSPC (no free session).
 */
#define IOCTL_CRYPTO__GET_SESSION _IOWR(CRYPTO, 0x00, struct session_op *)

/**
 *  @brief  Release session (CIOCFSESSION).
 *  @param  [WR] u32_t * session identifier
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPTO__FREE_SESSION _IOW(CRYPTO, 0x01, u32_t *)

/**
 *  @brief  Cipher or hash operation (CIOCCRYPT): ECB and CBC data of whole
 *          blocks, CTR any length; hash/HMAC: result in `mac` (digest size).
 *  @param  [WR][RD] struct crypt_op * operation
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPTO__CRYPT _IOWR(CRYPTO, 0x02, struct crypt_op *)

/**
 *  @brief  Authenticated encryption, AES-GCM (CIOCAUTHCRYPT): encryption
 *          writes `len` bytes of cipher text and tag to `dst` (field `tag` is
 *          set to the tag in `dst`); decryption reads cipher text with tag at
 *          the end (`len` includes tag) and writes `len - tag_len` bytes of
 *          plain text.
 *  @param  [WR][RD] struct crypt_auth_op * operation
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set:
 *          EACCES (decryption: tag not valid, data of `dst` are not valid).
 */
#define IOCTL_CRYPTO__AUTH_CRYPT _IOWR(CRYPTO, 0x03, struct crypt_auth_op *)

/**
 *  @brief  Information of session (CIOCGSESSINFO): algorithm names,
 *          implementation (driver name), flags.
 *  @param  [WR][RD] struct session_info_op * session identifier, information
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPTO__GET_SESSION_INFO _IOWR(CRYPTO, 0x04, struct session_info_op *)

/**
 *  @brief  Asymmetric functions (CIOCASYMFEAT): no functions (0).
 *  @param  [RD] u32_t * features
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPTO__GET_ASYM_FEATURES _IOR(CRYPTO, 0x05, u32_t *)

/* names of cryptodev */
#define CIOCGSESSION  IOCTL_CRYPTO__GET_SESSION
#define CIOCFSESSION  IOCTL_CRYPTO__FREE_SESSION
#define CIOCCRYPT     IOCTL_CRYPTO__CRYPT
#define CIOCAUTHCRYPT IOCTL_CRYPTO__AUTH_CRYPT
#define CIOCGSESSINFO IOCTL_CRYPTO__GET_SESSION_INFO
#define CIOCASYMFEAT  IOCTL_CRYPTO__GET_ASYM_FEATURES

/*==============================================================================
  Exported object types
==============================================================================*/
/** Algorithms (values of cryptodev-linux, only some are supported). */
enum cryptodev_crypto_op_t {
        CRYPTO_SHA1_HMAC = 7,
        CRYPTO_AES_CBC = 11,
        CRYPTO_SHA1 = 14,
        CRYPTO_SHA2_256_HMAC = 18,
        CRYPTO_AES_CTR = 21,
        CRYPTO_AES_ECB = 23,
        CRYPTO_AES_GCM = 50,
        CRYPTO_SHA2_256 = 104,
};

/** Session: input of CIOCGSESSION. */
struct session_op {
        u32_t cipher;    /*!< Cipher (enum cryptodev_crypto_op_t) or 0. */
        u32_t mac;       /*!< Hash or HMAC (enum cryptodev_crypto_op_t) or 0. */
        u32_t keylen;    /*!< Cipher key length. */
        u8_t *key;       /*!< Cipher key. */
        u32_t mackeylen; /*!< HMAC key length. */
        u8_t *mackey;    /*!< HMAC key. */
        u32_t ses;       /*!< Session identifier (output). */
};

/** Information of session: input of CIOCGSESSINFO. */
struct session_info_op {
        u32_t ses; /*!< Session identifier. */

        /** Names of algorithm and of implementation. */
        struct alg_info {
                char cra_name[CRYPTODEV_MAX_ALG_NAME];
                char cra_driver_name[CRYPTODEV_MAX_ALG_NAME];
        } cipher_info, hash_info;

        u16_t alignmask; /*!< Alignment of buffers (0: any). */
        u32_t flags;     /*!< SIOP_FLAG_*. */
};

/** Operation: input of CIOCCRYPT. */
struct crypt_op {
        u32_t ses;   /*!< Session identifier. */
        u16_t op;    /*!< COP_ENCRYPT or COP_DECRYPT. */
        u16_t flags; /*!< COP_FLAG_*. */
        u32_t len;   /*!< Length of source data. */
        u8_t *src;   /*!< Source data. */
        u8_t *dst;   /*!< Output data (cipher). */
        u8_t *mac;   /*!< Output of hash/MAC. */
        u8_t *iv;    /*!< Initialization vector (CBC, CTR: 16 bytes). */
};

/** Authenticated operation: input of CIOCAUTHCRYPT. */
struct crypt_auth_op {
        u32_t ses;      /*!< Session identifier. */
        u16_t op;       /*!< COP_ENCRYPT or COP_DECRYPT. */
        u16_t flags;    /*!< Must be 0. */
        u32_t len;      /*!< Length of source data (decryption: with tag). */
        u32_t auth_len; /*!< Length of authenticated data. */
        u8_t *auth_src; /*!< Authenticated data (not encrypted). */
        u8_t *src;      /*!< Source data. */
        u8_t *dst;      /*!< Output data (encryption: with tag). */
        u8_t *tag;      /*!< Output: tag in dst. */
        u32_t tag_len;  /*!< Tag length (0: 16). */
        u8_t *iv;       /*!< Initialization vector. */
        u32_t iv_len;   /*!< Initialization vector length (0: 12). */
};

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _CRYPTO_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
