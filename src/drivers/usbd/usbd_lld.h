/*=========================================================================*//**
@file    usbd_lld.h

@author  Daniel Zorychta

@brief   USB device driver: interface of hardware layer.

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
         file: doc/license.txt.


*//*==========================================================================*/

#ifndef _USBD_LLD_H_
#define _USBD_LLD_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "usbd_ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
//==============================================================================
/**
 * @brief  Function prepares the peripheral (clock, power, interrupt priority).
 *         Called before initialization of USB stack.
 *
 * @param  cfg          configuration of device
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
extern int _USBD_LLD__init(const USBD_config_t *cfg, u8_t *rhport);

//==============================================================================
/**
 * @brief  Function disables the peripheral. Called after release of USB stack.
 */
//==============================================================================
extern void _USBD_LLD__release(void);

//==============================================================================
/**
 * @brief  Function connects or disconnects the device (external pull-up; pull-up
 *         of the peripheral is controlled by USB stack).
 *
 * @param  connect      true: connect
 */
//==============================================================================
extern void _USBD_LLD__connect(bool connect);

//==============================================================================
/**
 * @brief  Function returns number of endpoint numbers of the port (without 0).
 *
 * @param  port         port
 *
 * @return Number of endpoints, 0 when port does not exist.
 */
//==============================================================================
extern u8_t _USBD_LLD__get_endpoints(USBD_port_t port);

//==============================================================================
/**
 * @brief  Function checks if device can work at high speed.
 *
 * @param  cfg          configuration of device
 *
 * @return If high speed is supported then true is returned.
 */
//==============================================================================
extern bool _USBD_LLD__is_high_speed(const USBD_config_t *cfg);

//==============================================================================
/**
 * @brief  Function sets maximal speed of the peripheral. Called after
 *         initialization of USB stack, before enumeration.
 *
 * @param  cfg          configuration of device
 */
//==============================================================================
extern void _USBD_LLD__set_speed(const USBD_config_t *cfg);

//==============================================================================
/**
 * @brief  Function returns unique ID of CPU.
 *
 * @param  uid          96-bit ID
 */
//==============================================================================
extern void _USBD_LLD__get_uid(u32_t uid[3]);

//==============================================================================
/**
 * @brief  Function returns clock of the bus used by the peripheral (HCLK).
 *         Called also by USB stack (tusb_config.h).
 *
 * @return Frequency [Hz].
 */
//==============================================================================
extern unsigned long _USBD_LLD__get_core_clock(void);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _USBD_LLD_H_ */

/*==============================================================================
  End of file
==============================================================================*/
