/*
 * FreeRTOS Kernel V11.1.0
 * Copyright (C) 2020 Amazon.com, Inc. or its affiliates. All Rights Reserved.
 * Copyright (c) 2024 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: MIT AND BSD-3-Clause
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * https://www.FreeRTOS.org
 * https://github.com/FreeRTOS
 *
 */

/*----------------------------------------------------------------------
 * Implementation of functions defined in portable.h for the RP2350 port
 * (Cortex-M33 with FPU, secure state only, 1 or 2 cores). Context switch is the
 * same as in the ARM_CM4F port, support of 2 cores as in the RP2040 port.
 *
 * Context of a task (from the lowest address, pxTopOfStack):
 *   r4-r11, EXC_RETURN, s16-s31 (only if FPU is used by the task),
 *   exception frame (r0-r3, r12, lr, pc, xPSR, s0-s15, FPSCR, reserved).
 *----------------------------------------------------------------------*/

// #pragma GCC optimize("Og")

#include "FreeRTOS.h"
#include "task.h"
#include "port_helper.h"
#include "core_cm33.h"

/* Lowest priority: PendSV, SysTick, inter-processor interrupt */
#define portMIN_INTERRUPT_PRIORITY ((1UL << __NVIC_PRIO_BITS) - 1UL)

/* Constants required to set up the initial stack. */
#define portINITIAL_XPSR (0x01000000)

/* Return to thread mode, process stack, no FPU context, secure state. */
#define portINITIAL_EXC_RETURN (0xfffffffd)

/* For strict compliance with the Cortex-M spec the task start address should
 * have bit-0 clear, as it is loaded into the PC on exit from an ISR. */
#define portSTART_ADDRESS_MASK ((StackType_t)0xfffffffeUL)

/* Let the user override the pre-loading of the initial LR with the address of
 * prvTaskExitError() in case it messes up unwinding of the stack in the
 * debugger. */
#ifdef configTASK_RETURN_ADDRESS
#define portTASK_RETURN_ADDRESS configTASK_RETURN_ADDRESS
#else
#define portTASK_RETURN_ADDRESS prvTaskExitError
#endif

/* Assembler code: r3 = address of pointer to the TCB of the current core,
 * r2 = core number (r1 is not changed). */
#if (configNUMBER_OF_CORES > 1)
#define portLOAD_TCB_POINTER                                          \
        "   ldr  r2, =0xd0000000                  \n" /* SIO CPUID */ \
        "   ldr  r2, [r2]                         \n"                 \
        "   ldr  r3, =pxCurrentTCBs               \n"                 \
        "   add  r3, r3, r2, lsl #2               \n"
#else
#define portLOAD_TCB_POINTER "   ldr  r3, =pxCurrentTCB                \n"
#endif

/*
 * Setup the timer to generate the tick interrupts.
 */
static void vPortSetupTimerInterrupt(void);

/*
 * Exception handlers.
 */
void xPortPendSVHandler(void) __attribute__((naked));
void xPortSysTickHandler(void);
void vPortSVCHandler(void) __attribute__((naked));

/*
 * Start first task is a separate function so it can be tested in isolation.
 */
static void vPortStartFirstTask(void) __attribute__((naked, noreturn));

/*
 * Used to catch tasks that attempt to return from their implementing function.
 */
static void prvTaskExitError(void);

/*-----------------------------------------------------------*/

#if (configNUMBER_OF_CORES > 1)
/* Each core maintains its own interrupt status in the critical nesting
 * variable. This is initialized to 0 to allow vPortEnter/ExitCritical
 * to be called before the scheduler is started */
UBaseType_t uxCriticalNestings[configNUMBER_OF_CORES] = {0};

/* Locks of the kernel (ISR lock, task lock). */
PortLock_t xPortLocks[2] = {0};

/* Main stack of core 1, declared by linker script. */
extern uint32_t __core1_stack_start;
extern uint32_t __core1_stack_size;
#else
static UBaseType_t uxCriticalNesting = 0xaaaaaaaa;
#endif

/*-----------------------------------------------------------*/

/*
 * See header file for description.
 */
StackType_t *pxPortInitialiseStack(StackType_t *pxTopOfStack, TaskFunction_t pxCode, void *pvParameters)
{
        /* Simulate the stack frame as it would be created by a context switch
         * interrupt. */
        pxTopOfStack--;                   /* Offset added to account for the way the MCU uses the stack on entry/exit of
                                             interrupts, and to ensure alignment. */
        *pxTopOfStack = portINITIAL_XPSR; /* xPSR */
        pxTopOfStack--;
        *pxTopOfStack = ((StackType_t)pxCode) & portSTART_ADDRESS_MASK; /* PC */
        pxTopOfStack--;
        *pxTopOfStack = (StackType_t)portTASK_RETURN_ADDRESS; /* LR */
        pxTopOfStack -= 5;                                    /* R12, R3, R2 and R1. */
        *pxTopOfStack = (StackType_t)pvParameters;            /* R0 */
        pxTopOfStack--;
        *pxTopOfStack = portINITIAL_EXC_RETURN;
        pxTopOfStack -= 8; /* R11..R4. */

        return pxTopOfStack;
}

static void prvTaskExitError(void)
{
        /* A function that implements a task must not exit or attempt to return to
         * its caller as there is nothing to return to.  If a task wants to exit it
         * should instead call vTaskDelete( NULL ). */
        while (1) {
                __asm volatile("nop");
        }
}

/*
 * Restore the context of the first task of the core.
 */
void vPortSVCHandler(void)
{
        __asm volatile("   .syntax unified                       \n" //
                portLOAD_TCB_POINTER                                 //
                       "   ldr   r1, [r3]                        \n" /* pxCurrentTCB */
                       "   ldr   r0, [r1]                        \n" /* The first item is the task top of stack. */
                       "   ldmia r0!, {r4-r11, r14}              \n" /* Registers not saved by exception entry. */
                       "   msr   psp, r0                         \n" /* Restore the task stack pointer. */
                       "   isb                                   \n"
                       "   mov   r0, #0                          \n"
                       "   msr   basepri, r0                     \n"
                       "   bx    r14                             \n"
                       "                                         \n"
                       "   .ltorg                                \n");
}

static void vPortStartFirstTask(void)
{
        /* Start the first task. The main stack is used by interrupts from its
         * current position. This also clears the bit that indicates the FPU is in
         * use in case the FPU was used before the scheduler was started - which
         * would otherwise result in the unnecessary leaving of space in the SVC
         * stack for lazy saving of FPU registers. */
        __asm volatile("   .syntax unified                       \n"
                       "   mov  r0, #0                           \n"
                       "   msr  control, r0                      \n"
                       "   isb                                   \n"
                       "   cpsie i                               \n" /* Globally enable interrupts. */
                       "   cpsie f                               \n"
                       "   dsb                                   \n"
                       "   isb                                   \n"
                       "   svc  0                                \n" /* System call to start first task. */
                       "   nop                                   \n"
                       "   b    .                                \n");
}

/*
 * Configuration of interrupts used by the scheduler, each core has own NVIC.
 */
static void prvSetupInterrupts(void)
{
        /* Make PendSV and SysTick the lowest priority interrupts. SVC has the
         * highest one, it is used only to start the first task. */
        NVIC_SetPriority(PendSV_IRQn, portMIN_INTERRUPT_PRIORITY);
        NVIC_SetPriority(SysTick_IRQn, portMIN_INTERRUPT_PRIORITY);
        NVIC_SetPriority(SVCall_IRQn, 0);

#if (configNUMBER_OF_CORES > 1)
        /* FIFO handler receives interrupt from other core. FIFO is not drained here: after the start of
         * core 1 (handshake with bootrom) it can contain only requests of the scheduler. */
        multicore_fifo_clear_irq();
        NVIC_SetPriority(SIO_IRQ_FIFO_IRQn, portMIN_INTERRUPT_PRIORITY);
        NVIC_EnableIRQ(SIO_IRQ_FIFO_IRQn);
#endif
}

#if (configNUMBER_OF_CORES > 1)
static void prvCore1Entry(void)
{
        portDISABLE_INTERRUPTS();
        _cpuctl_init_core();
        prvSetupInterrupts();
        vPortStartFirstTask();
}
#endif

/*
 * See header file for description.
 */
BaseType_t xPortStartScheduler(void)
{
        configASSERT(get_core_num() == configTICK_CORE); /* we must be started on core 0 */

#if (configNUMBER_OF_CORES > 1)
        /*
         * Core 1 needs own main stack: it is used by the start of the scheduler
         * and by all interrupts of this core. The stack of the idle task cannot
         * be used, because it already contains the first context of this task.
         */
        multicore_launch_core1_with_stack(prvCore1Entry, &__core1_stack_start, (size_t)&__core1_stack_size);
#else
        uxCriticalNesting = 0;
#endif

        prvSetupInterrupts();

        /* Start the timer that generates the tick ISR.  Interrupts are disabled
         * here already. */
        vPortSetupTimerInterrupt();

        /* Start the first task. */
        vPortStartFirstTask();

        /* Should not get here! */
        return 0;
}

void vPortEndScheduler(void)
{
        /* Not implemented in ports where there is nothing to return to. */
        while (1) {
        }
}

#if (configNUMBER_OF_CORES > 1)
void vYieldCore(int xCoreID)
{
        /* xCoreID is not used in this function due to this is a dual-core system. The yielding core must be
         * different from the current core. */
        (void)xCoreID;

        configASSERT(xCoreID != (int)portGET_CORE_ID());

        /* Non blocking, will cause interrupt on other core if the queue isn't already full,
         * in which case an IRQ must be pending */
        multicore_fifo_push_nonblocking(0);
}
#else
void vPortEnterCritical(void)
{
        portDISABLE_INTERRUPTS();
        uxCriticalNesting++;
}

void vPortExitCritical(void)
{
        configASSERT(uxCriticalNesting);
        uxCriticalNesting--;

        if (uxCriticalNesting == 0) {
                portENABLE_INTERRUPTS();
        }
}
#endif

void xPortPendSVHandler(void)
{
        /* This is a naked function. */
        __asm volatile("   .syntax unified                       \n"
                       "   mrs   r0, psp                         \n"
                       "   isb                                   \n"
                       "                                         \n"
                       "   tst   r14, #0x10                      \n" /* Is the task using the FPU context? */
                       "   it    eq                              \n" /* If so, push high vfp registers. */
                       "   vstmdbeq r0!, {s16-s31}               \n"
                       "                                         \n"
                       "   stmdb r0!, {r4-r11, r14}              \n" /* Save the core registers. */
                       "                                         \n" //
                portLOAD_TCB_POINTER                                 //
                       "   ldr   r1, [r3]                        \n" /* r1 = pxCurrentTCB of this core */
                       "   str   r0, [r1]                        \n" /* Save the new top of stack. */
                       "                                         \n"
                       "   push  {r3, r14}                       \n"
                       "   mov   r0, %0                          \n"
                       "   msr   basepri, r0                     \n"
                       "   dsb                                   \n"
                       "   isb                                   \n"
                       "   mov   r0, r2                          \n" /* Argument: core number (only 2 cores) */
                       "   bl    vTaskSwitchContext              \n"
                       "   mov   r0, #0                          \n"
                       "   msr   basepri, r0                     \n"
                       "   pop   {r3, r14}                       \n"
                       "                                         \n"
                       "   ldr   r1, [r3]                        \n" /* The first item in pxCurrentTCB is the */
                       "   ldr   r0, [r1]                        \n" /* task top of stack. */
                       "                                         \n"
                       "   ldmia r0!, {r4-r11, r14}              \n" /* Pop the core registers. */
                       "                                         \n"
                       "   tst   r14, #0x10                      \n" /* Is the task using the FPU context? */
                       "   it    eq                              \n" /* If so, pop the high vfp registers too. */
                       "   vldmiaeq r0!, {s16-s31}               \n"
                       "                                         \n"
                       "   msr   psp, r0                         \n"
                       "   isb                                   \n"
                       "   bx    r14                             \n"
                       "                                         \n"
                       "   .ltorg                                \n" ::"i"(configMAX_SYSCALL_INTERRUPT_PRIORITY));
}

void xPortSysTickHandler(void)
{
        UBaseType_t uxPreviousMask = taskENTER_CRITICAL_FROM_ISR();
        traceISR_ENTER();
        {
                /* Increment the RTOS tick. */
                if (xTaskIncrementTick() != pdFALSE) {
                        traceISR_EXIT_TO_SCHEDULER();
                        /* Pend a context switch. */
                        portNVIC_INT_CTRL_REG = portNVIC_PENDSVSET_BIT;
                } else {
                        traceISR_EXIT();
                }
        }
        taskEXIT_CRITICAL_FROM_ISR(uxPreviousMask);
}

/*
 * Setup the systick timer to generate the tick interrupts at the required
 * frequency.
 */
static void vPortSetupTimerInterrupt(void)
{
        SysTick_Config(configCPU_CLOCK_HZ / configTICK_RATE_HZ);
}
