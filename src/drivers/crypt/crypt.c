/*==============================================================================
File    crypt.c

Author  Daniel Zorychta

Brief   Block device encryption (LUKS1, compatible with Linux cryptsetup).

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

/*==============================================================================
  Include files
==============================================================================*/
#include "crypt.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define MUTEX_TIMEOUT_ms 5000
#define IO_TIMEOUT_ms    _MAX_DELAY_MS /* I/O waits for long operations (format, key slots) */
#define DEFAULT_WRBUF    4096
#define MAX_WRBUF        65536
#define DEFAULT_RANDOM   "/dev/urandom"
#define PATH_LEN         64
#define BENCHMARK_ms     250  /* time of one measurement */
#define BENCHMARK_BUF    4096 /* buffer of cipher measurement */

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        kmtx_t *mutex;
        kfile_t *dev;           /* encrypted device */
        char *path;             /* path of device */
        char *random;           /* path of random source */
        u8_t *buf;              /* write buffer, work buffer of LUKS operations */
        u32_t buf_size;         /* write buffer size */
        crypt_cipher_t *cipher; /* sector cipher of open volume (NULL: closed) */
        u64_t size;             /* size of data [bytes] */
        u32_t payload;          /* offset of data [sectors] */
        int slot;               /* key slot of open volume */
        dev_t devid;            /* ID of device (device file) */
        bool is_dev;            /* encrypted file is device file */
        u8_t opened;            /* number of open files */
        void *next;             /* next instance */
} CRYPT_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure_str(CRYPT_t *hdl, const char *str);
static bool device_in_use(CRYPT_t *hdl);
static int benchmark(CRYPT_benchmark_t *bench);
static int open_volume(CRYPT_t *hdl, const void *pass, size_t pass_len, int slot);
static void close_volume(CRYPT_t *hdl);
static void release_instance(CRYPT_t *hdl);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(CRYPT);

/* instances of driver: device used by open volume is not formatted or opened again */
static CRYPT_t *instances;

/*==============================================================================
  Exported object
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize device.
 *
 * @param[out]          **device_handle        device allocated memory
 * @param[in ]            major                major device number
 * @param[in ]            minor                minor device number
 * @param[in ]            config               configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_INIT(CRYPT, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        UNUSED_ARG2(major, minor);

        int err = sys_zalloc(sizeof(CRYPT_t), device_handle);
        if (!err) {
                CRYPT_t *hdl = *device_handle;
                hdl->slot = -1;

                sys_scheduler_lock();
                hdl->next = instances;
                instances = hdl;
                sys_scheduler_unlock();

                err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &hdl->mutex);
                if (!err && config) {
                        err = configure_str(hdl, config);
                }

                if (err) {
                        release_instance(hdl);
                        *device_handle = NULL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Release device.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_RELEASE(CRYPT, void *device_handle)
{
        CRYPT_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT_ms);
        if (!err) {
                err = hdl->opened ? EBUSY : ESUCC;
                sys_mutex_unlock(hdl->mutex);

                if (!err) {
                        release_instance(hdl);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_OPEN(CRYPT, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        CRYPT_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT_ms);
        if (!err) {
                if (hdl->opened < UINT8_MAX) {
                        hdl->opened++;
                } else {
                        err = EMFILE;
                }

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief Close device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           force                  device force close (true)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_CLOSE(CRYPT, void *device_handle, bool force)
{
        UNUSED_ARG1(force);

        CRYPT_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mutex, IO_TIMEOUT_ms);
        if (!err) {
                if (hdl->opened) {
                        hdl->opened--;
                }

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief Write data to device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           mode                   write mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_WRITE(CRYPT, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG1(mode);

        CRYPT_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mutex, IO_TIMEOUT_ms);
        if (!err) {
                u64_t pos = *fpos;

                if (!hdl->cipher) {
                        err = ENXIO;

                } else if (pos < hdl->size) {
                        count = min(cast(u64_t, count), hdl->size - pos);

                        u64_t sector = pos / CRYPT_SECTOR_SIZE;
                        size_t done = 0;

                        while (!err && (done < count)) {
                                size_t n = min(count - done, cast(size_t, hdl->buf_size));
                                size_t sectors = n / CRYPT_SECTOR_SIZE;
                                size_t written = 0;

                                memcpy(hdl->buf, &src[done], n);
                                err = _CRYPT_CIPHER__crypt(hdl->cipher, true, hdl->buf, sectors, sector);

                                if (!err) {
                                        err = sys_fseek(hdl->dev, (hdl->payload + sector) * CRYPT_SECTOR_SIZE,
                                                VFS_SEEK_SET);
                                }
                                if (!err) {
                                        err = sys_fwrite(hdl->buf, n, &written, hdl->dev);
                                }

                                if (!err && (written != n)) {
                                        err = EIO;
                                }

                                if (!err) {
                                        done += n;
                                        sector += sectors;
                                }
                        }

                        *wrcnt = done;

                        _CRYPT_wipe(hdl->buf, hdl->buf_size);
                }

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief Read data from device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           mode                   read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_READ(CRYPT, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        CRYPT_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mutex, IO_TIMEOUT_ms);
        if (!err) {
                u64_t pos = *fpos;

                if (!hdl->cipher) {
                        err = ENXIO;

                } else if (pos < hdl->size) {
                        count = min(cast(u64_t, count), hdl->size - pos);

                        u64_t sector = pos / CRYPT_SECTOR_SIZE;

                        /* data are decrypted in buffer of caller */
                        err = sys_fseek(hdl->dev, (hdl->payload + sector) * CRYPT_SECTOR_SIZE, VFS_SEEK_SET);
                        if (!err) {
                                err = sys_fread(dst, count, rdcnt, hdl->dev);
                        }

                        if (!err) {
                                *rdcnt -= *rdcnt % CRYPT_SECTOR_SIZE;
                                err = _CRYPT_CIPHER__crypt(hdl->cipher, false, dst, *rdcnt / CRYPT_SECTOR_SIZE, sector);
                        }
                }

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function returns I/O parameters of LUKS operations.
 *
 * @param  hdl          device handle
 * @param  io           I/O parameters
 *
 * @return One of errno value (ENXIO: device not configured).
 */
//==============================================================================
static int luks_io(CRYPT_t *hdl, crypt_luks1_io_t *io)
{
        io->dev = hdl->dev;
        io->buf = hdl->buf;
        io->buf_size = hdl->buf_size;
        io->random = hdl->random ? hdl->random : DEFAULT_RANDOM;

        return hdl->dev ? ESUCC : ENXIO;
}

//==============================================================================
/**
 * @brief IO control.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_IOCTL(CRYPT, void *device_handle, int request, void *arg)
{
        CRYPT_t *hdl = device_handle;

        if ((request == IOCTL_CRYPT__CONFIGURE_STR) || (request == IOCTL_CRYPT__CLOSE)) {
                /* no argument structure */
        } else if (!arg &&
                ((request == IOCTL_CRYPT__OPEN) || (request == IOCTL_CRYPT__FORMAT) ||
                        (request == IOCTL_CRYPT__ADD_KEY) || (request == IOCTL_CRYPT__KILL_SLOT) ||
                        (request == IOCTL_CRYPT__GET_INFO) || (request == IOCTL_CRYPT__BENCHMARK))) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->mutex, IO_TIMEOUT_ms);
        if (err) {
                return err;
        }

        crypt_luks1_io_t io;

        switch (request) {
        case IOCTL_CRYPT__CONFIGURE_STR:
                err = configure_str(hdl, arg);
                break;

        case IOCTL_CRYPT__OPEN: {
                const CRYPT_key_t *key = arg;
                err = open_volume(hdl, key->key, key->key_len, key->slot);
                break;
        }

        case IOCTL_CRYPT__CLOSE:
                /* file of request is open */
                if (hdl->opened > 1) {
                        err = EBUSY;
                } else {
                        close_volume(hdl);
                }
                break;

        case IOCTL_CRYPT__FORMAT:
                err = (hdl->cipher || device_in_use(hdl)) ? EBUSY : luks_io(hdl, &io);
                if (!err) {
                        err = _CRYPT_LUKS1__format(&io, arg);
                }
                break;

        case IOCTL_CRYPT__ADD_KEY:
                err = luks_io(hdl, &io);
                if (!err) {
                        err = _CRYPT_LUKS1__add_key(&io, arg);
                }
                break;

        case IOCTL_CRYPT__KILL_SLOT:
                err = luks_io(hdl, &io);
                if (!err) {
                        err = _CRYPT_LUKS1__kill_slot(&io, arg);
                }
                break;

        case IOCTL_CRYPT__GET_INFO: {
                CRYPT_info_t *info = arg;
                memset(info, 0, sizeof(*info));

                if (luks_io(hdl, &io) == ESUCC) {
                        err = _CRYPT_LUKS1__info(&io, info);
                }

                info->open = hdl->cipher != NULL;
                info->slot = hdl->slot;
                info->wrbuf = hdl->buf_size;
                if (hdl->path) {
                        sys_strlcpy(info->path, hdl->path, sizeof(info->path));
                }
                if (hdl->cipher) {
                        info->size = hdl->size;
                }
                break;
        }

        case IOCTL_CRYPT__BENCHMARK:
                err = benchmark(arg);
                break;

        default:
                err = hdl->dev ? sys_ioctl(hdl->dev, request, arg) : ENXIO;
                break;
        }

        sys_mutex_unlock(hdl->mutex);

        return err;
}

//==============================================================================
/**
 * @brief Flush device.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(CRYPT, void *device_handle)
{
        CRYPT_t *hdl = device_handle;

        return hdl->dev ? sys_fflush(hdl->dev) : ESUCC;
}

//==============================================================================
/**
 * @brief Device information.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *device_stat            device status
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_STAT(CRYPT, void *device_handle, struct vfs_dev_stat *device_stat)
{
        CRYPT_t *hdl = device_handle;

        device_stat->st_size = hdl->cipher ? hdl->size : 0;
        device_stat->st_blksize = CRYPT_SECTOR_SIZE;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function wipes memory (not removed by compiler optimization).
 *
 * @param  mem          memory
 * @param  len          size
 */
//==============================================================================
void _CRYPT_wipe(void *mem, size_t len)
{
        volatile u8_t *p = mem;
        while (len--) {
                *p++ = 0;
        }
}

//==============================================================================
/**
 * @brief  Function measures PBKDF2 iterations per second (32-byte key).
 *
 * @param  alg          hash algorithm
 * @param  result       iterations per second
 *
 * @return One of errno value.
 */
//==============================================================================
static int benchmark_pbkdf2(_crypto_hash_alg_t alg, u32_t *result)
{
        u8_t key[32];
        u32_t n = 500;
        u32_t ms = 0;
        int err = ESUCC;

        while (!err && (ms < BENCHMARK_ms) && (n < (UINT32_MAX / 2))) {
                n *= 2;
                clock_t t = sys_get_uptime_ms();
                err = _CRYPTO_DDI_pbkdf2(alg, "dnx", 3, cast(const u8_t *, "benchmark"), 9, n, key, sizeof(key));
                ms = sys_get_uptime_ms() - t;
        }

        *result = cast(u32_t, (cast(u64_t, n) * 1000) / max(ms, cast(u32_t, 1)));

        return err;
}

//==============================================================================
/**
 * @brief  Function measures speed of sector cipher.
 *
 * @param  c            sector cipher
 * @param  buf          buffer (BENCHMARK_BUF)
 * @param  encrypt      encryption (true) or decryption
 * @param  result       speed [KiB/s]
 */
//==============================================================================
static void benchmark_cipher(const crypt_cipher_t *c, u8_t *buf, bool encrypt, u32_t *result)
{
        u64_t bytes = 0;
        u32_t ms = 0;
        u64_t sector = 0;
        clock_t t = sys_get_uptime_ms();

        while (ms < BENCHMARK_ms) {
                _CRYPT_CIPHER__crypt(c, encrypt, buf, BENCHMARK_BUF / CRYPT_SECTOR_SIZE, sector);
                sector += BENCHMARK_BUF / CRYPT_SECTOR_SIZE;
                bytes += BENCHMARK_BUF;
                ms = sys_get_uptime_ms() - t;
        }

        *result = cast(u32_t, (bytes * 1000) / (cast(u64_t, ms) * 1024));
}

//==============================================================================
/**
 * @brief  Function measures speed of cryptographic functions.
 *
 * @param  bench        cipher and results
 *
 * @return One of errno value.
 */
//==============================================================================
static int benchmark(CRYPT_benchmark_t *bench)
{
        const char *spec = bench->cipher ? bench->cipher : "aes-xts-plain64";
        const char *dash = strchr(spec, '-');
        char name[8];

        if (!dash || (cast(size_t, dash - spec) >= sizeof(name))) {
                return EINVAL;
        }

        memcpy(name, spec, dash - spec);
        name[dash - spec] = '\0';

        u32_t bits = bench->key_size ? bench->key_size : ((strncmp(dash + 1, "xts", 3) == 0) ? 512 : 256);
        crypt_mode_t mode;
        int err = ((bits % 8) == 0) ? _CRYPT_CIPHER__get_mode(name, dash + 1, bits / 8, &mode) : EINVAL;
        if (err) {
                return err;
        }

        err = benchmark_pbkdf2(_CRYPTO_HASH__SHA1, &bench->pbkdf2_sha1);
        if (!err) {
                err = benchmark_pbkdf2(_CRYPTO_HASH__SHA256, &bench->pbkdf2_sha256);
        }

        crypt_cipher_t *c = NULL;
        u8_t *buf = NULL;

        if (!err) {
                err = sys_zalloc(sizeof(crypt_cipher_t), cast(void **, &c));
        }

        if (!err) {
                err = sys_zalloc2(BENCHMARK_BUF, _CPUCTL_CACHE_ALIGN, NULL, _MM_FLAG__DMA, _MM_FLAG__DMA,
                        cast(void **, &buf));
        }

        if (!err) {
                /* key of measurement: buffer of zeros */
                err = _CRYPT_CIPHER__init(c, mode, buf, bits / 8);
        }

        if (!err) {
                benchmark_cipher(c, buf, true, &bench->encrypt);
                benchmark_cipher(c, buf, false, &bench->decrypt);

                u32_t hw = _CRYPTO_DDI_get_hw();
                bench->hardware = ((hw & _CRYPTO_HW__AES) ? CRYPT_BENCHMARK_HW__CIPHER : 0) |
                        ((hw & _CRYPTO_HW__SHA1) ? CRYPT_BENCHMARK_HW__SHA1 : 0) |
                        ((hw & _CRYPTO_HW__SHA256) ? CRYPT_BENCHMARK_HW__SHA256 : 0);
        }

        if (c) {
                _CRYPT_CIPHER__deinit(c);
                sys_free(cast(void **, &c));
        }

        sys_free(cast(void **, &buf));

        return err;
}

//==============================================================================
/**
 * @brief  Function checks that device of instance is used by open volume of
 *         other instance (device file: the same device, other file: the same
 *         path).
 *
 * @param  hdl          device handle
 *
 * @return true when device is used.
 */
//==============================================================================
static bool device_in_use(CRYPT_t *hdl)
{
        bool busy = false;

        sys_scheduler_lock();
        for (CRYPT_t *i = instances; i && !busy; i = i->next) {
                if ((i != hdl) && i->cipher && hdl->path && i->path) {
                        busy = (hdl->is_dev && i->is_dev) ? (hdl->devid == i->devid) : isstreq(hdl->path, i->path);
                }
        }
        sys_scheduler_unlock();

        return busy;
}

//==============================================================================
/**
 * @brief  Function opens volume.
 *
 * @param  hdl          device handle (locked)
 * @param  pass         passphrase
 * @param  pass_len     passphrase length
 * @param  slot         key slot (-1: any)
 *
 * @return One of errno value.
 */
//==============================================================================
static int open_volume(CRYPT_t *hdl, const void *pass, size_t pass_len, int slot)
{
        if (hdl->cipher || device_in_use(hdl)) {
                return EBUSY;
        }

        crypt_luks1_io_t io;
        int err = luks_io(hdl, &io);
        if (err) {
                return err;
        }

        crypt_luks1_volume_t *vol;
        err = sys_zalloc(sizeof(crypt_luks1_volume_t), cast(void **, &vol));
        if (err) {
                return err;
        }

        err = _CRYPT_LUKS1__open(&io, pass, pass_len, slot, vol);

        struct stat st;
        if (!err) {
                err = sys_fstat(hdl->dev, &st);
        }

        if (!err && ((st.st_size / CRYPT_SECTOR_SIZE) <= vol->payload)) {
                err = ENOSPC;
        }

        if (!err) {
                err = sys_zalloc(sizeof(crypt_cipher_t), cast(void **, &hdl->cipher));
        }

        if (!err) {
                err = _CRYPT_CIPHER__init(hdl->cipher, vol->mode, vol->key, vol->key_bytes);
                if (err) {
                        sys_free(cast(void **, &hdl->cipher));
                }
        }

        if (!err) {
                hdl->payload = vol->payload;
                hdl->size = ((st.st_size / CRYPT_SECTOR_SIZE) - vol->payload) * CRYPT_SECTOR_SIZE;
                hdl->slot = vol->slot;
        }

        _CRYPT_wipe(vol, sizeof(*vol));
        sys_free(cast(void **, &vol));

        return err;
}

//==============================================================================
/**
 * @brief  Function closes volume (keys are wiped).
 *
 * @param  hdl          device handle (locked)
 */
//==============================================================================
static void close_volume(CRYPT_t *hdl)
{
        if (hdl->cipher) {
                _CRYPT_CIPHER__deinit(hdl->cipher);
                sys_free(cast(void **, &hdl->cipher));
        }

        hdl->size = 0;
        hdl->payload = 0;
        hdl->slot = -1;
}

//==============================================================================
/**
 * @brief  Function frees instance resources.
 *
 * @param  hdl          device handle
 */
//==============================================================================
static void release_instance(CRYPT_t *hdl)
{
        sys_scheduler_lock();
        for (CRYPT_t **i = &instances; *i; i = cast(CRYPT_t **, &(*i)->next)) {
                if (*i == hdl) {
                        *i = hdl->next;
                        break;
                }
        }
        sys_scheduler_unlock();

        close_volume(hdl);

        if (hdl->dev) {
                sys_fclose(hdl->dev);
        }

        sys_free(cast(void **, &hdl->buf));
        sys_free(cast(void **, &hdl->path));
        sys_free(cast(void **, &hdl->random));

        if (hdl->mutex) {
                sys_mutex_destroy(hdl->mutex);
        }

        sys_free(cast(void **, &hdl));
}

//==============================================================================
/**
 * @brief  Function allocates copy of string.
 *
 * @param  str          string
 * @param  copy         copy (previous copy is released)
 *
 * @return One of errno value.
 */
//==============================================================================
static int strdup_replace(const char *str, char **copy)
{
        sys_free(cast(void **, copy));

        size_t size = strlen(str) + 1;
        int err = sys_malloc(size, cast(void **, copy));
        if (!err) {
                memcpy(*copy, str, size);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function opens volume by content of key file.
 *
 * @param  hdl          device handle (locked)
 * @param  path         key file
 * @param  slot         key slot (-1: any)
 *
 * @return One of errno value.
 */
//==============================================================================
static int open_by_key_file(CRYPT_t *hdl, const char *path, int slot)
{
        kfile_t *file;
        int err = sys_fopen(path, O_RDONLY, 0, &file);
        if (err) {
                return err;
        }

        struct stat st;
        err = sys_fstat(file, &st);
        if (!err && ((st.st_size == 0) || (st.st_size > CRYPT_MAX_PASSPHRASE))) {
                err = EINVAL;
        }

        u8_t *key = NULL;
        if (!err) {
                err = sys_malloc(st.st_size, cast(void **, &key));
        }

        size_t len = 0;
        if (!err) {
                err = sys_fread(key, st.st_size, &len, file);
        }

        if (!err) {
                err = open_volume(hdl, key, len, slot);
        }

        if (key) {
                _CRYPT_wipe(key, st.st_size);
                sys_free(cast(void **, &key));
        }

        sys_fclose(file);

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle (locked)
 * @param  str          configuration string (IOCTL_CRYPT__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(CRYPT_t *hdl, const char *str)
{
        if (!str) {
                return EINVAL;
        }

        if (hdl->cipher) {
                return EBUSY;
        }

        char path[PATH_LEN];
        char keyfile[PATH_LEN];
        char random[PATH_LEN];
        int wrbuf = sys_opt_get_int(str, "wrbuf", DEFAULT_WRBUF);
        int slot = sys_opt_get_int(str, "slot", -1);

        if ((sys_opt_get_str_copy(str, "path", path, sizeof(path)) == 0) || (wrbuf < CRYPT_SECTOR_SIZE) ||
                (wrbuf > MAX_WRBUF) || (wrbuf % CRYPT_SECTOR_SIZE) || (slot < -1) || (slot >= CRYPT_SLOTS)) {
                return EINVAL;
        }

        if (sys_opt_get_str_copy(str, "random", random, sizeof(random)) == 0) {
                sys_strlcpy(random, DEFAULT_RANDOM, sizeof(random));
        }

        bool use_keyfile = sys_opt_get_str_copy(str, "keyfile", keyfile, sizeof(keyfile)) > 0;

        if (hdl->dev) {
                sys_fclose(hdl->dev);
                hdl->dev = NULL;
        }

        int err = sys_fopen(path, O_RDWR, 0, &hdl->dev);
        if ((err == EROFS) || (err == EACCES)) {
                err = sys_fopen(path, O_RDONLY, 0, &hdl->dev);
        }

        if (!err && (cast(u32_t, wrbuf) != hdl->buf_size)) {
                sys_free(cast(void **, &hdl->buf));
                hdl->buf_size = 0;

                /* cache line aligned in DMA capable memory: device can use buffer without copy */
                err = sys_malloc2(wrbuf, _CPUCTL_CACHE_ALIGN, NULL, _MM_FLAG__DMA, _MM_FLAG__DMA,
                        cast(void **, &hdl->buf));
                if (!err) {
                        hdl->buf_size = wrbuf;
                }
        }

        if (!err) {
                struct stat st;
                err = sys_fstat(hdl->dev, &st);
                hdl->is_dev = !err && (S_ISBLK(st.st_mode) || S_ISCHR(st.st_mode));
                hdl->devid = st.st_dev;
        }

        if (!err) {
                err = strdup_replace(path, &hdl->path);
        }

        if (!err) {
                err = strdup_replace(random, &hdl->random);
        }

        if (!err && use_keyfile) {
                err = open_by_key_file(hdl, keyfile, slot);
        }

        if (err && hdl->dev) {
                sys_fclose(hdl->dev);
                hdl->dev = NULL;
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
