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

#ifndef PORTMACRO_H
#define PORTMACRO_H

/* *INDENT-OFF* */
#ifdef __cplusplus
extern "C" {
#endif
/* *INDENT-ON* */

#include "port_helper.h"

/*-----------------------------------------------------------
 * Port specific definitions.
 *
 * The settings in this file configure FreeRTOS correctly for the
 * given hardware and compiler.
 *
 * These settings should not be altered.
 *-----------------------------------------------------------
 */

/* Type definitions. */
#define portCHAR       char
#define portFLOAT      float
#define portDOUBLE     double
#define portLONG       long
#define portSHORT      short
#define portSTACK_TYPE uint32_t
#define portBASE_TYPE  long

typedef portSTACK_TYPE StackType_t;
typedef int32_t BaseType_t;
typedef uint32_t UBaseType_t;

#if (configTICK_TYPE_WIDTH_IN_BITS == TICK_TYPE_WIDTH_16_BITS)
typedef uint16_t TickType_t;
#define portMAX_DELAY (TickType_t)0xffff
#elif (configTICK_TYPE_WIDTH_IN_BITS == TICK_TYPE_WIDTH_32_BITS)
typedef uint32_t TickType_t;
#define portMAX_DELAY           (TickType_t)0xffffffffUL

/* 32-bit tick type on a 32-bit architecture, so reads of the tick count do
 * not need to be guarded with a critical section. */
#define portTICK_TYPE_IS_ATOMIC 1
#else
#error configTICK_TYPE_WIDTH_IN_BITS set to unsupported tick type width.
#endif

/*-----------------------------------------------------------*/

/* Architecture specifics. */
#define portSTACK_GROWTH   (-1)
#define portTICK_PERIOD_MS ((TickType_t)1000 / configTICK_RATE_HZ)
#define portBYTE_ALIGNMENT 8
#define portDONT_DISCARD   __attribute__((used))

/*-----------------------------------------------------------*/

/* Scheduler utilities. */
#define portNVIC_INT_CTRL_REG  (*((volatile uint32_t *)0xe000ed04))
#define portNVIC_PENDSVSET_BIT (1UL << 28UL)

#define portYIELD()                                                     \
        do {                                                            \
                /* Set a PendSV to request a context switch. */         \
                portNVIC_INT_CTRL_REG = portNVIC_PENDSVSET_BIT;         \
                                                                        \
                /* Barriers are normally not required but do ensure the \
                 * code is completely within the specified behaviour    \
                 * for the architecture. */                             \
                __asm volatile("dsb" ::: "memory");                     \
                __asm volatile("isb");                                  \
        } while (0)

#define portEND_SWITCHING_ISR(xSwitchRequired)                          \
        do {                                                            \
                if (xSwitchRequired) {                                  \
                        traceISR_EXIT_TO_SCHEDULER();                   \
                        portNVIC_INT_CTRL_REG = portNVIC_PENDSVSET_BIT; \
                } else {                                                \
                        traceISR_EXIT();                                \
                }                                                       \
        } while (0)
#define portYIELD_FROM_ISR(x) portEND_SWITCHING_ISR(x)

/*-----------------------------------------------------------*/

/* Multi-core */
#define portMAX_CORE_COUNT 2

/* Check validity of number of cores specified in config */
#if (configNUMBER_OF_CORES < 1 || portMAX_CORE_COUNT < configNUMBER_OF_CORES)
#error "Invalid number of cores specified in config!"
#endif

#define portCHECK_IF_IN_ISR()                                    \
        ({                                                       \
                uint32_t ulIPSR;                                 \
                __asm volatile("mrs %0, IPSR" : "=r"(ulIPSR)::); \
                (ulIPSR & 0x1FF) > 0;                            \
        })

/*-----------------------------------------------------------*/

/* Interrupts. Priorities above configMAX_SYSCALL_INTERRUPT_PRIORITY are not
 * masked, such interrupts cannot use the kernel. */
static inline __attribute__((always_inline)) uint32_t ulPortRaiseBASEPRI(void)
{
        uint32_t ulOriginalBASEPRI;

        __asm volatile("mrs %0, basepri \n"
                       "msr basepri, %1 \n"
                       "dsb             \n"
                       "isb             \n"
                       : "=&r"(ulOriginalBASEPRI)
                       : "r"(configMAX_SYSCALL_INTERRUPT_PRIORITY)
                       : "memory");

        return ulOriginalBASEPRI;
}

static inline __attribute__((always_inline)) void vPortSetBASEPRI(uint32_t ulNewMaskValue)
{
        __asm volatile("msr basepri, %0" ::"r"(ulNewMaskValue) : "memory");
}

#define portDISABLE_INTERRUPTS()             ((void)ulPortRaiseBASEPRI())
#define portENABLE_INTERRUPTS()              vPortSetBASEPRI(0)
#define portSET_INTERRUPT_MASK()             ulPortRaiseBASEPRI()
#define portCLEAR_INTERRUPT_MASK(ulState)    vPortSetBASEPRI(ulState)
#define portRESTORE_INTERRUPTS(ulState)      vPortSetBASEPRI(ulState)
#define portSET_INTERRUPT_MASK_FROM_ISR()    ulPortRaiseBASEPRI()
#define portCLEAR_INTERRUPT_MASK_FROM_ISR(x) vPortSetBASEPRI(x)

/*-----------------------------------------------------------*/

/* Critical section management. */
#if (configNUMBER_OF_CORES == 1)
extern void vPortEnterCritical(void);
extern void vPortExitCritical(void);
#define portGET_CORE_ID()    0
#define portENTER_CRITICAL() vPortEnterCritical()
#define portEXIT_CRITICAL()  vPortExitCritical()
#else
extern void vYieldCore(int xCoreID);
extern void vTaskEnterCritical(void);
extern void vTaskExitCritical(void);
extern UBaseType_t vTaskEnterCriticalFromISR(void);
extern void vTaskExitCriticalFromISR(UBaseType_t uxSavedInterruptStatus);

#define portGET_CORE_ID()                      get_core_num()
#define portYIELD_CORE(a)                      vYieldCore(a)
#define portENTER_CRITICAL()                   vTaskEnterCritical()
#define portEXIT_CRITICAL()                    vTaskExitCritical()
#define portENTER_CRITICAL_FROM_ISR()          vTaskEnterCriticalFromISR()
#define portEXIT_CRITICAL_FROM_ISR(x)          vTaskExitCriticalFromISR(x)

/* Critical nesting count management. */
extern UBaseType_t uxCriticalNestings[configNUMBER_OF_CORES];
#define portGET_CRITICAL_NESTING_COUNT()       (uxCriticalNestings[portGET_CORE_ID()])
#define portSET_CRITICAL_NESTING_COUNT(x)      (uxCriticalNestings[portGET_CORE_ID()] = (x))
#define portINCREMENT_CRITICAL_NESTING_COUNT() (uxCriticalNestings[portGET_CORE_ID()]++)
#define portDECREMENT_CRITICAL_NESTING_COUNT() (uxCriticalNestings[portGET_CORE_ID()]--)

/* Recursive locks in SRAM based on exclusive access. Hardware spinlocks of SIO
 * are not used: writes to some of other SIO registers release them (errata
 * RP2350-E2). Exclusive access works between cores because EXTEXCLALL bit is set
 * in the ACTLR register (_cpuctl_init_core()). Interrupts shall be masked by the
 * caller. */
typedef struct {
        volatile uint32_t ulOwner; /* core number + 1, 0: lock is free */
        uint32_t ulRecursion;      /* used only by the owner */
} PortLock_t;

#define portISR_LOCK_NUM  0
#define portTASK_LOCK_NUM 1
extern PortLock_t xPortLocks[2];

static inline void vPortLockAcquire(PortLock_t *pxLock)
{
        const uint32_t ulOwner = portGET_CORE_ID() + 1;

        /* only the current core can set its own number, so this read is safe */
        if (pxLock->ulOwner != ulOwner) {
                uint32_t ulTmp;

                __asm volatile("1:  ldaex  %0, [%1]     \n"
                               "    cmp    %0, #0       \n"
                               "    bne    1b           \n"
                               "    strex  %0, %2, [%1] \n"
                               "    cmp    %0, #0       \n"
                               "    bne    1b           \n"
                               "    dmb                 \n"
                               : "=&r"(ulTmp)
                               : "r"(&pxLock->ulOwner), "r"(ulOwner)
                               : "memory", "cc");
        }

        pxLock->ulRecursion++;
}

static inline void vPortLockRelease(PortLock_t *pxLock)
{
        if (--pxLock->ulRecursion == 0) {
                /* store-release: all previous writes are visible to the next owner */
                __asm volatile("stl %0, [%1]" ::"r"(0), "r"(&pxLock->ulOwner) : "memory");
        }
}

#define portGET_ISR_LOCK()      vPortLockAcquire(&xPortLocks[portISR_LOCK_NUM])
#define portRELEASE_ISR_LOCK()  vPortLockRelease(&xPortLocks[portISR_LOCK_NUM])
#define portGET_TASK_LOCK()     vPortLockAcquire(&xPortLocks[portTASK_LOCK_NUM])
#define portRELEASE_TASK_LOCK() vPortLockRelease(&xPortLocks[portTASK_LOCK_NUM])
#endif /* if ( configNUMBER_OF_CORES == 1 ) */

/*-----------------------------------------------------------*/

/* Task function macros as described on the FreeRTOS.org WEB site. */
#define portTASK_FUNCTION_PROTO(vFunction, pvParameters) void vFunction(void *pvParameters)
#define portTASK_FUNCTION(vFunction, pvParameters)       void vFunction(void *pvParameters)

#define portNOP() __asm volatile("nop")

#define portMEMORY_BARRIER() __asm volatile("" ::: "memory")

/* *INDENT-OFF* */
#ifdef __cplusplus
}
#endif
/* *INDENT-ON* */

#endif /* PORTMACRO_H */
