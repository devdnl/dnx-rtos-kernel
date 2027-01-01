/*=========================================================================*//**
@file    critical_section.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2xxx: critical
         section of both cores (hardware spinlock).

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
         file: doc/license.txt.


*//*==========================================================================*/

#ifndef _USB_COMPAT_PICO_CRITICAL_SECTION_H_
#define _USB_COMPAT_PICO_CRITICAL_SECTION_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "pico.h"
#include "hardware/sync.h"
#include "hardware/regs/sio.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#if defined(PICO_RP2040)
/* spinlocks 14 and 15 are used by the kernel (port_helper.h) */
#define USB_SPINLOCK (*(io_rw_32 *)(SIO_BASE + SIO_SPINLOCK13_OFFSET))
#endif

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct {
        uint32_t primask;
#if defined(PICO_RP2350)
        uint32_t lock; /* hardware spinlocks are not used (errata RP2350-E2), 0: released */
#endif
} critical_section_t;

/*==============================================================================
  Exported functions
==============================================================================*/

/*==============================================================================
  Exported inline functions
==============================================================================*/
static inline void critical_section_init(critical_section_t *section)
{
        section->primask = 0;
#if defined(PICO_RP2040)
        USB_SPINLOCK = 1; /* released */
#else
        section->lock = 0;
#endif
}

static inline void critical_section_deinit(critical_section_t *section)
{
        (void)section;
}

static inline void critical_section_enter_blocking(critical_section_t *section)
{
        const uint32_t primask = save_and_disable_interrupts();

#if defined(PICO_RP2040)
        /* the lock is owned when value different than 0 is read */
        while (USB_SPINLOCK == 0) {
        }

        __asm volatile("dmb" ::: "memory");
#else
        uint32_t tmp;

        /* exclusive access works between cores (EXTEXCLALL, _cpuctl_init_core()) */
        __asm volatile("1:  ldaex  %0, [%1]     \n"
                       "    cmp    %0, #0       \n"
                       "    bne    1b           \n"
                       "    strex  %0, %2, [%1] \n"
                       "    cmp    %0, #0       \n"
                       "    bne    1b           \n"
                       "    dmb                 \n"
                       : "=&r"(tmp)
                       : "r"(&section->lock), "r"(1)
                       : "memory", "cc");
#endif
        section->primask = primask;
}

static inline void critical_section_exit(critical_section_t *section)
{
        const uint32_t primask = section->primask;
#if defined(PICO_RP2040)
        __asm volatile("dmb" ::: "memory");
        USB_SPINLOCK = 1;
#else
        __asm volatile("stl %0, [%1]" ::"r"(0), "r"(&section->lock) : "memory");
#endif
        restore_interrupts(primask);
}

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_PICO_CRITICAL_SECTION_H_ */

/*==============================================================================
  End of file
==============================================================================*/
