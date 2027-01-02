/*==============================================================================
@file    image_def.c

@author  Daniel Zorychta

@brief   Image definition (IMAGE_DEF) read by the bootrom of RP2350.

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

/*
 * RP2350 does not use the second stage bootloader (boot_stage2 of RP2040). The bootrom searches
 * the first 4 KiB of the flash for a block with the image definition, configures the flash
 * interface (XIP) and starts the image by using the vector table from the beginning of the flash.
 * The block below is the smallest one (RP2350 datasheet, "Minimum Arm IMAGE_DEF"): secure image
 * for ARM cores, without signature and version. Block is located after the vector table (.image_def
 * section of linker script).
 */

/*==============================================================================
  Include files
==============================================================================*/
#include <stdint.h>

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define BLOCK_MARKER_START 0xFFFFDED3U
#define BLOCK_MARKER_END   0xAB123579U

#define ITEM_IMAGE_TYPE   0x42U // size: 1 word
#define ITEM_LAST         0xFFU // size of all items in the next field
#define ITEM_SIZE(words)  ((uint32_t)(words) << 8)
#define ITEM_VALUE(value) ((uint32_t)(value) << 16)

#define IMAGE_TYPE_EXE             (1U << 0)
#define IMAGE_TYPE_SECURITY_SECURE (2U << 4)
#define IMAGE_TYPE_CPU_ARM         (0U << 8)
#define IMAGE_TYPE_CHIP_RP2350     (1U << 12)

/*==============================================================================
  Exported objects
==============================================================================*/
const uint32_t _image_def[5] __attribute__((section(".image_def"), used)) = {
        BLOCK_MARKER_START,
        ITEM_IMAGE_TYPE | ITEM_SIZE(1) |
                ITEM_VALUE(IMAGE_TYPE_EXE | IMAGE_TYPE_SECURITY_SECURE | IMAGE_TYPE_CPU_ARM | IMAGE_TYPE_CHIP_RP2350),
        ITEM_LAST | ITEM_SIZE(1),
        0, // offset of the next block: the only block in the loop
        BLOCK_MARKER_END,
};

/*==============================================================================
  End of file
==============================================================================*/
