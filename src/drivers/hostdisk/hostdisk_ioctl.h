/*==============================================================================
File    hostdisk_ioctl.h

Author  Daniel Zorychta

Brief   Host disk driver (POSIX simulator).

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
@defgroup drv-hostdisk HOSTDISK Driver

\section drv-hostdisk-desc Description
Driver gives access to the file of host operating system as to the block
device. Driver is available only in the POSIX simulator. Files are connected
to disks by simulator program options:

@code
dnx-sim --disk 0=romfs.bin:ro --disk 1=sdcard.img --disk 2=flash.img:ro
@endcode

\section drv-hostdisk-sup-arch Supported architectures
\li posix

\section drv-hostdisk-ddesc Details
\subsection drv-hostdisk-ddesc-num Meaning of major and minor numbers
Major number selects host disk (simulator option --disk <major>=<file>).

\subsubsection drv-hostdisk-ddesc-numres Numeration restrictions
Major number: 0-9. Minor number is not used and should be set to 0.

\subsection drv-hostdisk-ddesc-init Driver initialization
To initialize driver the following code can be used:

@code
driver_init("HOSTDISK", 0, 0, "/dev/hd0", NULL);
@endcode

\subsection drv-hostdisk-ddesc-release Driver release
To release driver the following code can be used:
@code
driver_release("HOSTDISK", 0, 0);
@endcode

\subsection drv-hostdisk-ddesc-cfg Driver configuration
Driver can emulate constraints of hardware block devices to test the kernel
block layer: block size (requests must be aligned to block size) and data
buffer alignment (e.g. DMA requirements). Constraints are configured by string
(by default there are no constraints):

@code
modprobe -i HOSTDISK 4 0 /dev/hd4 -c block_size=512,buffer_align=32
@endcode

Requests that do not meet constraints are rejected (EINVAL: position or size
not aligned to block size, EFAULT: data buffer not aligned).

\subsection drv-hostdisk-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_HOSTDISK__CONFIGURE_STR, program `modprobe -c`)
is a list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. Keys not given keep current values (initially no
constraints).

| Key            | Value  | Omitted     | Description |
|----------------|--------|-------------|-------------|
| `block_size`   | number | not changed | emulated block size [bytes], requests must be aligned (0 or 1: no constraint) |
| `buffer_align` | number | not changed | required alignment of data buffer [bytes], power of 2 (0 or 1: no constraint) |
| `fail_after`   | number | not changed | emulated power loss: number of write requests that complete before the next one is interrupted, -1 disarms and restores the power |
| `torn`         | number | not changed | emulated power loss: number of bytes of the interrupted request that reach the disk (0: none) |

@code
modprobe -i HOSTDISK 4 0 /dev/hd4 -c block_size=512,buffer_align=32
@endcode

\subsection drv-hostdisk-ddesc-powerfail Emulated power loss
The key `fail_after` arms the emulation of power loss during a write. After
the given number of write requests (calls of the driver, so after the block
layer split) the next request is interrupted: only its first `torn` bytes reach
the file, the rest is lost. Every following write is dropped without error and
flush does nothing, so the file system works as if the data were written, but
the disk keeps the state from the moment of the power loss. Reads return the
content of the file. The key `fail_after=-1` restores the power (disarms the
emulation), so the file system can be mounted again and checked:

@code
modprobe -c /dev/hd4 fail_after=20,torn=512     # 20 requests complete, the 21st is torn after 512 bytes
umount /mnt/test                                 # data are dropped, the disk keeps the old state
modprobe -c /dev/hd4 fail_after=-1               # power is back
mount /dev/hd4 ext4fs /mnt/test                  # recovery (journal) after the power loss
@endcode

\subsection drv-hostdisk-ddesc-write Data write
The same as regular file.

\subsection drv-hostdisk-ddesc-read Data read
The same as regular file.

@{
*/

#ifndef _HOSTDISK_IOCTL_H_
#define _HOSTDISK_IOCTL_H_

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
/** Driver provides block devices (S_IFBLK). Marker used by adddriver.sh. */
#define _HOSTDISK_BLOCK_DEVICE

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-hostdisk-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_HOSTDISK__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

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

#endif /* _HOSTDISK_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
