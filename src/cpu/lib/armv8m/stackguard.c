/*==============================================================================
@file    stackguard.c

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

/*==============================================================================
  Include files
==============================================================================*/
#include "cpu/cpuctl.h"
#include "kernel/kwrapper.h"
#include "kernel/kpanic.h"

#if _CPUCTL_STACK_GUARD_SIZE > 0

/*
 * CPU compares the stack pointer with the limit (PSPLIM: stack of the running thread, set at each context
 * switch, MSPLIM: main stack of the core used by interrupts) before each decrease of the pointer, so the
 * overflow raises an exception (UsageFault, flag STKOF) before other memory is overwritten, independently of
 * the size of the stack frame. Limitations:
 *   - write below the stack by any other pointer (e.g. wrong index of a local array) is not detected by CPU,
 *   - registers of the thread are also written to its stack when an exception is entered. If there is no
 *     space for them then nothing is written, the stack pointer is set to the limit and registers (also PC)
 *     are lost: only the probable return address is reported (LR).
 */

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define REG(addr)     (*(volatile u32_t *)(addr))
#define NVIC_IABR(n)  REG(0xE000E300 + ((n) * 4))
#define SCB_SHCSR     REG(0xE000ED24)
#define SCB_CFSR      REG(0xE000ED28)
#define FPU_FPCCR     REG(0xE000EF34)
#define NVIC_IABR_NUM 16

#define SHCSR_SVCALLACT      (1 << 7)
#define SHCSR_PENDSVACT      (1 << 10)
#define SHCSR_SYSTICKACT     (1 << 11)
#define SHCSR_USGFAULTPENDED (1 << 12)
#define SHCSR_USGFAULTENA    (1 << 18)
#define CFSR_STKOF           (1 << 20)
#define FPCCR_LSPACT         (1 << 0)

#define EXC_RETURN_THREAD_MODE  (1 << 3)
#define EXC_RETURN_PROCESS_SP   (1 << 2)
#define EXC_RETURN_THREAD_BASIC 0xFFFFFFFD

#define PSR_EXC_NUM     0x1FF
#define PSR_THUMB       (1 << 24)
#define EXC_NUM_SVCALL  11
#define EXC_NUM_PENDSV  14
#define EXC_NUM_SYSTICK 15
#define EXC_NUM_IRQ0    16

/* size of the area searched for the return address [B] (from the limit, smaller than the smallest stack) */
#define SEARCH_SIZE 288

enum {
        FRAME_LR = 5,
        FRAME_PC = 6,
        FRAME_PSR = 7,
        FRAME_REGS = 8
};

/*==============================================================================
  Local objects
==============================================================================*/
static u32_t main_stack_limit[_CPUCTL_CORE_NUM];

/*==============================================================================
  External objects
==============================================================================*/
extern void get_registers_from_stack(uint32_t *stack_address, int cause);
extern void _task_infinite_loop(void);

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function enables exception raised by the stack overflow and sets the limit
 *         of the main stack (registers of the current core). Limits of threads are
 *         used from the first context switch.
 *
 * @param[in] main_stack        the lowest address of the main stack of the core
 */
//==============================================================================
void _stack_guard_init_core(const void *main_stack)
{
        u32_t limit = ((u32_t)main_stack + 7) & ~7u;
        main_stack_limit[_cpuctl_get_cpu_id()] = limit;

        /*
         * When UsageFault is disabled then it is escalated to HardFault, and lack of space for registers at the
         * entry of HardFault can stop CPU (lockup).
         */
        SCB_SHCSR |= SHCSR_USGFAULTENA;

        __asm volatile("msr msplim, %0 \n dsb \n isb" ::"r"(limit) : "memory");
}

//==============================================================================
/**
 * @brief  Function returns number of active exception which was interrupted by the
 *         current one.
 *
 * @return Exception number, 0 if not found.
 */
//==============================================================================
static u32_t get_interrupted_exception(void)
{
        for (u32_t i = 0; i < NVIC_IABR_NUM; i++) {
                u32_t active = NVIC_IABR(i);
                if (active) {
                        return EXC_NUM_IRQ0 + (i * 32) + __builtin_ctz(active);
                }
        }

        u32_t active = SCB_SHCSR;
        return (active & SHCSR_SYSTICKACT)   ? EXC_NUM_SYSTICK
                : (active & SHCSR_PENDSVACT) ? EXC_NUM_PENDSV
                : (active & SHCSR_SVCALLACT) ? EXC_NUM_SVCALL
                                             : 0;
}

//==============================================================================
/**
 * @brief  Function handles fault (called from exception handlers).
 *         If the fault was caused by the stack overflow then the function reports it
 *         and replaces the context of the thread by an infinite loop (the thread is
 *         stopped by crash handler). Overflow of the main stack restarts the system.
 *
 * @param[in] frame             registers saved at the exception entry
 * @param[in] exc_return        EXC_RETURN value of the exception
 *
 * @return New EXC_RETURN value, 0 if this is not the stack overflow.
 */
//==============================================================================
u32_t _stack_guard_exception(u32_t *frame, u32_t exc_return)
{
        if (!(SCB_CFSR & CFSR_STKOF)) {
                return 0;
        }

        /* overflow at the entry of HardFault: UsageFault is still pending */
        SCB_SHCSR &= ~SHCSR_USGFAULTPENDED;

        u32_t regs[FRAME_REGS] = {0};
        u32_t limit;

        if (exc_return & EXC_RETURN_PROCESS_SP) {
                __asm volatile("mrs %0, psplim" : "=r"(limit));
        } else {
                limit = main_stack_limit[_cpuctl_get_cpu_id()];
        }

        if ((u32_t)frame > limit) {
                for (int i = 0; i < FRAME_REGS; i++) {
                        regs[i] = frame[i];
                }
        } else {
                /* registers were not saved (stack pointer is equal to the limit), find probable return address */
                for (u32_t addr = limit; addr < (limit + SEARCH_SIZE); addr += sizeof(u32_t)) {
                        u32_t value = *(u32_t *)addr;
                        if (_CPUCTL_IS_CODE_ADDRESS(value)) {
                                regs[FRAME_LR] = value;
                                break;
                        }
                }

                if (!(exc_return & EXC_RETURN_THREAD_MODE)) {
                        regs[FRAME_PSR] = get_interrupted_exception();
                }
        }

        get_registers_from_stack(regs, _KERNEL_PANIC_DESC_CAUSE_STACKOVF);

        /* interrupt cannot be continued, critical section of the kernel cannot be left by the stopped thread */
        u32_t primask, basepri;
        __asm volatile("mrs %0, primask \n mrs %1, basepri" : "=r"(primask), "=r"(basepri));

        if (!(exc_return & EXC_RETURN_PROCESS_SP) || primask || basepri) {
                _kernel_panic_restart();
        }

        /* new context of the thread, FPU registers waiting for lazy stacking are abandoned */
        u32_t *new_frame = (u32_t *)limit;
        new_frame[FRAME_LR] = 0;
        new_frame[FRAME_PC] = (u32_t)_task_infinite_loop & ~1u;
        new_frame[FRAME_PSR] = PSR_THUMB;
        FPU_FPCCR &= ~FPCCR_LSPACT;
        __asm volatile("msr psp, %0" ::"r"(new_frame));

        _task_yield_from_ISR(true);

        return EXC_RETURN_THREAD_BASIC;
}

#endif

/*==============================================================================
  End of file
==============================================================================*/
