/*=========================================================================*//**
@file    tusb_os_custom.h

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

#ifndef _TUSB_OS_CUSTOM_H_
#define _TUSB_OS_CUSTOM_H_

/*==============================================================================
  Include files
==============================================================================*/
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/*
 * The header is included by sources of TinyUSB: kernel headers are not used
 * here, objects of the kernel are hidden behind pointers (tusb_os.c).
 */

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define OSAL_SPINLOCK_DEF(_name, _int_set) osal_spinlock_t _name

/* the queue is created by the kernel, storage is not defined here */
#define OSAL_QUEUE_DEF(_int_set, _name, _depth, _type) \
        static osal_queue_def_t _name = {.depth = _depth, .item_size = sizeof(_type)}

/*==============================================================================
  Exported object types
==============================================================================*/
/* objects are allocated by the kernel, static definitions are not used */
typedef uint8_t osal_semaphore_def_t;
typedef uint8_t osal_mutex_def_t;
typedef uint32_t osal_spinlock_t; /* saved state of interrupts */

typedef struct {
        uint16_t depth;
        uint16_t item_size;
} osal_queue_def_t;

typedef void *osal_semaphore_t;
typedef void *osal_mutex_t;
typedef void *osal_queue_t;
typedef void *osal_task_handle_t;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
extern uint32_t osal_time_millis(void);
extern void osal_task_delay(uint32_t msec);
extern osal_task_handle_t osal_task_get_current_handle(void);

extern void osal_spin_init(osal_spinlock_t *ctx);
extern void osal_spin_deinit(osal_spinlock_t *ctx);
extern void osal_spin_lock(osal_spinlock_t *ctx, bool in_isr);
extern void osal_spin_unlock(osal_spinlock_t *ctx, bool in_isr);

extern osal_semaphore_t osal_semaphore_create(osal_semaphore_def_t *semdef);
extern bool osal_semaphore_delete(osal_semaphore_t sem);
extern bool osal_semaphore_post(osal_semaphore_t sem, bool in_isr);
extern bool osal_semaphore_wait(osal_semaphore_t sem, uint32_t msec);
extern void osal_semaphore_reset(osal_semaphore_t sem);

extern osal_mutex_t osal_mutex_create(osal_mutex_def_t *mdef);
extern bool osal_mutex_delete(osal_mutex_t mutex);
extern bool osal_mutex_lock(osal_mutex_t mutex, uint32_t msec);
extern bool osal_mutex_unlock(osal_mutex_t mutex);

extern osal_queue_t osal_queue_create(osal_queue_def_t *qdef);
extern bool osal_queue_delete(osal_queue_t queue);
extern bool osal_queue_receive(osal_queue_t queue, void *data, uint32_t msec);
extern bool osal_queue_send(osal_queue_t queue, const void *data, bool in_isr);
extern bool osal_queue_empty(osal_queue_t queue);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _TUSB_OS_CUSTOM_H_ */

/*==============================================================================
  End of file
==============================================================================*/
