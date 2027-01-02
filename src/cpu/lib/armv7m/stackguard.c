/*==============================================================================
@file    stackguard.c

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

/*==============================================================================
  Include files
==============================================================================*/
#include "cpu/cpuctl.h"
#include "kernel/kwrapper.h"
#include "kernel/kpanic.h"
#include "kernel/printk.h"

#if _CPUCTL_STACK_GUARD_SIZE > 0

/*
 * The lowest _CPUCTL_STACK_GUARD_SIZE bytes of the stack of the running thread are
 * read only (one MPU region moved at each context switch), so the stack overflow
 * raises an exception before other memory is overwritten. The guard is readable
 * because the kernel checks the pattern at the end of stack and calculates stack
 * usage.
 *
 * ARMv7-M has no stack limit register, limitations:
 *   - a stack frame larger than the guard can step over it,
 *   - registers of the thread are also written to its stack when an exception is
 *     entered (32 B, 104 B with FPU). If this write hits the guard then registers
 *     (also PC) are lost and only the probable return address is reported (LR).
 */

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define REG(addr) (*(volatile u32_t *)(addr))
#define SCB_SHCSR REG(0xE000ED24)
#define SCB_CFSR  REG(0xE000ED28)
#define SCB_MMFAR REG(0xE000ED34)
#define MPU_TYPE  REG(0xE000ED90)
#define MPU_CTRL  REG(0xE000ED94)
#define MPU_RNR   REG(0xE000ED98)
#define MPU_RBAR  REG(0xE000ED9C)
#define MPU_RASR  REG(0xE000EDA0)
#define FPU_FPCCR REG(0xE000EF34)
#define FPU_FPCAR REG(0xE000EF38)

#define SHCSR_MEMFAULTENA (1 << 16)
#define CFSR_DACCVIOL     (1 << 1)
#define CFSR_MSTKERR      (1 << 4)
#define CFSR_MLSPERR      (1 << 5)
#define CFSR_MMARVALID    (1 << 7)
#define CFSR_MEMFAULTS    0xFF
#define MPU_CTRL_ENABLE   (1 << 0)
#define MPU_CTRL_PRIVDEF  (1 << 2)
#define MPU_RBAR_ADDR     0xFFFFFFE0
#define FPCCR_LSPACT      (1 << 0)

/* execution not allowed, read only, normal memory, not cacheable (caches are write-through) */
#define RASR_ATTRIBUTES ((1u << 28) | (6u << 24) | (1u << 19))

#define EXC_RETURN_THREAD_MODE  (1 << 3)
#define EXC_RETURN_BASIC_FRAME  (1 << 4)
#define EXC_RETURN_THREAD_BASIC 0xFFFFFFFD

#define PSR_EXC_NUM    0x1FF
#define PSR_THUMB      (1 << 24)
#define PSR_IT_ICI     0x0600FC00
#define EXC_NUM_PENDSV 14

#define BASIC_FRAME_SIZE 32
#define FPU_FRAME_SIZE   104
#define FPU_LAZY_SIZE    72

/* position of the new frame of the stopped thread and the end of the area searched for the return address
 * (above the guard [B], smaller than the smallest stack) */
#define NEW_FRAME_OFFSET 128
#define SEARCH_SIZE      288

/* code in internal flash */
#define IS_CODE_ADDRESS(a) (((a) & 1) && ((a) >= 0x08000000) && ((a) < 0x10000000))

enum {
        FRAME_LR = 5,
        FRAME_PC = 6,
        FRAME_PSR = 7,
        FRAME_REGS = 8
};

/*==============================================================================
  Local function prototypes
==============================================================================*/
extern void get_registers_from_stack(uint32_t *stack_address, int cause);
extern void _task_infinite_loop(void);
extern void xPortPendSVHandler(void);

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function configures MPU region of the guard and enables MPU (default memory
 *         map is used outside MPU regions) and MemManage exception. The region is
 *         used from the first context switch.
 */
//==============================================================================
void _stack_guard_init(void)
{
        if (((MPU_TYPE >> 8) & 0xFF) <= _CPUCTL_STACK_GUARD_REGION) {
                printk("CPU: no MPU, stack guard disabled");
                return;
        }

        /* not used address (system area) until the first context switch */
        MPU_RNR = _CPUCTL_STACK_GUARD_REGION;
        MPU_RBAR = 0u - _CPUCTL_STACK_GUARD_SIZE;
        MPU_RASR = RASR_ATTRIBUTES | ((u32_t)(__builtin_ctz(_CPUCTL_STACK_GUARD_SIZE) - 1) << 1) | 1;
        SCB_SHCSR |= SHCSR_MEMFAULTENA;
        MPU_CTRL = MPU_CTRL_PRIVDEF | MPU_CTRL_ENABLE;

        __asm volatile("dsb \n isb" ::: "memory");

        printk("CPU: stack guard %d bytes", _CPUCTL_STACK_GUARD_SIZE);
}

//==============================================================================
/**
 * @brief  Function checks if memory area contains at least one byte of the guard.
 *
 * @param[in] addr      address of the area
 * @param[in] size      size of the area
 * @param[in] guard     address of the guard
 *
 * @return True if the area contains the guard or its part.
 */
//==============================================================================
static bool is_guard(u32_t addr, u32_t size, u32_t guard)
{
        return (addr < (guard + _CPUCTL_STACK_GUARD_SIZE)) && ((addr + size) > guard);
}

//==============================================================================
/**
 * @brief  Function handles memory fault (called from exception handlers).
 *         If the fault was caused by the stack overflow then the function reports it
 *         and replaces the context of the thread by an infinite loop on the valid part
 *         of its stack (the thread is stopped by crash handler).
 *
 * @param[in] frame             registers saved at the exception entry
 * @param[in] exc_return        EXC_RETURN value of the exception
 *
 * @return New EXC_RETURN value, 0 if this is not the stack overflow.
 */
//==============================================================================
u32_t _stack_guard_exception(u32_t *frame, u32_t exc_return)
{
        u32_t fault = SCB_CFSR;
        u32_t fault_addr = SCB_MMFAR;
        u32_t rnr = MPU_RNR;
        MPU_RNR = _CPUCTL_STACK_GUARD_REGION;
        u32_t guard = MPU_RBAR & MPU_RBAR_ADDR;
        u32_t guard_end = guard + _CPUCTL_STACK_GUARD_SIZE;
        MPU_RNR = rnr;

        u32_t psp;
        __asm volatile("mrs %0, psp" : "=r"(psp));

        bool thread = exc_return & EXC_RETURN_THREAD_MODE;
        u32_t frame_size = (thread && !(exc_return & EXC_RETURN_BASIC_FRAME)) ? FPU_FRAME_SIZE : BASIC_FRAME_SIZE;

        /* access of thread or kernel code to the guard */
        bool overflow = (fault & CFSR_DACCVIOL) && (fault & CFSR_MMARVALID) && is_guard(fault_addr, 1, guard);

        /* registers of the thread not saved at the exception entry */
        bool frame_lost = thread && (fault & CFSR_MSTKERR) && is_guard(psp, frame_size, guard);

        /* FPU registers of the thread not saved (lazy stacking) */
        overflow |= frame_lost || ((fault & CFSR_MLSPERR) && is_guard(FPU_FPCAR, FPU_LAZY_SIZE, guard));

        if (!overflow) {
                return 0;
        }

        u32_t exc_num = thread ? 0 : (frame[FRAME_PSR] & PSR_EXC_NUM);
        u32_t regs[FRAME_REGS] = {0};

        if (thread || (exc_num == EXC_NUM_PENDSV)) {
                if (!frame_lost && !is_guard(psp, BASIC_FRAME_SIZE, guard)) {
                        for (int i = 0; i < FRAME_REGS; i++) {
                                regs[i] = ((u32_t *)psp)[i];
                        }
                } else {
                        /* find probable return address, registers are not available */
                        u32_t addr = max(psp + frame_size, guard_end);

                        for (; addr < (guard_end + SEARCH_SIZE); addr += sizeof(u32_t)) {
                                u32_t value = *(u32_t *)addr;
                                if (IS_CODE_ADDRESS(value)) {
                                        regs[FRAME_LR] = value;
                                        break;
                                }
                        }
                }

                /* fault of the thread (also when its context is saved by PendSV) */
                regs[FRAME_PSR] &= ~PSR_EXC_NUM;

        } else {
                /* interrupt handler cannot be continued, system is restarted */
                for (int i = 0; i < FRAME_REGS; i++) {
                        regs[i] = frame[i];
                }
        }

        get_registers_from_stack(regs, _KERNEL_PANIC_DESC_CAUSE_STACKOVF);
        SCB_CFSR = CFSR_MEMFAULTS;

        /* critical section of the kernel cannot be left by the stopped thread */
        u32_t primask, basepri;
        __asm volatile("mrs %0, primask \n mrs %1, basepri" : "=r"(primask), "=r"(basepri));

        if (thread && (primask || basepri)) {
                _kernel_panic_restart();
        }

        /* new context of the thread, FPU registers waiting for lazy stacking are abandoned */
        u32_t *new_frame = (u32_t *)(guard_end + NEW_FRAME_OFFSET);
        new_frame[FRAME_LR] = 0;
        new_frame[FRAME_PC] = (u32_t)_task_infinite_loop & ~1u;
        new_frame[FRAME_PSR] = PSR_THUMB;
        FPU_FPCCR &= ~FPCCR_LSPACT;
        __asm volatile("msr psp, %0" ::"r"(new_frame));

        _task_yield_from_ISR(true);

        if (thread) {
                return EXC_RETURN_THREAD_BASIC;
        }

        /* context switch is started again with the new context (nothing was saved on the main stack) */
        frame[FRAME_LR] = EXC_RETURN_THREAD_BASIC;
        frame[FRAME_PC] = (u32_t)xPortPendSVHandler & ~1u;
        frame[FRAME_PSR] &= ~PSR_IT_ICI;
        return exc_return;
}

#endif

/*==============================================================================
  End of file
==============================================================================*/
