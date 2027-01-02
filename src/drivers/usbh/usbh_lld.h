/*=========================================================================*//**
@file    usbh_lld.h

@author  Daniel Zorychta

@brief   USB host driver: interface of hardware layer.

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

#ifndef _USBH_LLD_H_
#define _USBH_LLD_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "usbh_ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported functions
==============================================================================*/
//==============================================================================
/**
 * @brief  Function prepares the peripheral (clock, power, PHY). Called before
 *         initialization of USB stack. VBUS is disabled when it is controlled
 *         by GPIO.
 *
 * @param  cfg          configuration
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
extern int _USBH_LLD__init(const USBH_config_t *cfg, u8_t *rhport);

//==============================================================================
/**
 * @brief  Function disables VBUS and the peripheral. Called after release of USB
 *         stack.
 */
//==============================================================================
extern void _USBH_LLD__release(void);

//==============================================================================
/**
 * @brief  Function enables VBUS of the port. Called after initialization of USB
 *         stack, before enumeration.
 */
//==============================================================================
extern void _USBH_LLD__power_on(void);

#ifdef __cplusplus
}
#endif

#endif /* _USBH_LLD_H_ */

/*==============================================================================
  End of file
==============================================================================*/
