/*=========================================================================*//**
@file    tusb_config.h

@author  Daniel Zorychta

@brief   TinyUSB configuration: device stack (USBD driver) and host stack (USBH
         driver).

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

#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"

#if (__CPU_ARCH__ == stm32f1)
#include "stm32fx/compat/stm32f1xx.h" /* type of microcontroller (STM32Cube names) */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/* OS abstraction: tusb_os_custom.h */
#define CFG_TUSB_OS    OPT_OS_CUSTOM
#define CFG_TUSB_DEBUG 0

#if (__CPU_ARCH__ == stm32f1)
#define CFG_TUSB_MCU OPT_MCU_STM32F1
#elif (__CPU_ARCH__ == stm32f4)
#define CFG_TUSB_MCU OPT_MCU_STM32F4
#elif (__CPU_ARCH__ == stm32f7)
#define CFG_TUSB_MCU OPT_MCU_STM32F7
#elif (__CPU_ARCH__ == stm32h7)
#define CFG_TUSB_MCU OPT_MCU_STM32H7
#elif (__CPU_ARCH__ == rp20xx) || (__CPU_ARCH__ == rp23xx)
#define CFG_TUSB_MCU OPT_MCU_RP2040
/* functions are not moved to RAM */
#define __not_in_flash(group)
#elif (__CPU_ARCH__ == posix)
#define CFG_TUSB_MCU         OPT_MCU_NONE
#define TUP_DCD_ENDPOINT_MAX 16
#define TUP_DCD_EDPT_CLOSE_API
#endif

/* clock of the core (used by STM32 ports), see usb_otg.h */
#define SystemCoreClock _USB__get_core_clock()
extern unsigned long _USB__get_core_clock(void);

/* microcontrollers without high speed USB */
#if (__CPU_ARCH__ == stm32f1) || (__CPU_ARCH__ == rp20xx) || (__CPU_ARCH__ == rp23xx)
#define USB_HAVE_HIGH_SPEED 0
#else
#define USB_HAVE_HIGH_SPEED 1
#endif

/* USB device */
#if (__ENABLE_USBD__)
#define CFG_TUD_ENABLED 1
#else
#define CFG_TUD_ENABLED 0
#endif

#define CFG_TUD_ENDPOINT0_SIZE 64
#define CFG_TUD_TASK_QUEUE_SZ  16

#if USB_HAVE_HIGH_SPEED && (__USBD_HIGH_SPEED__)
#define CFG_TUD_MAX_SPEED OPT_MODE_HIGH_SPEED
#else
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED
#endif

/* CPU copies data of FIFO: no requirements of buffers (D-cache, DMA capable memory) */
#define CFG_TUD_DWC2_DMA_ENABLE   0
#define CFG_TUD_DWC2_SLAVE_ENABLE 1
#define CFG_TUD_MEM_DCACHE_ENABLE 0

/* classes */
#define CFG_TUD_CDC            __USBD_CDC_PORTS__
#define CFG_TUD_CDC_RX_BUFSIZE __USBD_CDC_RX_BUF_SIZE__
#define CFG_TUD_CDC_TX_BUFSIZE __USBD_CDC_TX_BUF_SIZE__
#define CFG_TUD_HID            __USBD_HID_INTERFACES__
#define CFG_TUD_HID_EP_BUFSIZE 64

#if (__USBD_MSC_LUNS__ > 0)
#define CFG_TUD_MSC 1

#if (__USBD_MSC_BUF_SIZE__ > 0)
#define CFG_TUD_MSC_EP_BUFSIZE __USBD_MSC_BUF_SIZE__
#elif (__CPU_ARCH__ == stm32f1)
#define CFG_TUD_MSC_EP_BUFSIZE 512
#elif (__CPU_ARCH__ == stm32f7) || (__CPU_ARCH__ == stm32h7)
#define CFG_TUD_MSC_EP_BUFSIZE 32768
#elif (__CPU_ARCH__ == rp20xx) || (__CPU_ARCH__ == rp23xx)
#define CFG_TUD_MSC_EP_BUFSIZE 4096
#else
#define CFG_TUD_MSC_EP_BUFSIZE 16384
#endif

#else
#define CFG_TUD_MSC 0
#endif

/* USB host */
#if (__ENABLE_USBH__)
#define CFG_TUH_ENABLED 1

#if USB_HAVE_HIGH_SPEED && (__USBH_HIGH_SPEED__)
#define CFG_TUH_MAX_SPEED OPT_MODE_HIGH_SPEED
#else
#define CFG_TUH_MAX_SPEED OPT_MODE_FULL_SPEED
#endif

/* CPU copies data of FIFO: no requirements of buffers (D-cache, DMA capable memory) */
#define CFG_TUH_DWC2_DMA_ENABLE   0
#define CFG_TUH_DWC2_SLAVE_ENABLE 1
#define CFG_TUH_MEM_DCACHE_ENABLE 0

#define CFG_TUH_TASK_QUEUE_SZ       16
#define CFG_TUH_ENUMERATION_BUFSIZE 512
#define CFG_TUH_HUB                 __USBH_HUBS__
#define CFG_TUH_MSC                 1
#define CFG_TUH_MSC_MAXLUN          __USBH_MSC_DISKS__

#define CFG_TUH_CDC                 __USBH_SERIAL_PORTS__
#define CFG_TUH_HID                 __USBH_HID_INTERFACES__

#if CFG_TUH_HUB > 0
#define CFG_TUH_DEVICE_MAX __USBH_DEVICES__ /* without hubs */
#else
#define CFG_TUH_DEVICE_MAX 1
#endif

/* tries of configuration: supply of device connected to a hub is not switched off by the next one,
   some devices start longer than the first tries take */
#define CFG_TUH_ENUM_ATTEMPT_MAX 5

/* open endpoints of all devices (with control one: hub 2, disk 3, serial port 4, keyboard with mouse or
   gamepad up to 5) and of the device without address */
#if CFG_TUH_HUB > 0
#define CFG_TUH_DWC2_ENDPOINT_MAX (1 + (2 * CFG_TUH_HUB) + (5 * CFG_TUH_DEVICE_MAX))
#endif

#if CFG_TUH_CDC > 0
#define CFG_TUH_CDC_FTDI   1
#define CFG_TUH_CDC_CP210X 1
#define CFG_TUH_CDC_CH34X  1
#define CFG_TUH_CDC_PL2303 1

#define USBH_SERIAL_BUF_SIZE (USB_HAVE_HIGH_SPEED ? 1024 : 256)

#if (__USBH_SERIAL_RX_BUF_SIZE__ > 0)
#define CFG_TUH_CDC_RX_BUFSIZE __USBH_SERIAL_RX_BUF_SIZE__
#else
#define CFG_TUH_CDC_RX_BUFSIZE USBH_SERIAL_BUF_SIZE
#endif

#if (__USBH_SERIAL_TX_BUF_SIZE__ > 0)
#define CFG_TUH_CDC_TX_BUFSIZE __USBH_SERIAL_TX_BUF_SIZE__
#else
#define CFG_TUH_CDC_TX_BUFSIZE USBH_SERIAL_BUF_SIZE
#endif
#endif
#else
#define CFG_TUH_ENABLED 0
#endif

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _TUSB_CONFIG_H_ */

/*==============================================================================
  End of file
==============================================================================*/
