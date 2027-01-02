/*==============================================================================
@file    owfs.c

@author  Daniel Zorychta

@brief   1-Wire file system: devices of 1-Wire bus (ONEWIRE driver) are
         directories with files of their properties (temperature sensors).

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
 * Mount example (1-Wire bus /dev/ow1 of ONEWIRE driver):
 *      mount("owfs", "/dev/ow1", "/mnt/ow", "");
 *      mount("owfs", "/dev/ow1", "/mnt/ow", "cache=30,dircache=10");
 *
 * Options:
 *      cache=<s>       validity of measured temperature (default 10 s), the
 *                      directory "uncached" always measures
 *      dircache=<s>    validity of the device list (default 5 s), the list
 *                      is created by SEARCH ROM (ALARM SEARCH: "alarm")
 *      retries=<n>     repetitions of reading with CRC error and of search
 *                      (default 1, 0..10)
 *      resolution=<n>  resolution 9..12 bits of all temperature sensors with
 *                      configurable resolution, it is set at the first
 *                      measurement of sensor and stored in EEPROM if it is
 *                      different (default: resolution of sensor is used),
 *                      the file "resolution" changes it until next mount
 *
 * Structure (names as in owfs of Linux):
 *      /<FF.SSSSSSSSSSSS>/     device: family code and serial number (hex)
 *              address         ROM code (16 hex digits, bus order)
 *              crc8            CRC of ROM code
 *              family          family code
 *              id              serial number
 *              present         1: device found by the last search
 *              type            device name (e.g. DS18B20)
 *      temperature sensors (DS18S20, DS1822, DS18B20, DS1825, DS28EA00):
 *              temperature     temperature [C] (resolution of sensor)
 *              temperature9..12  temperature measured with selected
 *                              resolution (not DS18S20), the resolution of
 *                              sensor is not changed
 *              resolution      resolution 9..12 bits (rw, not DS18S20)
 *              temphigh        alarm threshold TH [C] (rw)
 *              templow         alarm threshold TL [C] (rw)
 *              power           1: external power, 0: parasite power
 *      EEPROM memories (DS2431: 128 B, DS2433/DS24B33: 512 B, DS28EC20: 2560 B):
 *              memory          whole memory (rw, binary, size of memory)
 *              pages/page.N    pages of 32 bytes (rw, binary)
 *
 *      /alarm/                 devices found by ALARM SEARCH
 *      /uncached/              devices, temperature is always measured, the
 *                              device is always searched (the device list
 *                              is valid dircache seconds)
 *      /simultaneous/temperature
 *                              write 1: conversion of all sensors of the
 *                              bus (SKIP ROM), following reads of
 *                              temperature do not wait for conversion;
 *                              read: 1 if the conversion is valid (cache)
 *
 * Written values (resolution, temphigh, templow) are stored in EEPROM of
 * sensor. EEPROM is written by rows of scratchpad (DS2431: 8 bytes, other:
 * 32 bytes, rows written partially are completed by data of memory), each
 * row is verified (scratchpad and end of programming), rows without change
 * are not written; write protected page (DS2431, DS28EC20) returns EACCES,
 * page in EPROM mode accepts only changes of bits 1 to 0. The memory files
 * have fixed size (write does not truncate the file). Write of 32 bytes
 * takes about 0.1 s (1-Wire standard speed). Parasite powered sensors are found by READ POWER SUPPLY, the
 * conversion and EEPROM write use the strong pull-up of master.
 */

/*==============================================================================
  Include files
==============================================================================*/
#include "fs/fs.h"
#include "onewire/onewire_ioctl.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define NAME_LEN    16 /* "FF.SSSSSSSSSSSS" + 0 */
#define VALUE_LEN   24
#define DIR_ALARM   "alarm"
#define DIR_UNCACH  "uncached"
#define DIR_SIMUL   "simultaneous"
#define FILE_SIMUL  "temperature"
#define DEF_CACHE   10
#define DEF_DCACHE  5
#define DEF_RETRIES 1
#define MAX_RETRIES 10
#define COPY_MS     10
#define POLL_MS     10
#define T85         (85 * 16)

#define CMD_CONVERT    0x44
#define CMD_WRITE_SP   0x4E
#define CMD_READ_SP    0xBE
#define CMD_COPY_SP    0x48
#define CMD_READ_POWER 0xB4
#define SEARCH_ALL     0xF0
#define SEARCH_ALARM   0xEC

#define CMD_MEM_WRITE_SP 0x0F
#define CMD_MEM_READ_SP  0xAA
#define CMD_MEM_COPY_SP  0x55
#define CMD_MEM_READ     0xF0
#define PROG_MS          12 /* EEPROM programming time (10 ms) with margin */
#define PAGE_SIZE        32
#define PROT_WRITE       0x55 /* page protection: write protected */
#define PROT_EPROM       0xAA /* page protection: EPROM mode */

#define MODE_DIR (S_IFDIR | S_IRUSR | S_IXUSR | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH)
#define MODE_RO  (S_IFREG | S_IRUSR | S_IRGRP | S_IROTH)
#define MODE_RW  (S_IFREG | S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH)

/*==============================================================================
  Local object types
==============================================================================*/
/* files of device */
typedef enum {
        F_ADDRESS,
        F_CRC8,
        F_FAMILY,
        F_ID,
        F_PRESENT,
        F_TYPE,
        F_TEMP,
        F_TEMP9,
        F_TEMP10,
        F_TEMP11,
        F_TEMP12,
        F_RES,
        F_TH,
        F_TL,
        F_POWER,
        F_MEMORY,
        F_PAGES,
        _F_COUNT,
} file_id_t;

/* properties of files */
#define FP_COMMON 0x01 /* all devices */
#define FP_TEMP   0x02 /* temperature sensors */
#define FP_RES    0x04 /* sensors with resolution (not DS18S20) */
#define FP_RW     0x08 /* writable */
#define FP_MEM    0x10 /* EEPROM memories */
#define FP_DIR    0x20 /* directory */

typedef struct {
        const char *name;
        u8_t prop;
} file_desc_t;

static const file_desc_t FILES[_F_COUNT] = {
        [F_ADDRESS] = {"address", FP_COMMON},
        [F_CRC8] = {"crc8", FP_COMMON},
        [F_FAMILY] = {"family", FP_COMMON},
        [F_ID] = {"id", FP_COMMON},
        [F_PRESENT] = {"present", FP_COMMON},
        [F_TYPE] = {"type", FP_COMMON},
        [F_TEMP] = {"temperature", FP_TEMP},
        [F_TEMP9] = {"temperature9", FP_TEMP | FP_RES},
        [F_TEMP10] = {"temperature10", FP_TEMP | FP_RES},
        [F_TEMP11] = {"temperature11", FP_TEMP | FP_RES},
        [F_TEMP12] = {"temperature12", FP_TEMP | FP_RES},
        [F_RES] = {"resolution", FP_TEMP | FP_RES | FP_RW},
        [F_TH] = {"temphigh", FP_TEMP | FP_RW},
        [F_TL] = {"templow", FP_TEMP | FP_RW},
        [F_POWER] = {"power", FP_TEMP},
        [F_MEMORY] = {"memory", FP_MEM | FP_RW},
        [F_PAGES] = {"pages", FP_MEM | FP_DIR},
};

/* families of devices */
#define FAM_TEMP     0x01 /* temperature sensor */
#define FAM_TEMP_RES 0x02 /* configurable resolution */
#define FAM_MEM      0x04 /* EEPROM memory */

typedef struct {
        u8_t family;
        u8_t caps;
        const char *type;
        u16_t mem_size;  /* EEPROM: size of memory */
        u8_t row;        /* EEPROM: size of scratchpad (written row) */
        u8_t prot_pages; /* EEPROM: pages of protection register (0: no protection) */
        u16_t prot_base; /* EEPROM: address of the first protection register */
} family_desc_t;

static const family_desc_t FAMILIES[] = {
        {.family = 0x10, .caps = FAM_TEMP, .type = "DS18S20"},
        {.family = 0x22, .caps = FAM_TEMP | FAM_TEMP_RES, .type = "DS1822"},
        {.family = 0x28, .caps = FAM_TEMP | FAM_TEMP_RES, .type = "DS18B20"},
        {.family = 0x3B, .caps = FAM_TEMP | FAM_TEMP_RES, .type = "DS1825"},
        {.family = 0x42, .caps = FAM_TEMP | FAM_TEMP_RES, .type = "DS28EA00"},
        {.family = 0x2D,
                .caps = FAM_MEM,
                .type = "DS2431",
                .mem_size = 128,
                .row = 8,
                .prot_pages = 1,
                .prot_base = 0x80},
        {.family = 0x23, .caps = FAM_MEM, .type = "DS2433", .mem_size = 512, .row = 32},
        {.family = 0x43,
                .caps = FAM_MEM,
                .type = "DS28EC20",
                .mem_size = 2560,
                .row = 32,
                .prot_pages = 8,
                .prot_base = 0xA00},
};

/* list of devices (search result) */
typedef struct {
        u8_t (*rom)[8];
        size_t count;
        size_t capacity;
        clock_t time;
        bool valid;
} devlist_t;

/* cached data of device */
typedef struct devinfo {
        struct devinfo *next;
        u8_t rom[8];
        i8_t parasite; /* -1: unknown */
        bool temp_valid;
        bool res_ok; /* resolution of mount option is set */
        i32_t temp;  /* 1/16 C */
        clock_t temp_time;
} devinfo_t;

typedef struct {
        kfile_t *bus;
        kmtx_t *mtx;
        devlist_t all;
        devlist_t alarm;
        devinfo_t *info;
        u32_t cache_ms;
        u32_t dcache_ms;
        u8_t retries;
        u8_t res; /* forced resolution (0: not used) */
        bool simul_valid;
        clock_t simul_time;
        u32_t opened;
} owfs_t;

/* path */
typedef enum {
        P_ROOT,
        P_ALARM,
        P_UNCACHED,
        P_SIMUL,
        P_SIMUL_FILE,
        P_DEV,
        P_DEV_FILE,
        P_PAGES,
        P_PAGE,
} path_type_t;

typedef struct {
        path_type_t type;
        bool uncached;
        u8_t rom[8];
        file_id_t file;
        u16_t page;
} path_t;

/* opened file */
typedef struct {
        path_t path;
        u32_t flags;
        bool filled;
        u8_t len;
        char value[VALUE_LEN];
} ofile_t;

/* opened directory */
typedef struct {
        path_t path;
        u8_t (*rom)[8];
        size_t count;
        char name[NAME_LEN];
} odir_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int parse_path(owfs_t *hdl, const char *path, path_t *p);
static int file_read_value(owfs_t *hdl, ofile_t *f);
static int file_write_value(owfs_t *hdl, ofile_t *f, const char *str);
static int simultaneous(owfs_t *hdl);
static const family_desc_t *get_family(u8_t family);
static bool has_file(const family_desc_t *fam, int file);
static bool is_memory(const path_t *p, u32_t *base, u32_t *size);
static int mem_read(owfs_t *hdl, const u8_t rom[8], u32_t addr, u8_t *dst, size_t len);
static int mem_write(owfs_t *hdl, const u8_t rom[8], u32_t addr, const u8_t *src, size_t len);

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize file system.
 *
 * @param[out]          **fs_handle             file system allocated memory
 * @param[in ]           *src_path              1-Wire bus device (ONEWIRE driver)
 * @param[in ]           *opts                  file system options (can be NULL)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_INIT(owfs, void **fs_handle, const char *src_path, const char *opts)
{
        if (isstrempty(src_path)) {
                return EINVAL;
        }

        int err = sys_zalloc(sizeof(owfs_t), fs_handle);
        if (err) {
                return err;
        }

        owfs_t *hdl = *fs_handle;

        hdl->cache_ms = max(0, sys_opt_get_int(opts, "cache", DEF_CACHE)) * 1000;
        hdl->dcache_ms = max(0, sys_opt_get_int(opts, "dircache", DEF_DCACHE)) * 1000;

        int retries = sys_opt_get_int(opts, "retries", DEF_RETRIES);
        int res = sys_opt_get_int(opts, "resolution", 0);

        if ((retries < 0) || (retries > MAX_RETRIES) || ((res != 0) && ((res < 9) || (res > 12)))) {
                sys_free(fs_handle);
                return EINVAL;
        }

        hdl->retries = retries;
        hdl->res = res;

        err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &hdl->mtx);

        if (!err) {
                err = sys_fopen(src_path, O_RDWR, 0, &hdl->bus);
        }

        /* the device must be 1-Wire bus */
        if (!err) {
                bool presence;
                err = sys_ioctl(hdl->bus, IOCTL_ONEWIRE__RESET, &presence);
                if (err && (err != EIO)) {
                        err = ENODEV;
                }
                if (err == EIO) {
                        err = ESUCC; /* line shorted: bus can be repaired */
                }
        }

        if (err) {
                if (hdl->bus) {
                        sys_fclose(hdl->bus);
                }
                if (hdl->mtx) {
                        sys_mutex_destroy(hdl->mtx);
                }
                sys_free(fs_handle);
        }

        return err;
}

//==============================================================================
/**
 * @brief Release file system.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_RELEASE(owfs, void *fs_handle)
{
        owfs_t *hdl = fs_handle;

        int err = sys_mutex_lock(hdl->mtx, 100);
        if (!err) {
                if (hdl->opened) {
                        sys_mutex_unlock(hdl->mtx);
                        return EBUSY;
                }

                sys_fclose(hdl->bus);

                if (hdl->all.rom) {
                        sys_free(cast(void **, &hdl->all.rom));
                }
                if (hdl->alarm.rom) {
                        sys_free(cast(void **, &hdl->alarm.rom));
                }

                while (hdl->info) {
                        devinfo_t *next = hdl->info->next;
                        sys_free(cast(void **, &hdl->info));
                        hdl->info = next;
                }

                kmtx_t *mtx = hdl->mtx;
                sys_mutex_unlock(mtx);
                sys_mutex_destroy(mtx);
                sys_free(&fs_handle);
        }

        return err;
}

//==============================================================================
/**
 * @brief Open file.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[out]          *fhdl                   file handle
 * @param[out]          *fpos                   file position
 * @param[in]           *path                   file path
 * @param[in]            flags                  file open flags
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_OPEN(owfs, void *fs_handle, void **fhdl, fpos_t *fpos, const char *path, u32_t flags)
{
        owfs_t *hdl = fs_handle;

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (err) {
                return err;
        }

        path_t p;
        err = parse_path(hdl, path, &p);

        if (!err) {
                bool rw = ((p.type == P_DEV_FILE) && (FILES[p.file].prop & FP_RW)) || (p.type == P_SIMUL_FILE) ||
                        (p.type == P_PAGE);
                bool wr = (flags & O_ACCMODE) != O_RDONLY;
                bool dir = (p.type != P_DEV_FILE) && (p.type != P_SIMUL_FILE) && (p.type != P_PAGE);

                if (dir && wr) {
                        err = EISDIR;
                } else if (wr && !rw) {
                        err = EACCES;
                }
        }

        if (!err) {
                err = sys_zalloc(sizeof(ofile_t), fhdl);
                if (!err) {
                        ofile_t *f = *fhdl;
                        f->path = p;
                        f->flags = flags;
                        *fpos = 0;
                        hdl->opened++;
                }
        }

        sys_mutex_unlock(hdl->mtx);

        return err;
}

//==============================================================================
/**
 * @brief Close file.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *fhdl                   file handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_CLOSE(owfs, void *fs_handle, void *fhdl)
{
        owfs_t *hdl = fs_handle;

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                if (hdl->opened) {
                        hdl->opened--;
                }
                sys_free(&fhdl);
                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief Write data to the file (value is written by one write).
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *fhdl                   file handle
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ]          *fpos                   position in file
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           mode                   write mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_WRITE(owfs, void *fs_handle, void *fhdl, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        owfs_t *hdl = fs_handle;
        ofile_t *f = fhdl;

        if (count == 0) {
                *wrcnt = 0;
                return ESUCC;
        }

        /* binary file of EEPROM (written up to the end of memory) */
        u32_t base, size;
        if (is_memory(&f->path, &base, &size)) {
                if (*fpos >= size) {
                        return ENOSPC;
                }

                size_t n = min(count, cast(size_t, size - *fpos));

                int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
                if (!err) {
                        err = mem_write(hdl, f->path.rom, base + *fpos, src, n);
                        if (!err) {
                                *wrcnt = n;
                        }
                        sys_mutex_unlock(hdl->mtx);
                }

                return err;
        }

        char str[VALUE_LEN];
        if (count >= sizeof(str)) {
                return EINVAL;
        }
        memcpy(str, src, count);
        str[count] = '\0';

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                err = file_write_value(hdl, f, str);
                if (!err) {
                        *wrcnt = count;
                        f->filled = false;
                }
                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief Read data from file.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *fhdl                   file handle
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ]          *fpos                   position in file
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           mode                   read mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_READ(owfs, void *fs_handle, void *fhdl, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt,
        enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        owfs_t *hdl = fs_handle;
        ofile_t *f = fhdl;

        if ((f->path.type != P_DEV_FILE) && (f->path.type != P_SIMUL_FILE) && (f->path.type != P_PAGE)) {
                return EISDIR;
        }

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (err) {
                return err;
        }

        /* binary file of EEPROM */
        u32_t base, size;
        if (is_memory(&f->path, &base, &size)) {
                *rdcnt = 0;
                if (*fpos < size) {
                        size_t n = min(count, cast(size_t, size - *fpos));
                        err = mem_read(hdl, f->path.rom, base + *fpos, dst, n);
                        if (!err) {
                                *rdcnt = n;
                        }
                }

                sys_mutex_unlock(hdl->mtx);
                return err;
        }

        /* value is measured at read of the file beginning */
        if (!f->filled || (*fpos == 0)) {
                err = file_read_value(hdl, f);
                f->filled = !err;
        }

        if (!err) {
                if (*fpos >= f->len) {
                        *rdcnt = 0;
                } else {
                        size_t n = min(count, cast(size_t, f->len - *fpos));
                        memcpy(dst, f->value + *fpos, n);
                        *rdcnt = n;
                }
        }

        sys_mutex_unlock(hdl->mtx);

        return err;
}

//==============================================================================
/**
 * @brief IO operations on files.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *fhdl                   file handle
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_IOCTL(owfs, void *fs_handle, void *fhdl, int request, void *arg)
{
        UNUSED_ARG4(fs_handle, fhdl, request, arg);
        return ENOTSUP;
}

//==============================================================================
/**
 * @brief Flush file data.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *fhdl                   file handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_FLUSH(owfs, void *fs_handle, void *fhdl)
{
        UNUSED_ARG2(fs_handle, fhdl);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Return file status.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *fhdl                   file handle
 * @param[out]          *stat                   file status
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_FSTAT(owfs, void *fs_handle, void *fhdl, struct stat *stat)
{
        UNUSED_ARG1(fs_handle);

        ofile_t *f = fhdl;

        memset(stat, 0, sizeof(*stat));

        u32_t base, size;
        if (is_memory(&f->path, &base, &size)) {
                stat->st_mode = MODE_RW;
                stat->st_size = size;
        } else if (f->path.type == P_DEV_FILE) {
                stat->st_mode = (FILES[f->path.file].prop & FP_RW) ? MODE_RW : MODE_RO;
        } else if (f->path.type == P_SIMUL_FILE) {
                stat->st_mode = MODE_RW;
        } else {
                stat->st_mode = MODE_DIR;
        }

        time_t t = 0;
        sys_gettime(&t);
        stat->st_mtime = t;
        stat->st_ctime = t;

        return ESUCC;
}

//==============================================================================
/**
 * @brief Return file/dir status.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *path                   file path
 * @param[out]          *stat                   file status
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_STAT(owfs, void *fs_handle, const char *path, struct stat *stat)
{
        void *fhdl = NULL;
        fpos_t fpos = 0;

        int err = _owfs_open(fs_handle, &fhdl, &fpos, path, O_RDONLY);
        if (!err) {
                err = _owfs_fstat(fs_handle, fhdl, stat);
                _owfs_close(fs_handle, fhdl);
        }

        return err;
}

//==============================================================================
/**
 * @brief Create directory (not supported).
 */
//==============================================================================
API_FS_MKDIR(owfs, void *fs_handle, const char *path, mode_t mode)
{
        UNUSED_ARG3(fs_handle, path, mode);
        return EROFS;
}

//==============================================================================
/**
 * @brief Create pipe (not supported).
 */
//==============================================================================
API_FS_MKFIFO(owfs, void *fs_handle, const char *path, mode_t mode)
{
        UNUSED_ARG3(fs_handle, path, mode);
        return EROFS;
}

//==============================================================================
/**
 * @brief Create node for driver file (not supported).
 */
//==============================================================================
API_FS_MKNOD(owfs, void *fs_handle, const char *path, const dev_t dev)
{
        UNUSED_ARG3(fs_handle, path, dev);
        return EROFS;
}

//==============================================================================
/**
 * @brief  Function copies list of devices.
 *
 * @param  list         list
 * @param  od           opened directory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int copy_list(const devlist_t *list, odir_t *od)
{
        od->count = list->count;
        if (od->count == 0) {
                return ESUCC;
        }

        int err = sys_malloc(od->count * 8, cast(void **, &od->rom));
        if (!err) {
                memcpy(od->rom, list->rom, od->count * 8);
        }

        return err;
}

static int refresh(owfs_t *hdl, devlist_t *list, u8_t cmd, bool force);
static int search(owfs_t *hdl, devlist_t *list, u8_t cmd);

//==============================================================================
/**
 * @brief Open directory.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *path                   name of opened directory
 * @param[in ]          *dir                    directory object
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_OPENDIR(owfs, void *fs_handle, const char *path, kdir_t *dir)
{
        owfs_t *hdl = fs_handle;

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (err) {
                return err;
        }

        path_t p;
        err = parse_path(hdl, path, &p);

        if (!err && ((p.type == P_DEV_FILE) || (p.type == P_SIMUL_FILE) || (p.type == P_PAGE))) {
                err = ENOTDIR;
        }

        odir_t *od = NULL;
        if (!err) {
                err = sys_zalloc(sizeof(odir_t), cast(void **, &od));
        }

        if (!err) {
                od->path = p;
                dir->d_seek = 0;
                dir->d_hdl = od;

                switch (p.type) {
                case P_ROOT:
                case P_UNCACHED:
                        err = refresh(hdl, &hdl->all, SEARCH_ALL, false);
                        if (!err) {
                                err = copy_list(&hdl->all, od);
                        }
                        dir->d_items = od->count + ((p.type == P_ROOT) ? 3 : 0);
                        break;

                case P_ALARM:
                        err = refresh(hdl, &hdl->alarm, SEARCH_ALARM, false);
                        if (!err) {
                                err = copy_list(&hdl->alarm, od);
                        }
                        dir->d_items = od->count;
                        break;

                case P_SIMUL:
                        dir->d_items = 1;
                        break;

                case P_PAGES:
                        dir->d_items = get_family(p.rom[0])->mem_size / PAGE_SIZE;
                        break;

                default: {
                        /* device directory */
                        const family_desc_t *fam = get_family(p.rom[0]);

                        dir->d_items = 0;
                        for (int i = 0; i < _F_COUNT; i++) {
                                if (has_file(fam, i)) {
                                        dir->d_items++;
                                }
                        }
                        break;
                }
                }

                if (err) {
                        if (od->rom) {
                                sys_free(cast(void **, &od->rom));
                        }
                        sys_free(cast(void **, &od));
                        dir->d_hdl = NULL;
                } else {
                        hdl->opened++;
                }
        }

        sys_mutex_unlock(hdl->mtx);

        return err;
}

//==============================================================================
/**
 * @brief Close directory.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *dir                    directory object
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_CLOSEDIR(owfs, void *fs_handle, kdir_t *dir)
{
        owfs_t *hdl = fs_handle;
        odir_t *od = dir->d_hdl;

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                if (od) {
                        if (od->rom) {
                                sys_free(cast(void **, &od->rom));
                        }
                        sys_free(&dir->d_hdl);
                        if (hdl->opened) {
                                hdl->opened--;
                        }
                }
                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function creates name of device directory.
 *
 * @param  rom          ROM code
 * @param  name         name (NAME_LEN)
 */
//==============================================================================
static void rom_to_name(const u8_t rom[8], char *name)
{
        sys_strfmt(name, NAME_LEN, "%02X.%02X%02X%02X%02X%02X%02X", rom[0], rom[6], rom[5], rom[4], rom[3], rom[2],
                rom[1]);
}

//==============================================================================
/**
 * @brief Read directory.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[in ]          *dir                    directory object
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_READDIR(owfs, void *fs_handle, kdir_t *dir)
{
        UNUSED_ARG1(fs_handle);

        odir_t *od = dir->d_hdl;
        u32_t seek = dir->d_seek;

        dir->dirent.dev = 0;
        dir->dirent.size = 0;
        dir->dirent.mode = MODE_DIR;

        switch (od->path.type) {
        case P_ROOT:
        case P_UNCACHED:
        case P_ALARM:
                if (seek < od->count) {
                        rom_to_name(od->rom[seek], od->name);
                        dir->dirent.d_name = od->name;

                } else if ((od->path.type == P_ROOT) && (seek < od->count + 3)) {
                        static const char *const SPECIAL[] = {DIR_ALARM, DIR_SIMUL, DIR_UNCACH};
                        dir->dirent.d_name = cast(char *, SPECIAL[seek - od->count]);

                } else {
                        return ENOENT;
                }
                break;

        case P_SIMUL:
                if (seek > 0) {
                        return ENOENT;
                }
                dir->dirent.d_name = FILE_SIMUL;
                dir->dirent.mode = MODE_RW;
                break;

        case P_PAGES:
                if (seek >= get_family(od->path.rom[0])->mem_size / PAGE_SIZE) {
                        return ENOENT;
                }
                sys_strfmt(od->name, sizeof(od->name), "page.%u", seek);
                dir->dirent.d_name = od->name;
                dir->dirent.mode = MODE_RW;
                dir->dirent.size = PAGE_SIZE;
                break;

        default: {
                const family_desc_t *fam = get_family(od->path.rom[0]);

                /* n-th file of device */
                u32_t n = 0;
                int i = 0;
                for (; i < _F_COUNT; i++) {
                        if (has_file(fam, i)) {
                                if (n == seek) {
                                        break;
                                }
                                n++;
                        }
                }

                if (i >= _F_COUNT) {
                        return ENOENT;
                }

                dir->dirent.d_name = cast(char *, FILES[i].name);

                if (FILES[i].prop & FP_DIR) {
                        dir->dirent.mode = MODE_DIR;
                } else {
                        dir->dirent.mode = (FILES[i].prop & FP_RW) ? MODE_RW : MODE_RO;
                }

                if (i == F_MEMORY) {
                        dir->dirent.size = fam->mem_size;
                }
                break;
        }
        }

        dir->d_seek++;

        return ESUCC;
}

//==============================================================================
/**
 * @brief Remove file/directory (not supported).
 */
//==============================================================================
API_FS_REMOVE(owfs, void *fs_handle, const char *path)
{
        UNUSED_ARG2(fs_handle, path);
        return EROFS;
}

//==============================================================================
/**
 * @brief Rename file/directory (not supported).
 */
//==============================================================================
API_FS_RENAME(owfs, void *fs_handle, const char *old_name, const char *new_name)
{
        UNUSED_ARG3(fs_handle, old_name, new_name);
        return EROFS;
}

//==============================================================================
/**
 * @brief Change file's mode (not supported).
 */
//==============================================================================
API_FS_CHMOD(owfs, void *fs_handle, const char *path, mode_t mode)
{
        UNUSED_ARG3(fs_handle, path, mode);
        return EROFS;
}

//==============================================================================
/**
 * @brief Change file's owner and group (not supported).
 */
//==============================================================================
API_FS_CHOWN(owfs, void *fs_handle, const char *path, uid_t owner, gid_t group)
{
        UNUSED_ARG4(fs_handle, path, owner, group);
        return EROFS;
}

//==============================================================================
/**
 * @brief Return file system status.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 * @param[out]          *statfs                 file system status
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_STATFS(owfs, void *fs_handle, struct statfs *statfs)
{
        owfs_t *hdl = fs_handle;

        memset(statfs, 0, sizeof(*statfs));
        statfs->f_files = hdl->all.count;
        statfs->f_type = SYS_FS_TYPE__SYS;
        statfs->f_fsname = "owfs";

        return ESUCC;
}

//==============================================================================
/**
 * @brief Synchronize all buffers to a medium.
 *
 * @param[in ]          *fs_handle              file system allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_FS_SYNC(owfs, void *fs_handle)
{
        UNUSED_ARG1(fs_handle);
        return ESUCC;
}

/*==============================================================================
  Bus and devices
==============================================================================*/

//==============================================================================
/**
 * @brief  Function calculates CRC8 of 1-Wire.
 */
//==============================================================================
static u8_t crc8(const u8_t *data, size_t len)
{
        u8_t crc = 0;

        while (len--) {
                crc ^= *data++;
                for (int i = 0; i < 8; i++) {
                        crc = (crc & 1) ? ((crc >> 1) ^ 0x8C) : (crc >> 1);
                }
        }

        return crc;
}

//==============================================================================
/**
 * @brief  Function executes transaction with device.
 *
 * @param  hdl          file system
 * @param  rom          device (NULL: SKIP ROM)
 * @param  tx           data to send
 * @param  tx_len       number of bytes to send
 * @param  rx           received data
 * @param  rx_len       number of bytes to receive
 * @param  spu_ms       strong pull-up after sent data
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int transfer(owfs_t *hdl, const u8_t *rom, const void *tx, size_t tx_len, void *rx, size_t rx_len, u16_t spu_ms)
{
        ONEWIRE_transfer_t t = {
                .rom = rom,
                .tx = tx,
                .tx_len = tx_len,
                .rx = rx,
                .rx_len = rx_len,
                .spu_ms = spu_ms,
        };

        return sys_ioctl(hdl->bus, IOCTL_ONEWIRE__TRANSFER, &t);
}

//==============================================================================
/**
 * @brief  Function creates list of devices by search command (if the list is
 *         not valid).
 *
 * @param  hdl          file system
 * @param  list         list
 * @param  cmd          SEARCH_ALL or SEARCH_ALARM
 * @param  force        search always
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int refresh(owfs_t *hdl, devlist_t *list, u8_t cmd, bool force)
{
        if (!force && list->valid && !sys_is_time_expired(list->time, hdl->dcache_ms)) {
                return ESUCC;
        }

        int err = EIO;

        /* search is repeated at error (e.g. CRC error of ROM code) */
        for (int attempt = 0; (attempt <= hdl->retries) && (err == EIO); attempt++) {
                err = search(hdl, list, cmd);
        }

        if (err == ENOENT) {
                err = ESUCC;
                list->valid = true;
                list->time = sys_get_uptime_ms();
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function creates list of devices by search command.
 *
 * @param  hdl          file system
 * @param  list         list
 * @param  cmd          SEARCH_ALL or SEARCH_ALARM
 *
 * @return ENOENT at the end of search, other: error.
 */
//==============================================================================
static int search(owfs_t *hdl, devlist_t *list, u8_t cmd)
{
        list->count = 0;
        list->valid = false;

        ONEWIRE_search_t s;
        memset(&s, 0, sizeof(s));
        s.cmd = cmd;

        int err;
        for (;;) {
                err = sys_ioctl(hdl->bus, IOCTL_ONEWIRE__SEARCH, &s);
                if (err) {
                        break;
                }

                if (list->count == list->capacity) {
                        size_t cap = list->capacity ? list->capacity * 2 : 8;
                        u8_t(*rom)[8] = NULL;
                        err = sys_malloc(cap * 8, cast(void **, &rom));
                        if (err) {
                                break;
                        }
                        if (list->rom) {
                                memcpy(rom, list->rom, list->count * 8);
                                sys_free(cast(void **, &list->rom));
                        }
                        list->rom = rom;
                        list->capacity = cap;
                }

                memcpy(list->rom[list->count++], s.rom, 8);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function checks if the device is on the list.
 */
//==============================================================================
static bool on_list(const devlist_t *list, const u8_t rom[8])
{
        for (size_t i = 0; i < list->count; i++) {
                if (memcmp(list->rom[i], rom, 8) == 0) {
                        return true;
                }
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function returns cached data of device (created at first use).
 */
//==============================================================================
static devinfo_t *get_info(owfs_t *hdl, const u8_t rom[8])
{
        for (devinfo_t *i = hdl->info; i; i = i->next) {
                if (memcmp(i->rom, rom, 8) == 0) {
                        return i;
                }
        }

        devinfo_t *i = NULL;
        if (sys_zalloc(sizeof(devinfo_t), cast(void **, &i)) == ESUCC) {
                memcpy(i->rom, rom, 8);
                i->parasite = -1;
                i->next = hdl->info;
                hdl->info = i;
        }

        return i;
}

//==============================================================================
/**
 * @brief  Function returns family description (NULL: unknown family).
 */
//==============================================================================
static const family_desc_t *get_family(u8_t family)
{
        for (size_t i = 0; i < ARRAY_SIZE(FAMILIES); i++) {
                if (FAMILIES[i].family == family) {
                        return &FAMILIES[i];
                }
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Function checks power of sensor (READ POWER SUPPLY).
 *
 * @param  hdl          file system
 * @param  info         device
 * @param  parasite     parasite power
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int get_power(owfs_t *hdl, devinfo_t *info, bool *parasite)
{
        if (info->parasite < 0) {
                u8_t cmd = CMD_READ_POWER;
                u8_t r = 0xFF;
                int err = transfer(hdl, info->rom, &cmd, 1, &r, 1, 0);
                if (err) {
                        return err;
                }
                info->parasite = (r & 1) ? 0 : 1;
        }

        *parasite = info->parasite;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function reads scratchpad of sensor.
 *
 * @param  hdl          file system
 * @param  rom          device
 * @param  sp           scratchpad (9 bytes)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int read_scratchpad(owfs_t *hdl, const u8_t *rom, u8_t sp[9])
{
        int err = EIO;

        for (int attempt = 0; attempt <= hdl->retries; attempt++) {
                u8_t cmd = CMD_READ_SP;
                err = transfer(hdl, rom, &cmd, 1, sp, 9, 0);
                if (err) {
                        continue;
                }

                bool ff = true;
                for (int i = 0; i < 9; i++) {
                        ff = ff && (sp[i] == 0xFF);
                }

                if (ff) {
                        err = ENODEV; /* device does not respond */
                } else if (crc8(sp, 8) != sp[8]) {
                        err = EIO;
                } else {
                        return ESUCC;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function writes scratchpad (TH, TL, configuration), optionally
 *         copies it to EEPROM.
 *
 * @param  hdl          file system
 * @param  info         device
 * @param  sp           scratchpad: TH (2), TL (3), configuration (4)
 * @param  copy         copy to EEPROM
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int write_scratchpad(owfs_t *hdl, devinfo_t *info, const u8_t sp[9], bool copy)
{
        /* DS18S20: TH and TL only */
        u8_t tx[4] = {CMD_WRITE_SP, sp[2], sp[3], sp[4]};
        size_t len = (info->rom[0] == 0x10) ? 3 : 4;

        int err = transfer(hdl, info->rom, tx, len, NULL, 0, 0);

        /* verification */
        u8_t rd[9];
        if (!err) {
                err = read_scratchpad(hdl, info->rom, rd);
        }

        if (!err && ((rd[2] != sp[2]) || (rd[3] != sp[3]) || ((len == 4) && ((rd[4] & 0x60) != (sp[4] & 0x60))))) {
                err = EIO;
        }

        if (!err && copy) {
                bool parasite;
                err = get_power(hdl, info, &parasite);
                if (!err) {
                        u8_t cmd = CMD_COPY_SP;
                        err = transfer(hdl, info->rom, &cmd, 1, NULL, 0, parasite ? COPY_MS : 0);
                        if (!err && !parasite) {
                                sys_sleep_ms(COPY_MS);
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function returns conversion time.
 *
 * @param  res          resolution 9..12
 *
 * @return Time [ms] with margin.
 */
//==============================================================================
static u16_t conv_time(int res)
{
        static const u16_t T[4] = {104, 207, 413, 825}; /* 93.75..750 ms + 10% */
        res = (res < 9) ? 9 : ((res > 12) ? 12 : res);
        return T[res - 9];
}

//==============================================================================
/**
 * @brief  Function waits for end of conversion (external power): read slots
 *         return 0 during conversion.
 *
 * @param  hdl          file system
 * @param  timeout      timeout [ms]
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int wait_conversion(owfs_t *hdl, u16_t timeout)
{
        clock_t tref = sys_get_uptime_ms();

        for (;;) {
                sys_sleep_ms(POLL_MS);

                u8_t b = 0;
                size_t n = 0;
                int err = sys_fread(&b, 1, &n, hdl->bus);
                if (err) {
                        return err;
                }

                if (b != 0) {
                        return ESUCC;
                }

                if (sys_is_time_expired(tref, timeout)) {
                        return EIO;
                }
        }
}

//==============================================================================
/**
 * @brief  Function decodes temperature of scratchpad.
 *
 * @param  family       family code
 * @param  sp           scratchpad
 *
 * @return Temperature [1/16 C].
 */
//==============================================================================
static i32_t decode_temp(u8_t family, const u8_t sp[9])
{
        i16_t raw = cast(i16_t, (sp[1] << 8) | sp[0]);

        if (family == 0x10) {
                /* DS18S20: T = TEMP_READ - 0.25 + (COUNT_PER_C - COUNT_REMAIN) / COUNT_PER_C */
                if ((sp[7] == 0) || (sp[6] > sp[7])) {
                        return raw * 8;
                }
                return ((raw >> 1) * 16) - 4 + ((16 * (sp[7] - sp[6])) / sp[7]);
        }

        /* undefined bits of lower resolutions */
        int res = 9 + ((sp[4] >> 5) & 3);
        return raw & ~((1 << (12 - res)) - 1);
}

//==============================================================================
/**
 * @brief  Function sets resolution of mount option (at the first measurement
 *         of sensor), it is stored in EEPROM if it is different.
 *
 * @param  hdl          file system
 * @param  info         device
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int ensure_resolution(owfs_t *hdl, devinfo_t *info)
{
        if (!hdl->res || info->res_ok) {
                return ESUCC;
        }

        const family_desc_t *fam = get_family(info->rom[0]);
        if (!fam || !(fam->caps & FAM_TEMP_RES)) {
                info->res_ok = true;
                return ESUCC;
        }

        u8_t sp[9];
        int err = read_scratchpad(hdl, info->rom, sp);
        if (!err) {
                u8_t cfg = (sp[4] & ~0x60) | ((hdl->res - 9) << 5);
                if (cfg != sp[4]) {
                        sp[4] = cfg;
                        err = write_scratchpad(hdl, info, sp, true);
                }
        }

        info->res_ok = !err;

        return err;
}

//==============================================================================
/**
 * @brief  Function measures temperature of sensor.
 *
 * @param  hdl          file system
 * @param  info         device
 * @param  convert      start conversion (false: read only)
 * @param  temp         temperature [1/16 C]
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int measure(owfs_t *hdl, devinfo_t *info, bool convert, i32_t *temp)
{
        u8_t sp[9];

        int err = ensure_resolution(hdl, info);
        if (!err) {
                err = read_scratchpad(hdl, info->rom, sp);
        }
        if (err) {
                return err;
        }

        if (convert) {
                for (int attempt = 0; attempt < 2; attempt++) {
                        bool parasite;
                        err = get_power(hdl, info, &parasite);
                        if (err) {
                                return err;
                        }

                        int res = (info->rom[0] == 0x10) ? 12 : 9 + ((sp[4] >> 5) & 3);
                        u16_t t = conv_time(res);
                        u8_t cmd = CMD_CONVERT;

                        err = transfer(hdl, info->rom, &cmd, 1, NULL, 0, parasite ? t : 0);
                        if (!err && !parasite) {
                                err = wait_conversion(hdl, t);
                        }

                        if (!err) {
                                err = read_scratchpad(hdl, info->rom, sp);
                        }

                        if (err) {
                                return err;
                        }

                        /* 85 C: power on value (e.g. conversion failed), measured again */
                        if (decode_temp(info->rom[0], sp) != T85) {
                                break;
                        }
                }
        }

        *temp = decode_temp(info->rom[0], sp);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function measures temperature with selected resolution, the
 *         resolution of sensor is restored.
 *
 * @param  hdl          file system
 * @param  info         device
 * @param  res          resolution 9..12
 * @param  temp         temperature [1/16 C]
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int measure_res(owfs_t *hdl, devinfo_t *info, int res, i32_t *temp)
{
        u8_t sp[9];
        int err = read_scratchpad(hdl, info->rom, sp);
        if (err) {
                return err;
        }

        u8_t cfg = sp[4];
        u8_t set[9];
        memcpy(set, sp, sizeof(set));
        set[4] = (cfg & ~0x60) | ((res - 9) << 5);

        bool change = (set[4] & 0x60) != (cfg & 0x60);
        if (change) {
                err = write_scratchpad(hdl, info, set, false);
        }

        if (!err) {
                err = measure(hdl, info, true, temp);
        }

        if (change) {
                int err2 = write_scratchpad(hdl, info, sp, false);
                err = err ? err : err2;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function starts conversion of all sensors of the bus.
 *
 * @param  hdl          file system
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int simultaneous(owfs_t *hdl)
{
        /* resolution of mount option */
        if (hdl->res) {
                int err = refresh(hdl, &hdl->all, SEARCH_ALL, false);
                for (size_t i = 0; !err && (i < hdl->all.count); i++) {
                        devinfo_t *info = get_info(hdl, hdl->all.rom[i]);
                        err = info ? ensure_resolution(hdl, info) : ENOMEM;
                }
                if (err) {
                        return err;
                }
        }

        /* any parasite powered sensor answers 0 */
        u8_t cmd = CMD_READ_POWER;
        u8_t r = 0xFF;
        int err = transfer(hdl, NULL, &cmd, 1, &r, 1, 0);
        if (err == ENODEV) {
                return ESUCC; /* no devices */
        }

        bool parasite = !(r & 1);
        u16_t t = conv_time(12);

        if (!err) {
                cmd = CMD_CONVERT;
                err = transfer(hdl, NULL, &cmd, 1, NULL, 0, parasite ? t : 0);
        }

        if (!err && !parasite) {
                err = wait_conversion(hdl, t);
        }

        if (!err) {
                hdl->simul_valid = true;
                hdl->simul_time = sys_get_uptime_ms();
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function returns temperature (cached, simultaneous or measured).
 *
 * @param  hdl          file system
 * @param  info         device
 * @param  uncached     measure always
 * @param  temp         temperature [1/16 C]
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int get_temperature(owfs_t *hdl, devinfo_t *info, bool uncached, i32_t *temp)
{
        bool simul = hdl->simul_valid && !sys_is_time_expired(hdl->simul_time, hdl->cache_ms);

        if (!uncached && info->temp_valid && !sys_is_time_expired(info->temp_time, hdl->cache_ms)) {
                /* conversion of all sensors is newer than cached value */
                if (!simul || (cast(i32_t, info->temp_time - hdl->simul_time) >= 0)) {
                        *temp = info->temp;
                        return ESUCC;
                }
        }

        int err = measure(hdl, info, uncached || !simul, temp);

        /* power on value after simultaneous conversion: sensor connected later */
        if (!err && !uncached && simul && (*temp == T85)) {
                err = measure(hdl, info, true, temp);
        }

        if (!err) {
                info->temp = *temp;
                info->temp_valid = true;
                info->temp_time = sys_get_uptime_ms();
        } else {
                info->temp_valid = false;
                info->parasite = -1;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function checks if the device of family has the file.
 *
 * @param  fam          family (NULL: unknown)
 * @param  file         file
 *
 * @return true if file exists.
 */
//==============================================================================
static bool has_file(const family_desc_t *fam, int file)
{
        u8_t prop = FILES[file].prop;

        if (prop & FP_COMMON) {
                return true;
        }

        if (!fam) {
                return false;
        }

        if (prop & FP_TEMP) {
                return (fam->caps & FAM_TEMP) && (!(prop & FP_RES) || (fam->caps & FAM_TEMP_RES));
        }

        if (prop & FP_MEM) {
                return fam->caps & FAM_MEM;
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function checks if the file is binary file of EEPROM.
 *
 * @param  p            path
 * @param  base         address of the file beginning in memory
 * @param  size         size of file
 *
 * @return true if the file is file of memory.
 */
//==============================================================================
static bool is_memory(const path_t *p, u32_t *base, u32_t *size)
{
        if ((p->type == P_DEV_FILE) && (p->file == F_MEMORY)) {
                *base = 0;
                *size = get_family(p->rom[0])->mem_size;
                return true;
        }

        if (p->type == P_PAGE) {
                *base = p->page * PAGE_SIZE;
                *size = PAGE_SIZE;
                return true;
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function reads EEPROM (READ MEMORY).
 *
 * @param  hdl          file system
 * @param  rom          device
 * @param  addr         address
 * @param  dst          destination
 * @param  len          number of bytes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int mem_read(owfs_t *hdl, const u8_t rom[8], u32_t addr, u8_t *dst, size_t len)
{
        u8_t cmd[3] = {CMD_MEM_READ, addr & 0xFF, (addr >> 8) & 0xFF};
        return transfer(hdl, rom, cmd, sizeof(cmd), dst, len, 0);
}

//==============================================================================
/**
 * @brief  Function writes row of EEPROM: write scratchpad, verification of
 *         scratchpad, copy scratchpad (strong pull-up during programming),
 *         verification of memory.
 *
 * @param  hdl          file system
 * @param  rom          device
 * @param  addr         address of row
 * @param  data         data of row
 * @param  row          size of row (scratchpad)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int mem_write_row(owfs_t *hdl, const u8_t rom[8], u32_t addr, const u8_t *data, u8_t row)
{
        u8_t buf[3 + PAGE_SIZE];

        /* write scratchpad */
        buf[0] = CMD_MEM_WRITE_SP;
        buf[1] = addr & 0xFF;
        buf[2] = (addr >> 8) & 0xFF;
        memcpy(&buf[3], data, row);

        int err = transfer(hdl, rom, buf, 3 + row, NULL, 0, 0);
        if (err) {
                return err;
        }

        /* read scratchpad: TA1, TA2, E/S, data (row is aligned) */
        u8_t cmd = CMD_MEM_READ_SP;
        err = transfer(hdl, rom, &cmd, 1, buf, 3 + row, 0);
        if (err) {
                return err;
        }

        u8_t es = buf[2];
        if ((buf[0] != (addr & 0xFF)) || (buf[1] != ((addr >> 8) & 0xFF)) || ((es & 0x1F) != row - 1) || (es & 0x20) ||
                (memcmp(&buf[3], data, row) != 0)) {
                return EIO;
        }

        /* copy scratchpad: authorization code (TA1, TA2, E/S), programming
         * with strong pull-up, then device sends alternating 1 and 0 */
        u8_t copy[4] = {CMD_MEM_COPY_SP, addr & 0xFF, (addr >> 8) & 0xFF, es};
        u8_t done = 0;
        err = transfer(hdl, rom, copy, sizeof(copy), &done, 1, PROG_MS);
        if (!err && (done != 0xAA) && (done != 0x55)) {
                err = EIO;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function writes EEPROM. Rows written partially are completed by
 *         data of memory, rows without change are not written.
 *
 * @param  hdl          file system
 * @param  rom          device
 * @param  addr         address
 * @param  src          data
 * @param  len          number of bytes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int mem_write(owfs_t *hdl, const u8_t rom[8], u32_t addr, const u8_t *src, size_t len)
{
        const family_desc_t *fam = get_family(rom[0]);
        u8_t row = fam->row;
        u8_t data[PAGE_SIZE];
        u8_t old[PAGE_SIZE];
        int err = ESUCC;
        u32_t prot_reg = UINT32_MAX;
        u8_t prot = 0;

        while (!err && len) {
                u32_t start = addr - (addr % row);
                u32_t off = addr - start;
                size_t n = min(len, cast(size_t, row - off));

                err = mem_read(hdl, rom, start, old, row);
                if (err) {
                        break;
                }

                memcpy(data, old, row);
                memcpy(&data[off], src, n);

                if (memcmp(data, old, row) != 0) {
                        /* protection of page */
                        if (fam->prot_pages) {
                                u32_t reg = fam->prot_base + ((start / PAGE_SIZE) / fam->prot_pages);
                                if (reg != prot_reg) {
                                        err = mem_read(hdl, rom, reg, &prot, 1);
                                        prot_reg = reg;
                                }

                                if (!err && (prot == PROT_WRITE)) {
                                        err = EACCES;
                                }

                                /* EPROM mode: bits can be changed only from 1 to 0 */
                                for (u8_t i = 0; !err && (prot == PROT_EPROM) && (i < row); i++) {
                                        if (data[i] & ~old[i]) {
                                                err = EACCES;
                                        }
                                }
                        }

                        if (!err) {
                                err = mem_write_row(hdl, rom, start, data, row);
                        }
                }

                addr += n;
                src += n;
                len -= n;
        }

        return err;
}

/*==============================================================================
  Files
==============================================================================*/

//==============================================================================
/**
 * @brief  Function formats temperature.
 *
 * @param  buf          buffer
 * @param  size         buffer size
 * @param  t            temperature [1/16 C]
 *
 * @return Length.
 */
//==============================================================================
static int format_temp(char *buf, size_t size, i32_t t)
{
        u32_t a = (t < 0) ? -t : t;
        u32_t frac = (a % 16) * 625; /* 4 decimal places */

        int len = sys_strfmt(buf, size, "%s%u.%04u", (t < 0) ? "-" : "", a / 16, frac);

        /* trailing zeros of fraction and dot */
        while ((len > 0) && (buf[len - 1] == '0')) {
                len--;
        }
        if ((len > 0) && (buf[len - 1] == '.')) {
                len--;
        }

        if (len + 1 < cast(int, size)) {
                buf[len++] = '\n';
        }
        buf[len] = '\0';

        return len;
}

//==============================================================================
/**
 * @brief  Function parses integer value (with optional white characters).
 *
 * @param  str          string
 * @param  val          value
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int parse_int(const char *str, i32_t *val)
{
        while (*str == ' ') {
                str++;
        }

        const char *num = ((*str == '-') || (*str == '+')) ? str + 1 : str;
        if ((*num < '0') || (*num > '9')) {
                return EINVAL;
        }

        const char *end = sys_strtoi32(str, 10, val);

        while ((*end == ' ') || (*end == '\n') || (*end == '\r') || (*end == '\t')) {
                end++;
        }

        return (*end == '\0') ? ESUCC : EINVAL;
}

//==============================================================================
/**
 * @brief  Function creates content of file.
 *
 * @param  hdl          file system
 * @param  f            file
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int file_read_value(owfs_t *hdl, ofile_t *f)
{
        char *v = f->value;
        size_t sz = sizeof(f->value);
        const u8_t *rom = f->path.rom;
        int len = 0;
        int err = ESUCC;

        if (f->path.type == P_SIMUL_FILE) {
                bool valid = hdl->simul_valid && !sys_is_time_expired(hdl->simul_time, hdl->cache_ms);
                len = sys_strfmt(v, sz, "%d\n", valid ? 1 : 0);
                f->len = len;
                return ESUCC;
        }

        const family_desc_t *fam = get_family(rom[0]);
        devinfo_t *info = NULL;

        if (FILES[f->path.file].prop & FP_TEMP) {
                info = get_info(hdl, rom);
                if (!info) {
                        return ENOMEM;
                }
        }

        switch (f->path.file) {
        case F_ADDRESS:
                len = sys_strfmt(v, sz, "%02X%02X%02X%02X%02X%02X%02X%02X\n", rom[0], rom[1], rom[2], rom[3], rom[4],
                        rom[5], rom[6], rom[7]);
                break;

        case F_CRC8:
                len = sys_strfmt(v, sz, "%02X\n", rom[7]);
                break;

        case F_FAMILY:
                len = sys_strfmt(v, sz, "%02X\n", rom[0]);
                break;

        case F_ID:
                len = sys_strfmt(v, sz, "%02X%02X%02X%02X%02X%02X\n", rom[6], rom[5], rom[4], rom[3], rom[2], rom[1]);
                break;

        case F_PRESENT:
                err = refresh(hdl, &hdl->all, SEARCH_ALL, false);
                if (!err) {
                        len = sys_strfmt(v, sz, "%d\n", on_list(&hdl->all, rom) ? 1 : 0);
                }
                break;

        case F_TYPE:
                len = sys_strfmt(v, sz, "%s\n", fam ? fam->type : "unknown");
                break;

        case F_TEMP: {
                i32_t t;
                err = get_temperature(hdl, info, f->path.uncached, &t);
                if (!err) {
                        len = format_temp(v, sz, t);
                }
                break;
        }

        case F_TEMP9:
        case F_TEMP10:
        case F_TEMP11:
        case F_TEMP12: {
                i32_t t;
                err = measure_res(hdl, info, 9 + (f->path.file - F_TEMP9), &t);
                if (!err) {
                        len = format_temp(v, sz, t);
                }
                break;
        }

        case F_RES:
        case F_TH:
        case F_TL: {
                u8_t sp[9];
                err = read_scratchpad(hdl, rom, sp);
                if (!err) {
                        if (f->path.file == F_RES) {
                                len = sys_strfmt(v, sz, "%d\n", 9 + ((sp[4] >> 5) & 3));
                        } else {
                                i8_t th = cast(i8_t, sp[(f->path.file == F_TH) ? 2 : 3]);
                                len = sys_strfmt(v, sz, "%d\n", th);
                        }
                }
                break;
        }

        case F_POWER: {
                bool parasite;
                info->parasite = -1;
                err = get_power(hdl, info, &parasite);
                if (!err) {
                        len = sys_strfmt(v, sz, "%d\n", parasite ? 0 : 1);
                }
                break;
        }

        default:
                err = EINVAL;
                break;
        }

        f->len = err ? 0 : len;

        return err;
}

//==============================================================================
/**
 * @brief  Function writes value of file.
 *
 * @param  hdl          file system
 * @param  f            file
 * @param  str          value (text)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int file_write_value(owfs_t *hdl, ofile_t *f, const char *str)
{
        i32_t val;
        int err = parse_int(str, &val);
        if (err) {
                return err;
        }

        if (f->path.type == P_SIMUL_FILE) {
                if (val == 0) {
                        hdl->simul_valid = false;
                        return ESUCC;
                }
                return (val == 1) ? simultaneous(hdl) : EINVAL;
        }

        devinfo_t *info = get_info(hdl, f->path.rom);
        if (!info) {
                return ENOMEM;
        }

        u8_t sp[9];

        switch (f->path.file) {
        case F_RES:
                if ((val < 9) || (val > 12)) {
                        return EINVAL;
                }
                err = read_scratchpad(hdl, info->rom, sp);
                if (!err) {
                        sp[4] = (sp[4] & ~0x60) | ((val - 9) << 5);
                        err = write_scratchpad(hdl, info, sp, true);
                        info->res_ok = !err; /* resolution of mount option is not used */
                }
                break;

        case F_TH:
        case F_TL:
                if ((val < -55) || (val > 125)) {
                        return EINVAL;
                }
                err = read_scratchpad(hdl, info->rom, sp);
                if (!err) {
                        sp[(f->path.file == F_TH) ? 2 : 3] = cast(u8_t, cast(i8_t, val));
                        err = write_scratchpad(hdl, info, sp, true);
                }
                break;

        default:
                err = EACCES;
                break;
        }

        /* measured value of other resolution is not valid */
        info->temp_valid = false;

        return err;
}

//==============================================================================
/**
 * @brief  Function parses name of device directory.
 *
 * @param  name         name (FF.SSSSSSSSSSSS)
 * @param  len          name length
 * @param  rom          ROM code
 *
 * @return true if name is correct.
 */
//==============================================================================
static bool name_to_rom(const char *name, size_t len, u8_t rom[8])
{
        if ((len != NAME_LEN - 1) || (name[2] != '.')) {
                return false;
        }

        u8_t b[7];
        const char *s = name;

        for (int i = 0; i < 7; i++) {
                u8_t v = 0;
                for (int j = 0; j < 2; j++) {
                        char c = *s++;
                        v <<= 4;
                        if ((c >= '0') && (c <= '9')) {
                                v |= c - '0';
                        } else if ((c >= 'A') && (c <= 'F')) {
                                v |= c - 'A' + 10;
                        } else if ((c >= 'a') && (c <= 'f')) {
                                v |= c - 'a' + 10;
                        } else {
                                return false;
                        }
                }
                b[i] = v;

                if (i == 0) {
                        s++; /* dot */
                }
        }

        rom[0] = b[0];
        for (int i = 1; i <= 6; i++) {
                rom[i] = b[7 - i];
        }
        rom[7] = crc8(rom, 7);

        return true;
}

//==============================================================================
/**
 * @brief  Function parses path. The device must be found by search.
 *
 * @param  hdl          file system
 * @param  path         path
 * @param  p            parsed path
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int parse_path(owfs_t *hdl, const char *path, path_t *p)
{
        memset(p, 0, sizeof(*p));

        /* components */
        const char *comp[4];
        size_t clen[4];
        int n = 0;

        const char *s = path;
        while (*s) {
                while (*s == '/') {
                        s++;
                }
                if (*s == '\0') {
                        break;
                }
                if (n == ARRAY_SIZE(comp)) {
                        return ENOENT;
                }
                comp[n] = s;
                while (*s && (*s != '/')) {
                        s++;
                }
                clen[n] = s - comp[n];
                n++;
        }

#define COMP_IS(i, str) ((clen[i] == strlen(str)) && (strncmp(comp[i], str, clen[i]) == 0))

        if (n == 0) {
                p->type = P_ROOT;
                return ESUCC;
        }

        int i = 0;
        bool alarm = false;

        if (COMP_IS(0, DIR_SIMUL)) {
                if (n == 1) {
                        p->type = P_SIMUL;
                        return ESUCC;
                }
                if ((n == 2) && COMP_IS(1, FILE_SIMUL)) {
                        p->type = P_SIMUL_FILE;
                        return ESUCC;
                }
                return ENOENT;
        }

        if (COMP_IS(0, DIR_ALARM) || COMP_IS(0, DIR_UNCACH)) {
                alarm = COMP_IS(0, DIR_ALARM);
                p->uncached = !alarm;
                if (n == 1) {
                        p->type = alarm ? P_ALARM : P_UNCACHED;
                        return ESUCC;
                }
                i = 1;
        }

        if (!name_to_rom(comp[i], clen[i], p->rom)) {
                return ENOENT;
        }

        /* device must exist (new search if not found) */
        devlist_t *list = alarm ? &hdl->alarm : &hdl->all;
        u8_t cmd = alarm ? SEARCH_ALARM : SEARCH_ALL;

        int err = refresh(hdl, list, cmd, p->uncached);
        if (!err && !on_list(list, p->rom) && !p->uncached) {
                err = refresh(hdl, list, cmd, true);
        }
        if (err) {
                return err;
        }
        if (!on_list(list, p->rom)) {
                return ENOENT;
        }

        if (n == i + 1) {
                p->type = P_DEV;
                return ESUCC;
        }

        const family_desc_t *fam = get_family(p->rom[0]);

        /* pages of EEPROM */
        if (has_file(fam, F_PAGES) && COMP_IS(i + 1, FILES[F_PAGES].name)) {
                if (n == i + 2) {
                        p->type = P_PAGES;
                        return ESUCC;
                }

                const char *pg = comp[i + 2];
                size_t pglen = clen[i + 2];

                if ((n == i + 3) && (pglen > 5) && (strncmp(pg, "page.", 5) == 0)) {
                        u32_t page = 0;
                        for (size_t k = 5; k < pglen; k++) {
                                char c = pg[k];
                                if ((c < '0') || (c > '9') || (page > 1000) ||
                                        ((k == 5) && (c == '0') && (pglen > 6))) {
                                        return ENOENT;
                                }
                                page = (page * 10) + (c - '0');
                        }

                        if (page < cast(u32_t, fam->mem_size / PAGE_SIZE)) {
                                p->type = P_PAGE;
                                p->page = page;
                                return ESUCC;
                        }
                }

                return ENOENT;
        }

        if (n != i + 2) {
                return ENOENT;
        }

        for (int f = 0; f < _F_COUNT; f++) {
                if (COMP_IS(i + 1, FILES[f].name)) {
                        if (!has_file(fam, f) || (FILES[f].prop & FP_DIR)) {
                                return ENOENT;
                        }

                        p->type = P_DEV_FILE;
                        p->file = f;
                        return ESUCC;
                }
        }

#undef COMP_IS

        return ENOENT;
}

/*==============================================================================
  End of file
==============================================================================*/
