/*==============================================================================
@file    stackguard.h

@author  Daniel Zorychta

@brief   Guard of stacks for ARMv8-M Mainline processors (stack limit registers)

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
/* The guard is a limit checked by CPU, it does not take memory: this value is only the alignment of
 * stacks [B] (the lowest 3 bits of the limit registers are not used), 0: guard is disabled. */
#if __OS_STACK_GUARD_SIZE__ > 0
#define _CPUCTL_STACK_GUARD_SIZE 8
#else
#define _CPUCTL_STACK_GUARD_SIZE 0
#endif

#if _CPUCTL_STACK_GUARD_SIZE > 0

/* Space [B] below the limit: registers saved by PendSV (r4-r11, EXC_RETURN, s16-s31: 100 B, written by
 * address, so not checked by CPU) and the pattern of FreeRTOS (16 B). The value is a multiple of 8. */
#define _STACK_GUARD_CONTEXT_SIZE 120

/* First instructions of the UsageFault and HardFault handlers: when the fault is a stack overflow of the
 * thread, the handler is finished by the value (EXC_RETURN) returned by _stack_guard_exception(), other
 * faults are handled by the next instructions of the handler. After overflow of the main stack (interrupt)
 * the system is restarted, so the handler uses this stack from its beginning and without the limit. */
#define _STACK_GUARD_EXCEPTION_ENTRY()                                   \
        __asm volatile("tst  lr, #4                  \n"                 \
                       "bne  1f                      \n"                 \
                       "mrs  r0, msp                 \n"                 \
                       "movw r1, #0xED28             \n" /* SCB->CFSR */ \
                       "movt r1, #0xE000             \n"                 \
                       "ldr  r1, [r1]                \n"                 \
                       "tst  r1, #0x00100000         \n" /* STKOF */     \
                       "beq  2f                      \n"                 \
                       "mrs  r1, msplim              \n"                 \
                       "movw r2, #:lower16:__main_stack_size \n"         \
                       "add  r1, r1, r2              \n"                 \
                       "movs r2, #0                  \n"                 \
                       "msr  msplim, r2              \n"                 \
                       "msr  msp, r1                 \n"                 \
                       "b    2f                      \n"                 \
                       "1:                           \n"                 \
                       "mrs  r0, psp                 \n"                 \
                       "2:                           \n"                 \
                       "mov  r1, lr                  \n"                 \
                       "push {r1, lr}                \n"                 \
                       "bl   _stack_guard_exception  \n"                 \
                       "pop  {r1, lr}                \n"                 \
                       "cbz  r0, 3f                  \n"                 \
                       "bx   r0                      \n"                 \
                       "3:                           \n")

#else
#define _STACK_GUARD_EXCEPTION_ENTRY()
#endif

/*==============================================================================
  Exported function prototypes
==============================================================================*/
#if _CPUCTL_STACK_GUARD_SIZE > 0
extern void _stack_guard_init_core(const void *main_stack);
extern u32_t _stack_guard_exception(u32_t *frame, u32_t exc_return);

/*==============================================================================
  Exported inline functions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function sets the limit of the stack of the selected thread. Called at
 *         each context switch (PendSV) by the core that runs the thread.
 *
 * @param[in] stack     the lowest address of the stack
 */
//==============================================================================
static inline void _stack_guard_set(const void *stack)
{
        __asm volatile("msr psplim, %0" ::"r"((((u32_t)stack + 7) & ~7u) + _STACK_GUARD_CONTEXT_SIZE));
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* _STACKGUARD_H_ */
/*==============================================================================
  End of file
==============================================================================*/
