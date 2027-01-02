/*==============================================================================
@file    stackguard.h

@author  Daniel Zorychta

@brief   MPU guard of thread stack for ARMv7-M processors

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


==============================================================================*/

#ifndef _STACKGUARD_H_
#define _STACKGUARD_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"
#include "lib/sys/types.h"

/*==============================================================================
  Exported symbolic constants/macros
==============================================================================*/
/* Size of the guard [B], the lowest part of each stack (0: disabled) */
#define _CPUCTL_STACK_GUARD_SIZE __OS_STACK_GUARD_SIZE__

#if _CPUCTL_STACK_GUARD_SIZE > 0

#if (_CPUCTL_STACK_GUARD_SIZE < 128) || (_CPUCTL_STACK_GUARD_SIZE & (_CPUCTL_STACK_GUARD_SIZE - 1))
#error "__OS_STACK_GUARD_SIZE__: power of 2, at least 128 bytes (exception frame with FPU has 104 bytes)"
#endif

/* First instructions of the MemManage and HardFault handlers: when the fault is an access to the guard,
 * the handler is finished by the value (EXC_RETURN) returned by _stack_guard_exception(), other faults
 * are handled by the next instructions of the handler. */
#define _STACK_GUARD_EXCEPTION_ENTRY()                   \
        __asm volatile("tst lr, #4                   \n" \
                       "ite eq                       \n" \
                       "mrseq r0, msp                \n" \
                       "mrsne r0, psp                \n" \
                       "mov r1, lr                   \n" \
                       "push {r1, lr}                \n" \
                       "bl _stack_guard_exception    \n" \
                       "pop {r1, lr}                 \n" \
                       "cbz r0, 1f                   \n" \
                       "bx r0                        \n" \
                       "1:                           \n")

#else
#define _STACK_GUARD_EXCEPTION_ENTRY()
#endif

/*==============================================================================
  Exported function prototypes
==============================================================================*/
#if _CPUCTL_STACK_GUARD_SIZE > 0
extern void _stack_guard_init(void);
extern u32_t _stack_guard_exception(u32_t *frame, u32_t exc_return);

/*==============================================================================
  Exported inline functions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function moves the guard to the stack of the selected thread. Called at
 *         each context switch (PendSV), the new region is visible to the thread
 *         after the return from the exception.
 *
 * @param[in] stack     the lowest address of the stack
 */
//==============================================================================
static inline void _stack_guard_set(const void *stack)
{
        u32_t addr = ((u32_t)stack + _CPUCTL_STACK_GUARD_SIZE - 1) & ~(_CPUCTL_STACK_GUARD_SIZE - 1);

        /* MPU->RBAR: address, VALID, number of region (attributes are constant) */
        *(volatile u32_t *)0xE000ED9C = addr | 0x10 | _CPUCTL_STACK_GUARD_REGION;
        __asm volatile("dsb" ::: "memory");
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* _STACKGUARD_H_ */
/*==============================================================================
  End of file
==============================================================================*/
