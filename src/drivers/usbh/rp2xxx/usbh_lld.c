/*=========================================================================*//**
@file    usbh_lld.c

@author  Daniel Zorychta

@brief   USB host driver: hardware layer for RP2xxx. Transfers are handled by USB
         stack (hcd_rp2040.c), clock and interrupt by usb_rp2xxx.c.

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
#include "../usbh_lld.h"
#include "usb/rp2xxx/usb_rp2xxx.h"
#include "gpio/gpio_ddi.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define RHPORT      0
#define VBUS_OFF_MS 300 /* supply of the device is switched off, also at restart of the port */

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void set_vbus(bool on);

/*==============================================================================
  Local objects
==============================================================================*/
static USBH_config_t config;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function prepares the controller (clock, timer).
 *
 * @param  cfg          configuration
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USBH_LLD__init(const USBH_config_t *cfg, u8_t *rhport)
{
        if (cfg->port != USBH_PORT__FS) {
                return ENODEV;
        }

        config = *cfg;
        *rhport = RHPORT;

        int err = _USB_RP2XXX__init(USB_RP2XXX_ROLE__HOST);
        if (!err) {
                set_vbus(false);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function disables VBUS and the controller.
 */
//==============================================================================
void _USBH_LLD__release(void)
{
        set_vbus(false);
        _USB_RP2XXX__release();
}

//==============================================================================
/**
 * @brief  Function enables VBUS of the port (when it is controlled by GPIO).
 */
//==============================================================================
void _USBH_LLD__power_on(void)
{
        if (config.vbus_used) {
                sys_sleep_ms(VBUS_OFF_MS);
                set_vbus(true);
        }
}

//==============================================================================
/**
 * @brief  Function controls VBUS switch connected to GPIO (if it is used).
 *
 * @param  on           true: VBUS enabled
 */
//==============================================================================
static void set_vbus(bool on)
{
        if (config.vbus_used) {
                if (on != config.vbus_active_low) {
                        _GPIO_DDI_set_pin(config.vbus_port_idx, config.vbus_pin_idx);
                } else {
                        _GPIO_DDI_clear_pin(config.vbus_port_idx, config.vbus_pin_idx);
                }
        }
}

/*==============================================================================
  End of file
==============================================================================*/
