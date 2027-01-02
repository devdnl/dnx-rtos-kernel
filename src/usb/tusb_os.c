/*=========================================================================*//**
@file    tusb_os.c

@author  Daniel Zorychta

@brief   OS abstraction layer of TinyUSB.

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

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "kernel/kwrapper.h"
#include "tusb_os_custom.h"

/*==============================================================================
  Local macros
==============================================================================*/

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/
//==============================================================================
/**
 * @brief  Convert timeout of TinyUSB to timeout of the kernel.
 *
 * @param  msec         timeout [ms] (UINT32_MAX: wait forever)
 *
 * @return Timeout of kernel.
 */
//==============================================================================
static u32_t timeout(uint32_t msec)
{
        return (msec == UINT32_MAX) ? _WAIT_FOREVER_MS : msec;
}

//==============================================================================
/**
 * @brief  System time.
 *
 * @return Time in milliseconds.
 */
//==============================================================================
uint32_t osal_time_millis(void)
{
        return sys_get_uptime_ms();
}

//==============================================================================
/**
 * @brief  Suspend calling thread.
 *
 * @param  msec         time [ms]
 */
//==============================================================================
void osal_task_delay(uint32_t msec)
{
        sys_sleep_ms(msec);
}

//==============================================================================
/**
 * @brief  Calling thread (host stack checks if it is called by own thread).
 *
 * @return Handle of thread.
 */
//==============================================================================
osal_task_handle_t osal_task_get_current_handle(void)
{
        return _task_get_handle();
}

//==============================================================================
/**
 * @brief  System time (used by ports).
 *
 * @return Time in milliseconds.
 */
//==============================================================================
uint32_t tusb_time_millis_api(void)
{
        return sys_get_uptime_ms();
}

//==============================================================================
/**
 * @brief  Delay (used by ports).
 *
 * @param  ms           time [ms]
 */
//==============================================================================
void tusb_time_delay_ms_api(uint32_t ms)
{
        sys_sleep_ms(ms);
}

//==============================================================================
/**
 * @brief  Initialize lock.
 *
 * @param  ctx          lock
 */
//==============================================================================
void osal_spin_init(osal_spinlock_t *ctx)
{
        UNUSED_ARG1(ctx);
}

//==============================================================================
/**
 * @brief  Release lock.
 *
 * @param  ctx          lock
 */
//==============================================================================
void osal_spin_deinit(osal_spinlock_t *ctx)
{
        UNUSED_ARG1(ctx);
}

//==============================================================================
/**
 * @brief  Begin of code executed without interrupts.
 *
 * @param  ctx          lock
 * @param  in_isr       called from interrupt
 */
//==============================================================================
void osal_spin_lock(osal_spinlock_t *ctx, bool in_isr)
{
        if (!in_isr) {
                sys_critical_section_begin();
        } else {
#if (configNUMBER_OF_CORES > 1)
                /* the thread can be executed by the other core */
                *ctx = taskENTER_CRITICAL_FROM_ISR();
#else
                UNUSED_ARG1(ctx);
#endif
        }
}

//==============================================================================
/**
 * @brief  End of code executed without interrupts.
 *
 * @param  ctx          lock
 * @param  in_isr       called from interrupt
 */
//==============================================================================
void osal_spin_unlock(osal_spinlock_t *ctx, bool in_isr)
{
        if (!in_isr) {
                sys_critical_section_end();
        } else {
#if (configNUMBER_OF_CORES > 1)
                taskEXIT_CRITICAL_FROM_ISR(*ctx);
#else
                UNUSED_ARG1(ctx);
#endif
        }
}

//==============================================================================
/**
 * @brief  Create binary semaphore.
 *
 * @param  semdef       static definition (not used)
 *
 * @return Semaphore or NULL on error.
 */
//==============================================================================
osal_semaphore_t osal_semaphore_create(osal_semaphore_def_t *semdef)
{
        UNUSED_ARG1(semdef);

        ksem_t *sem = NULL;
        return sys_semaphore_create(1, 0, &sem) ? NULL : sem;
}

//==============================================================================
/**
 * @brief  Delete semaphore.
 *
 * @param  sem          semaphore
 *
 * @return On success true is returned.
 */
//==============================================================================
bool osal_semaphore_delete(osal_semaphore_t sem)
{
        return sys_semaphore_destroy(sem) == ESUCC;
}

//==============================================================================
/**
 * @brief  Signal semaphore.
 *
 * @param  sem          semaphore
 * @param  in_isr       called from interrupt
 *
 * @return On success true is returned.
 */
//==============================================================================
bool osal_semaphore_post(osal_semaphore_t sem, bool in_isr)
{
        if (!in_isr) {
                return sys_semaphore_signal(sem) == ESUCC;
        }

        bool woken = false;
        int err = sys_semaphore_signal_from_ISR(sem, &woken);
        sys_thread_yield_from_ISR(woken);

        return err == ESUCC;
}

//==============================================================================
/**
 * @brief  Wait for semaphore.
 *
 * @param  sem          semaphore
 * @param  msec         timeout [ms]
 *
 * @return If semaphore was signaled then true is returned.
 */
//==============================================================================
bool osal_semaphore_wait(osal_semaphore_t sem, uint32_t msec)
{
        return sys_semaphore_wait(sem, timeout(msec)) == ESUCC;
}

//==============================================================================
/**
 * @brief  Clear semaphore.
 *
 * @param  sem          semaphore
 */
//==============================================================================
void osal_semaphore_reset(osal_semaphore_t sem)
{
        sys_semaphore_wait(sem, 0);
}

//==============================================================================
/**
 * @brief  Create mutex.
 *
 * @param  mdef         static definition (not used)
 *
 * @return Mutex or NULL on error.
 */
//==============================================================================
osal_mutex_t osal_mutex_create(osal_mutex_def_t *mdef)
{
        UNUSED_ARG1(mdef);

        kmtx_t *mtx = NULL;
        return sys_mutex_create(KMTX_TYPE_NORMAL, &mtx) ? NULL : mtx;
}

//==============================================================================
/**
 * @brief  Delete mutex.
 *
 * @param  mutex        mutex
 *
 * @return On success true is returned.
 */
//==============================================================================
bool osal_mutex_delete(osal_mutex_t mutex)
{
        return sys_mutex_destroy(mutex) == ESUCC;
}

//==============================================================================
/**
 * @brief  Lock mutex.
 *
 * @param  mutex        mutex
 * @param  msec         timeout [ms]
 *
 * @return On success true is returned.
 */
//==============================================================================
bool osal_mutex_lock(osal_mutex_t mutex, uint32_t msec)
{
        return sys_mutex_lock(mutex, timeout(msec)) == ESUCC;
}

//==============================================================================
/**
 * @brief  Unlock mutex.
 *
 * @param  mutex        mutex
 *
 * @return On success true is returned.
 */
//==============================================================================
bool osal_mutex_unlock(osal_mutex_t mutex)
{
        return sys_mutex_unlock(mutex) == ESUCC;
}

//==============================================================================
/**
 * @brief  Create queue.
 *
 * @param  qdef         parameters of queue
 *
 * @return Queue or NULL on error.
 */
//==============================================================================
osal_queue_t osal_queue_create(osal_queue_def_t *qdef)
{
        kqueue_t *queue = NULL;
        return sys_queue_create(qdef->depth, qdef->item_size, &queue) ? NULL : queue;
}

//==============================================================================
/**
 * @brief  Delete queue.
 *
 * @param  queue        queue
 *
 * @return On success true is returned.
 */
//==============================================================================
bool osal_queue_delete(osal_queue_t queue)
{
        return sys_queue_destroy(queue) == ESUCC;
}

//==============================================================================
/**
 * @brief  Receive item.
 *
 * @param  queue        queue
 * @param  data         item
 * @param  msec         timeout [ms]
 *
 * @return If item was received then true is returned.
 */
//==============================================================================
bool osal_queue_receive(osal_queue_t queue, void *data, uint32_t msec)
{
        return sys_queue_receive(queue, data, timeout(msec)) == ESUCC;
}

//==============================================================================
/**
 * @brief  Send item.
 *
 * @param  queue        queue
 * @param  data         item
 * @param  in_isr       called from interrupt
 *
 * @return On success true is returned.
 */
//==============================================================================
bool osal_queue_send(osal_queue_t queue, const void *data, bool in_isr)
{
        if (!in_isr) {
                return sys_queue_send(queue, data, _WAIT_FOREVER_MS) == ESUCC;
        }

        bool woken = false;
        int err = sys_queue_send_from_ISR(queue, data, &woken);
        sys_thread_yield_from_ISR(woken);

        return err == ESUCC;
}

//==============================================================================
/**
 * @brief  Check if queue is empty.
 *
 * @param  queue        queue
 *
 * @return If queue is empty then true is returned.
 */
//==============================================================================
bool osal_queue_empty(osal_queue_t queue)
{
        size_t items = 0;
        return sys_queue_get_number_of_items(queue, &items) || (items == 0);
}

/*==============================================================================
  End of file
==============================================================================*/
