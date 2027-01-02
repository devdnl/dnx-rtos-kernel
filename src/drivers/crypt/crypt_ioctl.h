/*==============================================================================
File    crypt_ioctl.h

Author  Daniel Zorychta

Brief   Block device encryption (LUKS1, compatible with Linux cryptsetup).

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
@defgroup drv-crypt CRYPT Driver

\section drv-crypt-desc Description
Driver encrypts block device (or file) in the LUKS1 format of Linux
cryptsetup/dm-crypt. Volume formatted by dnx can be opened in Linux
(`cryptsetup open`) and volume formatted in Linux can be opened by dnx.
Encryption is transparent: file system is created and mounted on the driver
node, data on the device under it are encrypted.

Supported LUKS1 volumes:
\li cipher `aes`, modes `xts-plain64` (default of cryptsetup), `xts-plain`,
    `cbc-essiv:sha256`, `cbc-plain64`, `cbc-plain`,
\li volume key 256 or 512 bits (XTS: AES-128 or AES-256), 128..256 bits (CBC),
\li hash `sha256` (default of cryptsetup) or `sha1` (older volumes),
\li 512-byte sectors, 8 key slots of PBKDF2.

Unlocking time depends on PBKDF2 iterations of the key slot (and of the volume
key digest). cryptsetup sets them by time measured on the computer (millions
of iterations): volume to be opened by dnx should be formatted with a fixed
number of iterations (`cryptsetup luksFormat --type luks1
--pbkdf-force-iterations <n>`, also by `luksAddKey`) or formatted by dnx, which
measures time on the device. Key that is not typed by a person (random key
file) needs only the minimal number of iterations (1000).

Cryptographic functions are functions of the CRYPTO driver (required): hardware
accelerators of the CPU (STM32F4/F7/H7 CRYP and HASH) or software. Data are
read directly to the buffer of the caller and decrypted in place, data written are encrypted in the write buffer of the
driver (`wrbuf`, RAM of instance), each write of the buffer is one request to the device: buffer smaller than requests
of file system slows down writes (SD card: 4 KiB or more). Open volume uses also about 1 KiB of keys; opening and key
slots use temporary memory (about 3 KiB). Speed of PBKDF2 and cipher of the CPU is measured by @ref
IOCTL_CRYPT__BENCHMARK (`cryptsetup benchmark`).

Program `cryptsetup` of the workspace has actions and options of Linux
cryptsetup: `luksFormat`, `open` (node /dev/mapper/<name>), `close`, `status`,
`luksDump`, `luksAddKey`, `luksKillSlot`, `isLuks`, `benchmark`. Guide (volumes
prepared on Linux, keys, header backup): `guide/crypt.md` of the workspace.

\section drv-crypt-sup-arch Supported architectures
\li noarch

\section drv-crypt-ddesc Details
\subsection drv-crypt-ddesc-num Meaning of major and minor numbers
Major and minor numbers select instance (no other meaning).

\subsection drv-crypt-ddesc-init Driver initialization
@code
// volume opened by key file at initialization (e.g. driver unit of service manager)
driver_init("CRYPT", 0, 0, "/dev/mapper/data", "path=/dev/sd0p2,keyfile=/etc/keys/data.key");
@endcode
@code
// volume opened later by IOCTL_CRYPT__OPEN (program cryptsetup)
driver_init("CRYPT", 1, 0, "/dev/mapper/home", "path=/dev/sd0p3");
@endcode

\subsection drv-crypt-ddesc-release Driver release
Release closes the volume (keys are wiped). Opened node cannot be released.
@code
driver_release("CRYPT", 0, 0);
@endcode

\subsection drv-crypt-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_CRYPT__CONFIGURE_STR, program `modprobe -c`)
is a list of `key=value` pairs separated by commas, values are described in
@ref IOCTL_DEVICE__CONFIGURE_STR. Configuration of open volume is rejected
(EBUSY).

| Key       | Value  | Omitted      | Description |
|-----------|--------|--------------|-------------|
| `path`    | path   | required     | encrypted block device or file (e.g. /dev/sd0p2) |
| `wrbuf`   | number | 4096         | write buffer [bytes], multiple of 512, 512..65536 |
| `keyfile` | path   | none         | open volume by content of key file (passphrase) |
| `slot`    | number | -1           | key slot of key file 0..7 (-1: any) |
| `random`  | path   | /dev/urandom | source of random data (format, new key slots) |

@code
modprobe -i CRYPT 0 0 /dev/mapper/data -c path=/dev/sd0p2,wrbuf=16384
@endcode

\subsection drv-crypt-ddesc-write Data write
The same as regular file (block device, 512-byte blocks). Volume must be open.

\subsection drv-crypt-ddesc-read Data read
The same as regular file (block device, 512-byte blocks). Volume must be open.

@{
*/

#ifndef _CRYPT_IOCTL_H_
#define _CRYPT_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"
#include "drivers/class/storage/ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Driver provides block devices (S_IFBLK). Marker used by adddriver.sh. */
#define _CRYPT_BLOCK_DEVICE

/** Number of key slots of LUKS1 volume. */
#define CRYPT_SLOTS 8

/** Functions done by hardware (CRYPT_benchmark_t). */
#define CRYPT_BENCHMARK_HW__CIPHER (1 << 0)
#define CRYPT_BENCHMARK_HW__SHA1   (1 << 1)
#define CRYPT_BENCHMARK_HW__SHA256 (1 << 2)

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-crypt-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPT__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/**
 *  @brief  Open (unlock) volume by passphrase (or content of key file).
 *  @param  [WR] const CRYPT_key_t * passphrase and key slot
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set:
 *          EACCES (no key slot opened by passphrase), EMEDIUMTYPE (not a
 *          LUKS1 volume), ENOTSUP (cipher or hash not supported), EBUSY
 *          (already open).
 *
 *  @b Example
 *  @code
    #include <sys/ioctl.h>

    //...

    int fd = open("/dev/mapper/data", O_RDWR);
    if (fd >= 0) {
            CRYPT_key_t key = {.key = "secret", .key_len = 6, .slot = -1};
            if (ioctl(fd, IOCTL_CRYPT__OPEN, &key) == 0) {
                    // mount("ext4fs", "/dev/mapper/data", "/mnt/data", "");
            }
            close(fd);
    }

    //...
    @endcode
 */
#define IOCTL_CRYPT__OPEN _IOW(CRYPT, 0x00, const CRYPT_key_t *)

/**
 *  @brief  Close volume (keys are wiped). Volume used by other files
 *          (e.g. mounted file system) is not closed.
 *  @param  none
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set
 *          (EBUSY: used by other files).
 */
#define IOCTL_CRYPT__CLOSE _IO(CRYPT, 0x01)

/**
 *  @brief  Format device as LUKS1 volume with random volume key (data of
 *          device are lost). Volume must be closed. Volume is not opened.
 *  @param  [WR] const CRYPT_format_t * parameters
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPT__FORMAT _IOW(CRYPT, 0x02, const CRYPT_format_t *)

/**
 *  @brief  Add passphrase to free key slot. Existing passphrase is required.
 *  @param  [WR][RD] CRYPT_add_key_t * keys and parameters, slot used
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set
 *          (EACCES: wrong passphrase, ENOSPC: no free key slot, EEXIST:
 *          selected key slot is used).
 */
#define IOCTL_CRYPT__ADD_KEY _IOWR(CRYPT, 0x03, CRYPT_add_key_t *)

/**
 *  @brief  Destroy key slot. Passphrase of any key slot is required (it can
 *          be passphrase of destroyed slot: the last slot can be destroyed,
 *          then data cannot be decrypted anymore).
 *  @param  [WR] const CRYPT_key_t * passphrase, key slot to destroy
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set
 *          (EACCES: wrong passphrase, ENOENT: key slot is not used).
 */
#define IOCTL_CRYPT__KILL_SLOT _IOW(CRYPT, 0x04, const CRYPT_key_t *)

/**
 *  @brief  Get information about volume (header of volume and state).
 *  @param  [RD] CRYPT_info_t * information
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 *          Field `luks` is false when the device is not LUKS1 volume.
 */
#define IOCTL_CRYPT__GET_INFO _IOR(CRYPT, 0x05, CRYPT_info_t *)

/**
 *  @brief  Measure speed of cryptographic functions (PBKDF2 and sector cipher of
 *          the driver). Device need not be configured.
 *  @param  [WR][RD] CRYPT_benchmark_t * cipher, results
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_CRYPT__BENCHMARK _IOWR(CRYPT, 0x06, CRYPT_benchmark_t *)

/*==============================================================================
  Exported object types
==============================================================================*/
/** Passphrase (or content of key file) and key slot. */
typedef struct {
        const void *key; /*!< Passphrase (any bytes). */
        size_t key_len;  /*!< Passphrase length (1..8192). */
        int slot;        /*!< Key slot 0..7 (-1: any). */
} CRYPT_key_t;

/** Parameters of format. Zero and NULL: default value. */
typedef struct {
        const void *key;    /*!< Passphrase of key slot 0. */
        size_t key_len;     /*!< Passphrase length (1..8192). */
        const char *cipher; /*!< Cipher specification (NULL: "aes-xts-plain64"). */
        u16_t key_size;     /*!< Volume key size [bits] (0: 512 XTS, 256 CBC). */
        const char *hash;   /*!< Hash of PBKDF2 and AF ("sha256", "sha1"; NULL: "sha256"). */
        u32_t iterations;   /*!< PBKDF2 iterations of key slot (0: measured, iter_time). */
        u32_t iter_time;    /*!< Unlocking time [ms] of measured iterations (0: 1000 ms). */
        u32_t align;        /*!< Alignment of data [sectors] (0: 2048, 1 MiB). */
} CRYPT_format_t;

/** Parameters of new key slot. */
typedef struct {
        const void *key;     /*!< Existing passphrase. */
        size_t key_len;      /*!< Existing passphrase length. */
        const void *new_key; /*!< New passphrase. */
        size_t new_key_len;  /*!< New passphrase length (1..8192). */
        int slot;            /*!< [in] key slot 0..7 (-1: first free), [out] used key slot. */
        u32_t iterations;    /*!< PBKDF2 iterations (0: measured, iter_time). */
        u32_t iter_time;     /*!< Unlocking time [ms] of measured iterations (0: 1000 ms). */
} CRYPT_add_key_t;

/** Speed of cryptographic functions. */
typedef struct {
        const char *cipher;  /*!< [in] Cipher specification (NULL: "aes-xts-plain64"). */
        u16_t key_size;      /*!< [in] Volume key size [bits] (0: 512 XTS, 256 CBC). */
        u32_t pbkdf2_sha1;   /*!< [out] PBKDF2-SHA1 iterations per second (32-byte key). */
        u32_t pbkdf2_sha256; /*!< [out] PBKDF2-SHA256 iterations per second (32-byte key). */
        u32_t encrypt;       /*!< [out] Encryption speed [KiB/s]. */
        u32_t decrypt;       /*!< [out] Decryption speed [KiB/s]. */
        u32_t hardware;      /*!< [out] Functions done by hardware: CRYPT_BENCHMARK_HW__*. */
} CRYPT_benchmark_t;

/** Information about volume. */
typedef struct {
        bool luks;                          /*!< Device contains LUKS1 header. */
        bool open;                          /*!< Volume is open (data accessible). */
        bool supported;                     /*!< Cipher and hash are supported. */
        int slot;                           /*!< Key slot used to open volume (-1: closed). */
        char cipher[66];                    /*!< Cipher specification (e.g. "aes-xts-plain64"). */
        char hash[32];                      /*!< Hash (e.g. "sha256"). */
        char uuid[40];                      /*!< UUID of volume. */
        char path[64];                      /*!< Device of volume. */
        u16_t key_size;                     /*!< Volume key size [bits]. */
        u32_t payload_offset;               /*!< Offset of data [sectors]. */
        u64_t size;                         /*!< Size of data [bytes]. */
        u32_t mk_iterations;                /*!< PBKDF2 iterations of volume key digest. */
        u32_t slot_iterations[CRYPT_SLOTS]; /*!< PBKDF2 iterations of key slots (0: slot not used). */
        u32_t wrbuf;                        /*!< Write buffer size [bytes]. */
} CRYPT_info_t;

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

#endif /* _CRYPT_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
