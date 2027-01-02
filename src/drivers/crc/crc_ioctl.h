/*==============================================================================
@file    crc_ioctl.h

@author  Daniel Zorychta

@brief   CRC driver ioctl request codes.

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


==============================================================================*/

/**
@defgroup drv-crc CRC Driver

\section drv-crc-desc Description
Driver handles CRC peripheral installed in the microcontroller.

\section drv-crc-sup-arch Supported architectures
\li stm32f1
\li stm32f4
\li stm32f7
\li stm32h7
\li posix (simulator, the same results as stm32f7 and stm32h7)

\section drv-crc-ddesc Details
\subsection drv-crc-ddesc-num Meaning of major and minor numbers
The major number determines selection of CRC peripheral. Minor number
has no meaning and should be set to 0.

\subsection drv-crc-ddesc-init Driver initialization
To initialize driver the following code can be used:

@code
driver_init("CRC", 0, 0, "/dev/CRC", NULL);
@endcode

\subsection drv-crc-ddesc-release Driver release
To release driver the following code can be used:
@code
driver_release("CRC", 0, 0);
@endcode

\subsection drv-crc-ddesc-cfg Driver configuration
Configuration is limited to selection of CRC polynomial and initial value.
Those options are supported by stm32f7, stm32h7 and posix (32-bit polynomial, the least
significant bit must be 1), other architectures return ENOTSUP. The default
polynomial is 0x04C11DB7 and the initial value 0xFFFFFFFF. New values are used
from the next write.

\subsection drv-crc-ddesc-write Data write
Data to the CRC device can be write as regular file. Calculation starts from the
initial value at each write. Data are processed by 32-bit little-endian words
(the most significant bit first). Bytes which do not fill the whole word are
processed one by one by stm32f7, stm32h7 and posix, stm32f1 and stm32f4 process whole
words only (smaller number of written bytes is returned).

@code
#include <stdio.h>
#include <stdbool.h>
#include <dnx/misc.h>
#include <sys/ioctl.h>

static const char *dev_path = "/dev/CRC";
static const u8_t  buf[] = {0,1,2,3,4,5,6,7,8,9};

GLOBAL_VARIABLES_SECTION {
      u32_t CRC;
};

int_main(crc_ex, STACK_SIZE_2K, int argc, char *argv[])
{
      FILE *dev = fopen(dev_path, "r+");

      if (dev) {
            // calculate CRC
            fseek(dev, 0x0, SEEK_SET);
            fwrite(buf, sizeof(u8_t), sizeof(buf), dev);

            // read CRC
            fseek(dev, 0x0, SEEK_SET);
            fread(&global->CRC, sizeof(u32_t), 1, dev);

            // close device
            fclose(dev);

      } else {
            perror(dev_path);
      }

      return 0;
}
@endcode

\subsection drv-crc-ddesc-read Data read
Data to the CRC device can be read as regular file.

@code
#include <stdio.h>
#include <stdbool.h>
#include <dnx/misc.h>
#include <sys/ioctl.h>

static const char *dev_path = "/dev/CRC";
static const u8_t  buf[] = {0,1,2,3,4,5,6,7,8,9};

GLOBAL_VARIABLES_SECTION {
      u32_t CRC;
};

int_main(crc_ex, STACK_SIZE_2K, int argc, char *argv[])
{
      FILE *dev = fopen(dev_path, "r+");

      if (dev) {
            // calculate CRC
            fseek(dev, 0x0, SEEK_SET);
            fwrite(buf, sizeof(u8_t), sizeof(buf), dev);

            // read CRC
            fseek(dev, 0x0, SEEK_SET);
            fread(&global->CRC, sizeof(u32_t), 1, dev);

            // close device
            fclose(dev);

      } else {
            perror(dev_path);
      }

      return 0;
}
@endcode

@{
*/

#ifndef _CRC_IOCTL_H_
#define _CRC_IOCTL_H_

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
 * @brief  Set CRC polynomial (if supported by CRC peripheral).
 * @param  [WR] const u32_t * polynomial value
 * @return On success 0 is returned, otherwise -1 and @ref errno code is set.
 */
#define IOCTL_CRC__SET_POLYNOMIAL _IOW(CRC, 0x00, const u32_t *)

/**
 * @brief  Set initial CRC value (if supported by CRC peripheral).
 * @param  [WR] const u32_t * initial value
 * @return On success 0 is returned, otherwise -1 and @ref errno code is set.
 */
#define IOCTL_CRC__SET_INITIAL_VALUE _IOW(CRC, 0x01, const u32_t *)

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

#endif /* _CRC_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
