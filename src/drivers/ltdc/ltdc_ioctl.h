/*==============================================================================
File    ltdc_ioctl.h

Author  Daniel Zorychta

Brief   LCD-TFT Display Controller module

        Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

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

/**
@defgroup drv-ltdc LTDC Driver

\section drv-ltdc-desc Description
Driver handles LTDC LCD-TFT Display Controller.

\section drv-ltdc-sup-arch Supported architectures
\li stm32f7
\li stm32h7
\li posix (display is shown by the board panel of the simulator in a web browser)

\section drv-ltdc-ddesc Details
\subsection drv-ltdc-ddesc-num Meaning of major and minor numbers
Only major-minor 0-0 numbers can be used.

\subsection drv-ltdc-ddesc-init Driver initialization
To initialize driver the following code can be used:

@code
driver_init("LTDC", 0, 0, "/dev/LTDC0-0", NULL);
@endcode
@code
driver_init("LTDC", 0, 1, "/dev/LTDC0-1", NULL);
@endcode

\subsection drv-ltdc-ddesc-release Driver release
To release driver the following code can be used:
@code
driver_release("LTDC", 0, 0);
@endcode
@code
driver_release("LTDC", 0, 1);
@endcode

\subsection drv-ltdc-ddesc-cfg Driver configuration
Driver can be configured by configuration string (driver_init(), program
`modprobe`) or IOCTL_LTDC__CONFIGURE ioctl() request.

\subsection drv-ltdc-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_LTDC__CONFIGURE_STR, program `modprobe -c`) is
a list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. Keys not given keep current values.

| Key                | Value                                                                        | Omitted     | Description |
|--------------------|------------------------------------------------------------------------------|-------------|-------------|
| `pixel_format`     | `argb8888`, `rgb888`, `rgb565`, `argb1555`, `argb4444`, `l8`, `al44`, `al88` | not changed | pixel format of frame buffer |
| `mem_region`       | name                                                                         | any region  | memory region of frame buffer (DMA capable), e.g. sdram (ignored in simulator) |
| `bg_r`             | number                                                                       | not changed | background color, red (0..255) |
| `bg_g`             | number                                                                       | not changed | background color, green (0..255) |
| `bg_b`             | number                                                                       | not changed | background color, blue (0..255) |
| `framebuffer_addr` | number                                                                       | not changed | address of frame buffer given by user, 0: allocated by driver (mem_region) |
| `framebuffer_size` | number                                                                       | not changed | size of frame buffer given by user [bytes] (at least width × height × pixel size) |

@code
modprobe -c /dev/ltdc pixel_format=rgb565,mem_region=sdram
@endcode

\subsection drv-ltdc-ddesc-write Data write
Writting data to created device modyfi framebuffer pixels.

\subsection drv-ltdc-ddesc-read Data read
Device can be read as regular file.

@{
*/

#ifndef _LTDC_IOCTL_H_
#define _LTDC_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/**
 *  @brief  Configuration IOCTL request.
 *  @param  [WR] LTDC_config_t configuration
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_LTDC__CONFIGURE _IOW(LTDC, 0x00, const LTDC_config_t *)

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-ltdc-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_LTDC__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/**
 *  @brief  Get driver features.
 *  @param  [RD] LTDC_features_t features
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_LTDC__GET_FEATURES _IOR(LTDC, 0x01, LTDC_features_t *)

/*==============================================================================
  Exported object types
==============================================================================*/
typedef enum {
        LTDC_PIXEL_FORMAT__ARGB8888,
        LTDC_PIXEL_FORMAT__RGB888,
        LTDC_PIXEL_FORMAT__RGB565,
        LTDC_PIXEL_FORMAT__ARGB1555,
        LTDC_PIXEL_FORMAT__ARGB4444,
        LTDC_PIXEL_FORMAT__L8,
        LTDC_PIXEL_FORMAT__AL44,
        LTDC_PIXEL_FORMAT__AL88,
        _LTDC_PIXEL_FORMAT__AMOUNT,
} LTDC_pixel_format_t;

typedef struct {
        const char *mem_region_name;      //!< memory region used to create framebuffer (optional)
        void *framebuffer_addr;           //!< framebuffer address given by user (optional)
        uint32_t framebuffer_size;        //!< framebuffer size in bytes (optional)
        LTDC_pixel_format_t pixel_format; //!< pixel format
        uint8_t background_color_R;       //!< framebuffer background color red
        uint8_t background_color_G;       //!< framebuffer background color green
        uint8_t background_color_B;       //!< framebuffer background color blue
} LTDC_config_t;

typedef struct {
        uint16_t width;
        uint16_t height;
        void *framebuffer_addr;
        uint32_t framebuffer_size;
        LTDC_pixel_format_t pixel_format;
        uint8_t bits_per_pixel;
} LTDC_features_t;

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

#endif /* _LTDC_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
