/*==============================================================================
File    dci_ioctl.h

Author  Daniel Zorychta

Brief   Digital Camera Interface Driver

        Copyright (C) 2026 Daniel Zorychta <daniel.zorychta>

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
@defgroup drv-dci DCI Driver (Digital Camera Interface)

\section drv-dci-desc Description
Driver handles Digital Camera Interface.

\section drv-dci-sup-arch Supported architectures
\li stm32f4
\li stm32f7
\li stm32h7
\li posix

\section drv-dci-ddesc Details
\subsection drv-dci-ddesc-num Meaning of major and minor numbers
Major number means peripheral number of camera interface (camera0, camera1, etc).
Minor number should be set to 0.

\subsubsection drv-dci-ddesc-numres Numeration restrictions
STM32 processors support only one camera interface, so major number is limited to 0.
In the POSIX simulator the major number selects the camera model of the board
(`DCI:<major>`, see sim-env/README.md), minor number has no meaning and should be
set always to 0.

\subsection drv-dci-ddesc-init Driver initialization
To initialize driver the following code can be used:

@code
driver_init("DCI", 0, 0, "/dev/video", NULL);
@endcode

\subsection drv-dci-ddesc-release Driver release
To release driver the following code can be used:
@code
driver_release("DCI", 0, 0);
@endcode

\subsection drv-dci-ddesc-cfg Driver configuration
Frame parameters are configured statically via configuration files (Configtool).

\subsection drv-dci-ddesc-cfgstr Configuration string
Configuration string of driver_init() (program `modprobe -c`) is a list of
`key=value` pairs separated by commas. Not given keys keep the values of the
configuration.

| Key          | Value  | Omitted       | Description |
|--------------|--------|---------------|-------------|
| `mem_region` | string | any region    | name of the memory region of the JPEG buffer (JPEG mode, DMA capable memory), STM32 only |
| `pattern`    | string | configuration | test image of the simulator: `bars`, `gray`, `grid`, POSIX simulator only |
| `frame_time` | number | configuration | time of one frame in milliseconds (frame rate of the camera), POSIX simulator only |

@code
modprobe -i DCI 0 0 /dev/video -c mem_region=SRAM3
@endcode

\subsection drv-dci-ddesc-write Data write
Writing is not possible.

\subsection drv-dci-ddesc-read Data read
In the uncompressed video format only the full frame can be read at once (the
frame is captured directly to the buffer of the application, so the buffer must
be DMA capable); other transfer sizes are not supported.

In the JPEG mode the frame is captured to the buffer of the driver
(`__DCI_JPEG_TRANSFER_SIZE__` bytes) and read() returns the length of the
compressed frame (the buffer of the application can be smaller: the frame is
truncated). The length is taken from the DMA counter after the frame interrupt
(the last words of the frame are flushed from the FIFOs of the DCMI and DMA to
the buffer). The JPEG stream must end with the EOI marker, otherwise the frame
is reported as broken (`EIO`). A frame bigger than the buffer of the driver is
reported by `EFBIG`.

Data lost by the camera interface (overrun of the DCMI FIFO: the DMA does not
keep up, e.g. because of the load of the bus of the external SDRAM) and
synchronization errors are reported by `EIO`, so a damaged frame is never
returned as a valid one.

\subsubsection drv-dci-ddesc-read-sdram JPEG buffer in external SDRAM (stm32f4, stm32f7, stm32h7)
The buffer of the JPEG frame can be placed in the SDRAM: the memory port of the
DMA has access to the FMC. The region is selected by the configuration string
`mem_region=<name>` - the name of the heap region registered by the EMI driver
(region of the type `HEAP`, regions `NOHEAP` are not allocated by the kernel).
In the SDRAM the buffer can be bigger, up to 262140 bytes (the limit of the DMA
counter: 65535 words).

\subsubsection drv-dci-ddesc-read-errata DMA2 limitation of STM32F4
The DCMI is served by the DMA2 only. The errata sheets of STM32F4 describe data
corruption of DMA2 when an AHB peripheral (DCMI) and APB2 peripherals (e.g.
SDIO, SPI1, USART1/6, ADC) are served by DMA2 at the same time. Workaround of
the errata: do not use DMA2 transfers of APB2 peripherals during the capture
(e.g. do not write to the SD card while the frame is captured).

\subsection drv-dci-ddesc-sim POSIX simulator
The simulator reads frames from the camera model of the board
(`dci.attach("DCI:<major>", camera)` in the board script, e.g. the OV2640 or
OV5640 model, see sim-env/README.md). Without the model the driver returns a
test image (constant frame) of the configured resolution, so the camera
application can be tested without the board description.

\subsection drv-dci-ddesc-ioctl Driver parameters
User can get current driver parameters (related with frame size) by using
ioctl() function with IOCTL_DCI__GET_PARAMS request.

@{
*/

#ifndef _DCI_IOCTL_H_
#define _DCI_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/**
 * @brief  Get image parameters.
 * @param  [RD] @ref DCI_params_t*        image parameters
 * @return On success 0 is returned, otherwise -1 and @ref errno code is set.
 */
#define IOCTL_DCI__GET_PARAMS _IOR(DCI, 0x00, DCI_params_t *)

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct {
        u16_t x_resolution;   /*!< X camera resolution */
        u16_t y_resolution;   /*!< Y camera resolution */
        u8_t bytes_per_pixel; /*!< Bytes per pixel     */
        bool JPEG_mode;       /*!< JPEG mode           */
} DCI_params_t;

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

#endif /* _DCI_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
