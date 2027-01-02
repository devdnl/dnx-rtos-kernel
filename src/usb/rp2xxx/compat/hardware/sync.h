/*=========================================================================*//**
@file    sync.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2xxx: masking of
         interrupts of the current core.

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

#ifndef _USB_COMPAT_HARDWARE_SYNC_H_
#define _USB_COMPAT_HARDWARE_SYNC_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "pico.h"
#include "hardware/regs/sio.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#if defined(PICO_RP2040)
/* lock: number of hardware spinlock (14 and 15 are used by the kernel, port_helper.h) */
#define USB_SPINLOCK_HOST   13
#define USB_SPINLOCK_DEVICE 12
#define USB_SPINLOCK(num)   (*(io_rw_32 *)(SIO_BASE + SIO_SPINLOCK0_OFFSET + ((num) * 4)))
#endif

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
/* lock of the device controller driver shared with its interrupt handler (usb_rp2xxx.c) */
extern void _USB_RP2XXX__device_lock(void);
extern void _USB_RP2XXX__device_unlock(void);

/*==============================================================================
  Exported inline functions
==============================================================================*/
/* interrupts of the current core */
static inline uint32_t irq_save(void)
{
        uint32_t primask;
        __asm volatile("mrs %0, PRIMASK\n"
                       "cpsid i"
                       : "=r"(primask)::"memory");
        return primask;
}

static inline void irq_restore(uint32_t primask)
{
        __asm volatile("msr PRIMASK, %0" ::"r"(primask) : "memory");
}

/*
 * Lock between cores. RP2040: hardware spinlock (the variable is not used), RP2350: hardware spinlocks are not
 * used (errata RP2350-E2), the variable is 0 when the lock is released.
 */
static inline void usb_spin_lock(uint32_t num, uint32_t *lock)
{
#if defined(PICO_RP2040)
        (void)lock;

        /* the lock is owned when value different than 0 is read */
        while (USB_SPINLOCK(num) == 0) {
        }

        __asm volatile("dmb" ::: "memory");
#else
        (void)num;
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
                       : "r"(lock), "r"(1)
                       : "memory", "cc");
#endif
}

static inline void usb_spin_unlock(uint32_t num, uint32_t *lock)
{
#if defined(PICO_RP2040)
        (void)lock;
        __asm volatile("dmb" ::: "memory");
        USB_SPINLOCK(num) = 1;
#else
        (void)num;
        __asm volatile("stl %0, [%1]" ::"r"(0), "r"(lock) : "memory");
#endif
}

/*
 * The device controller driver excludes its interrupt handler by these functions. The thread can be executed by the
 * other core than the handler, so disabled interrupts are not enough.
 */
static inline uint32_t save_and_disable_interrupts(void)
{
        const uint32_t primask = irq_save();
#if (__ENABLE_USBD__)
        _USB_RP2XXX__device_lock();
#endif
        return primask;
}

static inline void restore_interrupts(uint32_t primask)
{
#if (__ENABLE_USBD__)
        _USB_RP2XXX__device_unlock();
#endif
        irq_restore(primask);
}

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_HARDWARE_SYNC_H_ */

/*==============================================================================
  End of file
==============================================================================*/
