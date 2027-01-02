/*==============================================================================
@file    drvif.h

@author  Daniel Zorychta

@brief   Driver (module) interface used by kernel and drvset partition.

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

#ifndef _DRVIF_H_
#define _DRVIF_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "kernel/sysapi.h"

/*==============================================================================
  Exported macros
==============================================================================*/
/* module entry and interface import, API_MOD_* macros are defined in drivers/driver.h */
#define _MODULE_NAME(module_name) #module_name

/* minor numbers from _blk_minor are block devices (only when _type is S_IFBLK) */
#define _MODULE_INTERFACE(_modname, _type, _blk_minor)        \
        {                                                     \
                .name = #_modname, .type = _type,             \
                .blk_minor = _blk_minor,                      \
                .IF = {.drv_init = _##_modname##_init,        \
                        .drv_release = _##_modname##_release, \
                        .drv_open = _##_modname##_open,       \
                        .drv_close = _##_modname##_close,     \
                        .drv_write = _##_modname##_write,     \
                        .drv_read = _##_modname##_read,       \
                        .drv_ioctl = _##_modname##_ioctl,     \
                        .drv_stat = _##_modname##_stat,       \
                        .drv_flush = _##_modname##_flush }    \
        }

#define _IMPORT_MODULE_INTERFACE(_modname)                                                                  \
        extern API_MOD_INIT(_modname, void **, u8_t, u8_t, const char *config);                             \
        extern API_MOD_RELEASE(_modname, void *);                                                           \
        extern API_MOD_OPEN(_modname, void *, u32_t);                                                       \
        extern API_MOD_CLOSE(_modname, void *, bool);                                                       \
        extern API_MOD_WRITE(_modname, void *, const u8_t *, size_t, fpos_t *, size_t *, enum vfs_wr_mode); \
        extern API_MOD_READ(_modname, void *, u8_t *, size_t, fpos_t *, size_t *, enum vfs_rd_mode);        \
        extern API_MOD_IOCTL(_modname, void *, int, void *);                                                \
        extern API_MOD_FLUSH(_modname, void *);                                                             \
        extern API_MOD_STAT(_modname, void *, struct vfs_dev_stat *)

/*==============================================================================
  Exported object types
==============================================================================*/
/** driver interface (functions defined by API_MOD_* macros) */
struct _module_if {
        int (*drv_init)(void **drvhdl, u8_t major, u8_t minor, const char *config);
        int (*drv_release)(void *drvhdl);
        int (*drv_open)(void *drvhdl, u32_t flags);
        int (*drv_close)(void *drvhdl, bool force);
        int (*drv_write)(void *drvhdl, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
                enum vfs_wr_mode mode);
        int (*drv_read)(void *drvhdl, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode);
        int (*drv_ioctl)(void *drvhdl, int iorq, void *arg);
        int (*drv_flush)(void *drvhdl);
        int (*drv_stat)(void *drvhdl, struct vfs_dev_stat *info);
};

/** module entry (module registration table) */
struct _module_entry {
        const char *name;
        const mode_t type;    /* S_IFCHR or S_IFBLK */
        const u32_t blk_minor; /* S_IFBLK: the first minor number of block device, lower ones are character devices */
        const struct _module_if IF;
};

/** shared interrupt handler entry (DRV_IRQ_SHARED(), drvset partition) */
struct _drv_irq_shared {
        u32_t irq;              /* IRQ number (IRQn_Type) */
        void (*handler)(void);  /* handler called with other handlers of the same IRQ */
};

#ifdef __cplusplus
}
#endif

#endif /* _DRVIF_H_ */
/*==============================================================================
  End of file
==============================================================================*/
