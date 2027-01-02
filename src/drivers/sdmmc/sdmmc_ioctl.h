/*==============================================================================
File    sdmmc_ioctl.h

Author  Daniel Zorychta

Brief   SD/MMC driver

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
@defgroup drv-sdmmc SDMMC Driver

\section drv-sdmmc-desc Description
Driver handles SD/MMC/eMMC cards/chips.

\section drv-sdmmc-sup-arch Supported architectures
\li stm32f4
\li stm32f7
\li stm32h7
\li posix (simulator: card is the host disk selected by key `host_disk`,
    simulator option `--disk <n>=<file>`, file size multiple of 512 bytes;
    without the key or disk the card is not inserted, a disk can be used by
    one driver instance only)

The driver is divided into the common part `sdmmc.c` (module interface,
configuration, card initialization, transfer retries) and the block level
low level driver (`_SDMMC_LLD__*()` functions of `sdmmc.h`): `stm32fx/sdmmc_lld.c`
(ST HAL of stm32f4/f7/h7) and `posix/sdmmc_lld.c`.

\section drv-sdmmc-ddesc Details
\subsection drv-sdmmc-ddesc-num Meaning of major and minor numbers
There is special meaning of major and minor numbers. The major number selects
SD/MMC/eMMC card. There is possibility to use up to 256 SD Cards.
The minor number has no meaning and should be set to 0.

\subsubsection drv-sdmmc-ddesc-numres Numeration restrictions
Major number can be set in range 0 to 255. The minor number should be set to 0.
Each new major number is a new instance of driver.

\subsection drv-sdmmc-ddesc-init Driver initialization
To initialize driver the following code can be used:

@code
driver_init("SDMMC", 0, 0, "/dev/sda", "bus_wide=4,speed_mode=high,hw_flow_ctrl=yes");
@endcode

Card 2:
@code
driver_init("SDMMC", 1, 0, "/dev/sdb", NULL);
@endcode

\subsection drv-sdmmc-ddesc-release Driver release
To release driver the following code can be used:
@code
driver_release("SDMMC", 0, 0);
@endcode
@code
driver_release("SDMMC", 1, 0);
@endcode

\subsection drv-sdmmc-ddesc-cfg Driver configuration
The card is initialized by driver initialization with configuration given by
configuration string of driver_init() (NULL: default values). Configuration
can be changed later by request @ref IOCTL_SDMMC__CONFIGURE (structure @ref
SDMMC_config_t) or @ref IOCTL_SDMMC__CONFIGURE_STR, the card is initialized
again with new configuration (file systems on the card should be unmounted).

\subsection drv-sdmmc-ddesc-cfgstr Configuration string
Configuration string (driver_init(), @ref IOCTL_SDMMC__CONFIGURE_STR, program
`modprobe`) is a list of `key=value` pairs separated by commas, values are
described in @ref IOCTL_DEVICE__CONFIGURE_STR. All keys are set by each
configuration (not given: value of column Omitted). Keys specific for low
level driver (`host_disk`) are not changed by @ref IOCTL_SDMMC__CONFIGURE.

| Key                | Value                                           | Omitted   | Description |
|--------------------|-------------------------------------------------|-----------|-------------|
| `device_type`      | `sd`, `mmc`                                     | `sd`      | card type |
| `clock_edge`       | `rising`, `falling`                             | `rising`  | clock edge of data sampling |
| `bus_wide`         | `1`, `4`, `8`                                   | `1`       | data bus width [bits] |
| `speed_mode`       | `default`, `auto`, `high`, `mmc_ddr`, `sd_ultra` | `default` | bus speed mode |
| `card_timeout`     | number                                          | 500       | card operation timeout [ms] |
| `clock_div`        | number                                          | 1         | clock divider (1..256) |
| `clock_power_save` | bool                                            | no        | clock stopped when bus is idle |
| `hw_flow_ctrl`     | bool                                            | no        | hardware flow control |
| `host_disk`        | number                                          | none      | posix only: host disk of the card (0..9) |

\subsection drv-sdmmc-ddesc-write Data write
Writing data to device is the same as writing data to regular file with some
restrictions: the seek position should be aligned to sector size (512 bytes)
and buffer size should be multiple of 512 bytes.

\subsection drv-sdmmc-ddesc-read Data read
Reading data from device is the same as reading data from regular file with some
restrictions: the seek position should be aligned to sector size (512 bytes)
and buffer size should be multiple of 512 bytes.

\subsection drv-sdmmc-ddesc-mbr Card initialization
There is special ioctl() request (@ref IOCTL_SDIO__INITIALIZE_CARD or
IOCTL_STORAGE__INITIALIZE) that initialize selected SD card. Initialization
can be done on any partition (e.g. sda1) giving the same effect as initialization
on master card file (e.g. sda, sdb). If initialization is already done on
selected partition then is not necessary to initialize remained partitions.

Card initialization example code.

\code
#include <stdio.h>
#include <sys/ioctl.h>

// creating SD card nodes
driver_init("SDMMC", 0, 0, "/dev/sda", NULL);

// SD Card initialization
FILE *f = fopen("/dev/sda", "r+");
if (f) {
        if (ioctl(fileno(f), IOCTL_STORAGE__INITIALIZE) != 0) {
                puts("SD initialization error");
        }

        fclose(f);
}

// file system mount
mkdir("/mnt", 0777);
mount("fatfs", "/dev/sda1", "/mnt", "");

// ...

\endcode

@{
*/

#ifndef _SDMMC_IOCTL_H_
#define _SDMMC_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"
#include "drivers/class/storage/ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Driver provides block devices (S_IFBLK). Marker used by adddriver.sh. */
#define _SDMMC_BLOCK_DEVICE

/**
 *  @brief  Initialize SD/MMC card (OS storage request).
 *  @return On success (card initialized) 0 is returned.
 *          On error (card not initialized) -1 is returned and @ref errno is set.
 */
#define IOCTL_SDMMC__INITIALIZE_CARD IOCTL_STORAGE__INITIALIZE

/**
 *  @brief  SDMMC configuration, the card is initialized again.
 *  @param  [WR] @ref SDMMC_config_t *  SDMMC configuration object.
 *  @return On success 0 is returned.
 *          On error -1 is returned and @ref errno is set.
 */
#define IOCTL_SDMMC__CONFIGURE _IOW(SDMMC, 0x00, SDMMC_config_t *)

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-sdmmc-ddesc-cfgstr. The card is initialized again.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_SDMMC__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/*==============================================================================
  Exported object types
==============================================================================*/
typedef enum {
        SDMMC_DEVICE_TYPE__SD,
        SDMMC_DEVICE_TYPE__MMC,
} SDMMC_device_type_t;

typedef enum {
        SDMMC_CLOCK_EDGE__RISING,
        SDMMC_CLOCK_EDGE__FALLING,
} SDMMC_clock_edge_t;

typedef enum {
        SDMMC_BUS_WIDE__1BIT,
        SDMMC_BUS_WIDE__4BIT,
        SDMMC_BUS_WIDE__8BIT,
} SDMMC_bus_wide_t;

typedef enum {
        SDMMC_SPEED_MODE__DEFAULT,
        SDMMC_SPEED_MODE__AUTO,
        SDMMC_SPEED_MODE__HIGH,
        SDMMC_SPEED_MODE__MMC_DDR,
        SDMMC_SPEED_MODE__SD_ULTRA,
} SDMMC_speed_mode_t;

/**
 * SDMMC module configuration.
 */
typedef struct {
        SDMMC_device_type_t device_type;
        SDMMC_clock_edge_t clock_edge;
        SDMMC_bus_wide_t bus_wide;
        SDMMC_speed_mode_t speed_mode;
        u32_t card_timeout;
        u32_t clock_div;
        bool clock_power_save;
        bool hardware_flow_ctrl;
} SDMMC_config_t;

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

#endif /* _SDMMC_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
