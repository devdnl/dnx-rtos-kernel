/*==============================================================================
@file    kirqstat.c

@author  Daniel Zorychta

@brief   Interrupt statistics (__OS_MONITOR_IRQ__)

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

/*
 * CPU uses the second vector table (VTOR) in which SysTick and all interrupts
 * have the same handler. It increments the counter of the interrupt and jumps to
 * the handler from the main vector table, which does not see any difference
 * (registers, stack, EXC_RETURN and IPSR are not changed). Exceptions of the CPU
 * and kernel entries of the main table (kernel/kvectors.h) are not changed.
 *
 * Each core of rp20xx (Cortex-M0+) and rp23xx (Cortex-M33) has own counters. Core 1 uses the vector
 * table selected by core 0 before its start.
 *
 * Values per second are calculated by programs from counters (/proc/interrupts).
 */

/*==============================================================================
  Include files
==============================================================================*/
#include "kernel/kirqstat.h"

#if _KIRQ_STAT
#include "kernel/kvectors.h"
#include "kernel/errno.h"
#include "build/irqtab.h" // generated from the vector table (tools/mkirqtab.py)
#include <stddef.h>
#if defined(ARCH_rp20xx) || defined(ARCH_rp23xx)
#include "hardware/regs/addressmap.h"
#include "hardware/regs/sio.h"
#endif

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define SCB_VTOR (*(volatile u32_t *)0xE000ED08)

/* the first counted vector: SysTick, then IRQ 0 */
#define FIRST_VECTOR (_KVECTOR_IRQ0 - 1)
#define VECTOR_COUNT (_KVECTOR_IRQ0 + _IRQTAB_COUNT)
#define COUNTER_NUM  (VECTOR_COUNT - FIRST_VECTOR)

/*==============================================================================
  External objects
==============================================================================*/
extern const char __main_stack_end;
extern void (*const vectors[])(void);

extern void Reset_Handler(void);
extern void NMI_Handler(void);
extern void HardFault_Handler(void);
extern void SVC_Handler(void);
#ifndef ARCH_rp20xx
extern void MemManage_Handler(void);
extern void BusFault_Handler(void);
extern void UsageFault_Handler(void);
#ifdef ARCH_rp23xx
extern void SecureFault_Handler(void);
#endif
extern void DebugMon_Handler(void);
#endif
extern void PendSV_Handler(void);

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void count_irq(void);

/*==============================================================================
  Local objects
==============================================================================*/
/* The same interrupt cannot preempt itself on the same core, so counters are incremented without locking. */
static u32_t irq_counter[COUNTER_NUM][_CPUCTL_CORE_NUM];

static void (*const stat_vectors[VECTOR_COUNT])(void) __attribute__((aligned(_IRQTAB_ALIGN))) = {
        (void (*)(void)) & __main_stack_end,
        Reset_Handler,
        NMI_Handler,
        HardFault_Handler,
#ifndef ARCH_rp20xx
        MemManage_Handler,
        BusFault_Handler,
        UsageFault_Handler,
#ifdef ARCH_rp23xx
        SecureFault_Handler,
#endif
        [12] = DebugMon_Handler,
#endif
        [11] = SVC_Handler,
        [14] = PendSV_Handler,
        [FIRST_VECTOR... VECTOR_COUNT - 1] = count_irq,
};

#if (__OS_MONITOR_IRQ__ > 1)
/* names separated by '\0', in the order of counters */
static const char irq_names[] = "SysTick\0" _IRQTAB_NAMES;
#endif

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Handler of all interrupts: increments the counter and jumps to the
 *         handler from the main vector table. Uses only registers saved by CPU.
 */
//==============================================================================
__attribute__((naked)) static void count_irq(void)
{
#ifdef ARCH_rp20xx
        __asm volatile(".syntax unified             \n"
                       "mrs   r0, ipsr              \n"
                       "lsls  r0, r0, #2            \n"
                       "ldr   r1, =%c2              \n" // core number
                       "ldr   r1, [r1]              \n"
                       "lsls  r1, r1, #2            \n"
                       "adds  r1, r1, r0            \n"
                       "adds  r1, r1, r0            \n"
                       "ldr   r2, =%c0 - %c1        \n"
                       "ldr   r3, [r2, r1]          \n"
                       "adds  r3, r3, #1            \n"
                       "str   r3, [r2, r1]          \n"
                       "ldr   r1, =vectors          \n"
                       "ldr   r1, [r1, r0]          \n"
                       "bx    r1                    \n"
                       ".ltorg                      \n" ::"i"(irq_counter),
                "i"(FIRST_VECTOR * sizeof(irq_counter[0])), "i"(SIO_BASE + SIO_CPUID_OFFSET));
#elif _CPUCTL_CORE_NUM > 1
        __asm volatile("mrs   r0, ipsr              \n"
                       "ldr   r1, =%c2              \n" // core number
                       "ldr   r1, [r1]              \n"
                       "add   r1, r1, r0, lsl #1    \n"
                       "ldr   r2, =%c0 - %c1        \n"
                       "ldr   r3, [r2, r1, lsl #2]  \n"
                       "adds  r3, r3, #1            \n"
                       "str   r3, [r2, r1, lsl #2]  \n"
                       "ldr   r1, =vectors          \n"
                       "ldr   pc, [r1, r0, lsl #2]  \n"
                       ".ltorg                      \n" ::"i"(irq_counter),
                "i"(FIRST_VECTOR * sizeof(irq_counter[0])), "i"(SIO_BASE + SIO_CPUID_OFFSET));
#else
        __asm volatile("mrs   r0, ipsr              \n"
                       "ldr   r1, =%c0 - %c1        \n"
                       "ldr   r2, [r1, r0, lsl #2]  \n"
                       "adds  r2, r2, #1            \n"
                       "str   r2, [r1, r0, lsl #2]  \n"
                       "ldr   r1, =vectors          \n"
                       "ldr   pc, [r1, r0, lsl #2]  \n"
                       ".ltorg                      \n" ::"i"(irq_counter),
                "i"(FIRST_VECTOR * sizeof(irq_counter[0])));
#endif
}

//==============================================================================
/**
 * @brief  Function starts counting of interrupts (selects the second vector
 *         table). Called after selection of the main vector table.
 */
//==============================================================================
void _irq_stat_init(void)
{
        SCB_VTOR = (u32_t)stat_vectors;
        __asm volatile("dsb \n isb" ::: "memory");
}

//==============================================================================
/**
 * @brief  Function returns statistics of the next interrupt that occurred at least
 *         once.
 *
 * @param[in,out] iterator      iterator, 0 for the first call
 * @param[out]    stat          statistics
 *
 * @return One of errno value, ENOENT if there are no more interrupts.
 */
//==============================================================================
int _irq_stat_next(int *iterator, _irq_stat_t *stat)
{
        for (int i = *iterator; i < COUNTER_NUM; i++) {
                bool active = false;
                for (size_t core = 0; core < _CPUCTL_CORE_NUM; core++) {
                        stat->count[core] = *(volatile u32_t *)&irq_counter[i][core];
                        active = active || (stat->count[core] > 0);
                }

                if (!active) {
                        continue;
                }

                stat->num = i + FIRST_VECTOR - _KVECTOR_IRQ0;
                stat->name = "";

#if (__OS_MONITOR_IRQ__ > 1)
                const char *name = irq_names;
                for (int n = 0; n < i; n++) {
                        while (*name++ != '\0') {
                        }
                }
                stat->name = name;
#endif

                *iterator = i + 1;
                return ESUCC;
        }

        return ENOENT;
}
#endif

/*==============================================================================
  End of file
==============================================================================*/
