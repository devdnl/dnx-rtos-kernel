/*==============================================================================
File     wg_platform.c

Author   Daniel Zorychta

Brief    Platform functions of the WireGuard protocol implementation: time and
         random numbers.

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
#include "kernel/sysfunc.h"
#include "lib/string.h"
#include "wireguard-platform.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define RANDOM_PATH "/dev/urandom"

/* offset of TAI64 label */
#define TAI64_BASE 0x400000000000000AULL

/*==============================================================================
  Local objects
==============================================================================*/
static volatile uint32_t random_errors;
static volatile bool load;

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function returns time since system start.
 *
 * @return Time in milliseconds.
 */
//==============================================================================
uint32_t wireguard_sys_now(void)
{
        return sys_get_uptime_ms();
}

//==============================================================================
/**
 * @brief  Function reads random data of the system generator.
 *
 * The protocol implementation does not check errors, so they are counted.
 * Caller compares _wg_platform_random_errors() and must not use created keys
 * when an error occurred.
 *
 * @param  bytes        destination buffer
 * @param  size         buffer size
 */
//==============================================================================
void wireguard_random_bytes(void *bytes, size_t size)
{
        kfile_t *file;
        size_t rdcnt = 0;

        int err = sys_fopen(RANDOM_PATH, O_RDONLY, 0, &file);
        if (!err) {
                err = sys_fread(bytes, size, &rdcnt, file);
                sys_fclose(file);
        }

        if (err or (rdcnt != size)) {
                memset(bytes, 0, size);
                random_errors++;
        }
}

//==============================================================================
/**
 * @brief  Function returns number of errors of random number generator.
 *
 * @return Number of errors.
 */
//==============================================================================
uint32_t _wg_platform_random_errors(void)
{
        return random_errors;
}

//==============================================================================
/**
 * @brief  Function returns current time in TAI64N format.
 *
 * Used only in handshake initiations (not sent by this implementation).
 *
 * @param  output       destination buffer (12 bytes)
 */
//==============================================================================
void wireguard_tai64n_now(uint8_t *output)
{
        time_t t = 0;
        sys_gettime(&t);

        uint64_t sec = TAI64_BASE + cast(uint64_t, t);

        for (size_t i = 0; i < 8; i++) {
                output[i] = (sec >> (56 - (8 * i))) & 0xFF;
        }

        memset(output + 8, 0, 4);
}

//==============================================================================
/**
 * @brief  Function sets load state (many packets wait for processing).
 *
 * @param  under_load   load state
 */
//==============================================================================
void _wg_platform_set_under_load(bool under_load)
{
        load = under_load;
}

//==============================================================================
/**
 * @brief  Function checks if handshakes should be confirmed by cookies.
 *
 * @return True if system is under load.
 */
//==============================================================================
bool wireguard_is_under_load(void)
{
        return load;
}

/*==============================================================================
  End of file
==============================================================================*/
