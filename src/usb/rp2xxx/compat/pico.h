/*=========================================================================*//**
@file    pico.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2xxx.

@note    Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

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


*//*==========================================================================*/

#ifndef _USB_COMPAT_PICO_H_
#define _USB_COMPAT_PICO_H_

/*==============================================================================
  Include files
==============================================================================*/
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "config.h"
#include "hardware/address_mapped.h"
#include "hardware/regs/addressmap.h"
#include "hardware/regs/sysinfo.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#if (__CPU_ARCH__ == rp20xx)
#define PICO_RP2040 1
#else
#define PICO_RP2350 1
#endif

/* checks of debug build of Pico SDK */
#undef assert
#define assert(x) ((void)sizeof(x))

#define panic(...) _USB_RP2XXX__panic(__FILE__, __LINE__)

#define hard_assert(x)             \
        do {                       \
                if (!(x)) {        \
                        panic(#x); \
                }                  \
        } while (0)

#define remove_volatile_cast(type, x) ((type)(uintptr_t)(x))

/* functions are not moved to RAM */
#define __no_inline_not_in_flash_func(name) __attribute__((noinline)) name

#if defined(PICO_RP2040)
/* errata RP2040-E15: packets of bulk IN endpoints are not prepared at the end of USB frame (bus errors could
 * hang the device controller). Workaround of errata RP2040-E5 (revisions B0 and B1 connected to a hub with other
 * active devices) is not used: it takes the pin GPIO15. */
#define PICO_RP2040_USB_DEVICE_UFRAME_FIX 1
#endif

/*==============================================================================
  Exported object types
==============================================================================*/
typedef unsigned int uint;

/*==============================================================================
  Exported functions
==============================================================================*/
extern void _USB_RP2XXX__panic(const char *file, int line);

/*==============================================================================
  Exported inline functions
==============================================================================*/
/* revision of the microcontroller: 1 (B0, B1), 2 (B2), RP2350: errata of RP2040 do not exist */
static inline uint8_t rp2040_chip_version(void)
{
#if defined(PICO_RP2040)
        const uint32_t id = *(io_ro_32 *)(SYSINFO_BASE + SYSINFO_CHIP_ID_OFFSET);
        return (id & SYSINFO_CHIP_ID_REVISION_BITS) >> SYSINFO_CHIP_ID_REVISION_LSB;
#else
        return 2;
#endif
}

/* loop: at least 3 cycles */
static inline void busy_wait_at_least_cycles(uint32_t cycles)
{
        for (volatile uint32_t i = 0; i < (cycles + 2) / 3; i++) {
        }
}

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_PICO_H_ */

/*==============================================================================
  End of file
==============================================================================*/
