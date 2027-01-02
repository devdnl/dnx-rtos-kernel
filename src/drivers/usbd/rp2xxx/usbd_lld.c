/*=========================================================================*//**
@file    usbd_lld.c

@author  Daniel Zorychta

@brief   USB device driver: USB controller of RP2040 and RP2350.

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
#include "../usbd_lld.h"
#include "usb/rp2xxx/usb_rp2xxx.h"

#if (__CPU_ARCH__ == rp23xx)
#include "hardware/regs/addressmap.h"
#endif

/*==============================================================================
  Local macros
==============================================================================*/
#define RHPORT    0
#define ENDPOINTS 15

#if (__CPU_ARCH__ == rp23xx)
/* rows CHIPID0..3 of OTP memory: 64-bit random identifier of the chip, 16 bits in each row */
#define CHIPID(n) (((const volatile u16_t *)OTP_DATA_BASE)[n])
#endif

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
 * @brief  Function prepares the controller (clock, timer). Pins of USB have no other
 *         functions.
 *
 * @param  cfg          configuration of device
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USBD_LLD__init(const USBD_config_t *cfg, u8_t *rhport)
{
        UNUSED_ARG1(cfg);

        *rhport = RHPORT;

        return _USB_RP2XXX__init(USB_RP2XXX_ROLE__DEVICE);
}

//==============================================================================
/**
 * @brief  Function disables the controller.
 */
//==============================================================================
void _USBD_LLD__release(void)
{
        _USB_RP2XXX__release();
}

//==============================================================================
/**
 * @brief  Function connects or disconnects the device: pull-up of DP line is
 *         controlled by USB stack.
 *
 * @param  connect      true: connect (not used)
 */
//==============================================================================
void _USBD_LLD__connect(bool connect)
{
        UNUSED_ARG1(connect);
}

//==============================================================================
/**
 * @brief  Function returns number of endpoint numbers of the port (without 0).
 *
 * @param  port         port
 *
 * @return Number of endpoints, 0 when port does not exist.
 */
//==============================================================================
u8_t _USBD_LLD__get_endpoints(USBD_port_t port)
{
        return (port == USBD_PORT__FS) ? ENDPOINTS : 0;
}

//==============================================================================
/**
 * @brief  Function checks if device can work at high speed.
 *
 * @param  cfg          configuration of device (not used)
 *
 * @return Always false.
 */
//==============================================================================
bool _USBD_LLD__is_high_speed(const USBD_config_t *cfg)
{
        UNUSED_ARG1(cfg);

        return false;
}

//==============================================================================
/**
 * @brief  Function sets maximal speed of the peripheral.
 *
 * @param  cfg          configuration of device (not used)
 */
//==============================================================================
void _USBD_LLD__set_speed(const USBD_config_t *cfg)
{
        UNUSED_ARG1(cfg);
}

//==============================================================================
/**
 * @brief  Function returns unique ID of CPU. RP2040 does not have such ID: zeros are
 *         returned.
 *
 * @param  uid          96-bit ID
 */
//==============================================================================
void _USBD_LLD__get_uid(u32_t uid[3])
{
#if (__CPU_ARCH__ == rp23xx)
        uid[0] = ((u32_t)CHIPID(3) << 16) | CHIPID(2);
        uid[1] = ((u32_t)CHIPID(1) << 16) | CHIPID(0);
#else
        uid[0] = 0;
        uid[1] = 0;
#endif
        uid[2] = 0;
}

/*==============================================================================
  End of file
==============================================================================*/
