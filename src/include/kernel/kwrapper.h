/*==============================================================================
@file    kwrapper.h

@author  Daniel Zorychta

@brief   Kernel wrapper

@note    Copyright (C) 2026  Daniel Zorychta <daniel.zorychta@gmail.com>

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

#ifndef _KWRAPPER_H_
#define _KWRAPPER_H_

#ifdef __DNX_MODULE__
#error "Kernel internal header. Drivers include drivers/driver.h, file systems include fs/fs.h."
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "FreeRTOS.h"
#include "config.h"
#include "kernel/ktypes.h"
#include "kernel/sysapi.h"
#include "lib/sys/types.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include <stdbool.h>

/*==============================================================================
  Exported symbolic constants/macros
==============================================================================*/
/** UNDEFINE MEMORY MANAGEMENT DEFINITIONS LOCALIZED IN FreeRTOS.h file (IMPORTANT!) */
// #undef free
// #undef malloc

/** KERNEL NAME */
#define _KERNEL_NAME    "FreeRTOS"
#define _KERNEL_VERSION tskKERNEL_VERSION_NUMBER

/** OS BASIC DEFINITIONS */
#define _THIS_TASK NULL

/** PRIORITIES */
#define _PRIORITY(prio)    (prio + (configMAX_PRIORITIES / 2))
#define _PRIORITY_LOWEST   (-(int)((configMAX_PRIORITIES / 2) - 1))
#define _PRIORITY_HIGHEST  ((int)((configMAX_PRIORITIES / 2) - 1))
#define _PRIORITY_REALTIME ((int)(configMAX_PRIORITIES / 2))

/** stack size of the smallest task [B] */
#define _STACK_SIZE_TASK_MIN ((size_t)(__OS_TASK_MIN_STACK_DEPTH__) * sizeof(StackType_t))

/*==============================================================================
  Exported types, enums definitions
==============================================================================*/
/*==============================================================================
  Exported object declarations
==============================================================================*/

/*==============================================================================
  Exported function prototypes
==============================================================================*/
extern void _kernel_start(void);
extern clock_t _kernel_get_uptime_ms(void);
extern u64_t _kernel_get_tick_counter(void);
extern int _kernel_get_number_of_tasks(void);
extern void _kernel_scheduler_lock(void);
extern void _kernel_scheduler_unlock(void);
extern void _kernel_release_resources(void);
extern task_t *_kernel_get_idle_task_handle(void);
extern int _task_create(task_func_t, const char *, const size_t, void *, task_t **);
extern size_t _task_stack_depth(size_t);
extern void _task_destroy(task_t *);
extern void _task_exit(void);
extern void _task_suspend(task_t *);
extern void _task_resume(task_t *);
extern bool _task_resume_from_ISR(task_t *);
extern char *_task_get_name(task_t *);
extern int _task_get_priority(task_t *);
extern void _task_set_priority(task_t *, const int);
extern int _task_get_free_stack(task_t *);
extern void _task_yield(void);
extern void _task_yield_from_ISR(bool);
extern void _task_set_storage_pointer(task_t *, u8_t, void *);
extern void _task_pin_core(task_t *taskhdl, u32_t core_mask);
extern int _semaphore_create(size_t, size_t, ksem_t **);
extern int _semaphore_destroy(ksem_t *);
extern int _semaphore_wait(ksem_t *, u32_t);
extern int _semaphore_signal(ksem_t *);
extern int _semaphore_get_value(ksem_t *sem, size_t *value);
extern int _semaphore_wait_from_ISR(ksem_t *, bool *);
extern int _semaphore_signal_from_ISR(ksem_t *, bool *);
extern int _mutex_create(enum kmtx_type, kmtx_t **);
extern int _mutex_destroy(kmtx_t *);
extern int _mutex_lock(kmtx_t *, u32_t);
extern int _mutex_unlock(kmtx_t *);
extern int _mutex_unlock_from_ISR(kmtx_t *mutex, bool *task_woken);
extern int _flag_create(kflag_t **);
extern int _flag_destroy(kflag_t *);
extern int _flag_wait(kflag_t *, u32_t, u32_t);
extern int _flag_set(kflag_t *, u32_t);
extern int _flag_clear(kflag_t *, u32_t);
extern u32_t _flag_get(kflag_t *);
extern u32_t _flag_get_from_ISR(kflag_t *);
extern int _queue_create(size_t, size_t, kqueue_t **);
extern int _queue_destroy(kqueue_t *);
extern int _queue_reset(kqueue_t *);
extern int _queue_send(kqueue_t *, const void *, u32_t);
extern int _queue_send_from_ISR(kqueue_t *, const void *, bool *);
extern int _queue_receive(kqueue_t *, void *, u32_t);
extern int _queue_receive_from_ISR(kqueue_t *, void *, bool *);
extern int _queue_receive_peek(kqueue_t *, void *, u32_t);
extern int _queue_get_number_of_items(kqueue_t *, size_t *);
extern int _queue_get_number_of_items_from_ISR(kqueue_t *, size_t *);
extern int _queue_get_space_available(kqueue_t *, size_t *);
extern void _ISR_disable(void);
extern void _ISR_enable(void);
extern void _sleep_ms(u32_t);

/*==============================================================================
  Exported inline functions
==============================================================================*/
/*
 * NOTE: functions used at each syscall are inline, so only the FreeRTOS function
 *       is called.
 */

//==============================================================================
/**
 * @brief  Function return current task handle object address.
 *
 * @return Current task handle.
 */
//==============================================================================
static inline task_t *_task_get_handle(void)
{
        return xTaskGetCurrentTaskHandle();
}

//==============================================================================
/**
 * @brief  Function return handle of the task running on selected CPU core.
 *
 * @param  cpuid        CPU core
 *
 * @return Task handle.
 */
//==============================================================================
static inline task_t *_task_get_handle_of_core(u8_t cpuid)
{
        return xTaskGetCurrentTaskHandleForCore(cpuid);
}

//==============================================================================
/**
 * @brief  Function return task storage pointer.
 *
 * @param  taskhdl      task handle (NULL for current task)
 * @param  index        storage index
 *
 * @return Storage pointer.
 */
//==============================================================================
static inline void *_task_get_storage_pointer(task_t *taskhdl, u8_t index)
{
        return pvTaskGetThreadLocalStoragePointer(taskhdl, index);
}

//==============================================================================
/**
 * @brief  Function enter to critical section.
 */
//==============================================================================
static inline void _critical_section_begin(void)
{
        taskENTER_CRITICAL();
}

//==============================================================================
/**
 * @brief  Function exit from critical section.
 */
//==============================================================================
static inline void _critical_section_end(void)
{
        taskEXIT_CRITICAL();
}

#ifdef __cplusplus
}
#endif

#endif /* _KWRAPPER_H_ */
/*==============================================================================
  End of file
==============================================================================*/
