/*==============================================================================
@file    host.h

@author  Daniel Zorychta

@brief   Interface between dnx RTOS and host operating system (POSIX simulator).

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
 * NOTE: This header is the only connection between dnx RTOS code and the host
 *       code. It is included by both sides, so it can use only basic C types.
 *       The dnx RTOS headers redefine standard types (pid_t, time_t, struct
 *       timeval, ...), so host headers and dnx headers cannot be mixed in
 *       a single compilation unit.
 *
 *       All functions are short and non-blocking. They are executed in the
 *       critical section, so the scheduler tick (signal) cannot switch tasks
 *       while host library is in use (host library locks).
 */

#ifndef _HOST_H_
#define _HOST_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/*==============================================================================
  Exported macros
==============================================================================*/
/** maximal number of simulated UARTs */
#define _HOST_UART_COUNT 16

/** maximal number of host disks */
#define _HOST_DISK_COUNT 10

/** maximal length of host file system path */
#define _HOST_FS_PATH_MAX 1024

/** maximal length of host file name */
#define _HOST_FS_NAME_MAX 255

/* host file system open flags */
#define _HOST_FS_O_RDONLY 0x00
#define _HOST_FS_O_WRONLY 0x01
#define _HOST_FS_O_RDWR   0x02
#define _HOST_FS_O_CREAT  0x10
#define _HOST_FS_O_EXCL   0x20
#define _HOST_FS_O_TRUNC  0x40

/*==============================================================================
  Exported object types
==============================================================================*/
/** error codes returned by host file system functions (independent of errno values) */
enum _host_err {
        _HOST_ESUCC = 0,
        _HOST_EPERM,
        _HOST_ENOENT,
        _HOST_EIO,
        _HOST_EBADF,
        _HOST_ENOMEM,
        _HOST_EACCES,
        _HOST_EBUSY,
        _HOST_EEXIST,
        _HOST_EXDEV,
        _HOST_ENOTDIR,
        _HOST_EISDIR,
        _HOST_EINVAL,
        _HOST_EMFILE,
        _HOST_EFBIG,
        _HOST_ENOSPC,
        _HOST_EROFS,
        _HOST_ENAMETOOLONG,
        _HOST_ENOTEMPTY,
        _HOST_ENOTSUP,
        _HOST_EOTHER,
};

/** host file type */
enum _host_ftype {
        _HOST_FTYPE_FILE,
        _HOST_FTYPE_DIR,
        _HOST_FTYPE_OTHER,
};

/** host file information */
struct _host_stat {
        uint64_t size;
        int64_t mtime;
        int64_t ctime;
        uint32_t perm; /*!< permission bits (0777) */
        enum _host_ftype type;
};

/** host file system information */
struct _host_statfs {
        uint64_t bsize;
        uint64_t blocks;
        uint64_t bfree;
        uint64_t files;
        uint64_t ffree;
};

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
/* system */
extern int _dnx_main(void);
extern void _host_exit(int status) __attribute__((noreturn));
extern void _host_restart(void) __attribute__((noreturn));
extern void _host_print(const char *str);
extern const char *_host_get_fault_info(void);

/* memory */
extern void *_host_get_ram(size_t *size);
extern int _host_drvset_map(void *flash, size_t flash_size, void *ram, size_t ram_size);

/* time */
extern uint64_t _host_get_monotonic_us(void);
extern int64_t _host_get_realtime_us(void);
extern void _host_sleep_us(uint32_t us);

/* UART */
extern bool _host_uart_is_available(int port);
extern int _host_uart_configure(int port, uint32_t baud, int parity, int stop_bits);
extern int _host_uart_read(int port, void *buf, size_t len);
extern int _host_uart_write(int port, const void *buf, size_t len);

/* GPIO (board model) */
extern void _host_gpio_output(int port, uint32_t state, uint32_t changed);
extern uint32_t _host_gpio_input(int port, uint32_t *level);

/* ADC (board model): voltage of channel [uV], result: 0 or -1 (no channel) */
extern int _host_adc_read(int adc, int channel, uint32_t *uv);

/* PWM (board model): settings of channel, output frequency: clock / prescaler / (reload + 1) */
extern void _host_pwm_output(int pwm, int channel, bool enabled, uint32_t clock, uint32_t prescaler, uint32_t reload,
        uint32_t value);

/* IRQ (board model): number of pulses counted on line, result: 0 or -1 (no line) */
extern int _host_irq_counter(int irq, int line, uint32_t *count);

/* IRQ (board model): counted edges of the pin connected to line (none: line is disabled) */
extern void _host_irq_configure(int irq, int line, bool falling, bool rising);

/* IRQ (board model): port of pin connected to line, -1: selected by board script, result: 0 or -1 */
extern int _host_irq_connect(int irq, int line, int port);

/* IRQ (board model): software trigger of line */
extern void _host_irq_trigger(int irq, int line);

/* random data of host generator, result: 0 or -1 */
extern int _host_random(void *buf, size_t len);

/* watchdog (WDG driver): the simulator is restarted when the system does not reset the watchdog
 * on time. The watchdog works independently of the system (own host thread), as the watchdog
 * peripheral, so it resets the simulator also when the system hangs. Timeout is set once (the
 * watchdog cannot be stopped), results: 0 or -1 */
extern int _host_wdg_start(uint32_t timeout_ms);
extern void _host_wdg_reset(void);

/* I2C master (board model), results: 0: ACK, 1: NACK, -1: error */
#define _HOST_I2C_ADDR_10BIT 0x8000
extern int _host_i2c_start(int bus);
extern int _host_i2c_address(int bus, uint16_t address, bool read);
extern int _host_i2c_write(int bus, const uint8_t *src, size_t count, size_t *written);
extern int _host_i2c_read(int bus, uint8_t *dst, size_t count);
extern void _host_i2c_stop(int bus);

/* DCI (digital camera interface, board model): frame of the camera model (len: length of the
 * whole frame, greater than size: frame is truncated), result: 0 or -1 */
extern bool _host_dci_is_available(int dci);
extern int _host_dci_capture(int dci, void *buf, size_t size, size_t *len);

/* SPI master (board model), flags: bits 0-1 SPI mode, _HOST_SPI_LSB_FIRST; result: 0 or -1 */
#define _HOST_SPI_LSB_FIRST 0x04
extern int _host_spi_transfer(int bus, const uint8_t *tx, uint8_t *rx, size_t count, uint8_t fill, unsigned flags);

/* LCD (board panel): framebuffer shown by the panel in a web browser (fb NULL: detach), format: pixel
 * format of the LTDC driver (LTDC_pixel_format_t), bg_*: background color */
extern void _host_lcd_attach(const void *fb, uint16_t width, uint16_t height, int format, uint8_t bg_r,
                             uint8_t bg_g, uint8_t bg_b);

/* Ethernet (TAP) */
extern bool _host_eth_is_available(void);
extern bool _host_eth_is_link_up(void);
extern int _host_eth_read(void *buf, size_t len);
extern int _host_eth_write(const void *buf, size_t len);

/* sockets of host (HOSTNET driver, hostsock.c), addresses and ports in host byte order. Functions are
 * non-blocking, results: -(enum _host_sock_err) on error */
enum _host_sock_err {
        _HOST_SOCK_EAGAIN = 1,
        _HOST_SOCK_EREFUSED,
        _HOST_SOCK_ERESET,
        _HOST_SOCK_ETIMEOUT,
        _HOST_SOCK_EUNREACH,
        _HOST_SOCK_EINUSE,
        _HOST_SOCK_EACCES,
        _HOST_SOCK_EMSGSIZE,
        _HOST_SOCK_EMFILE,
        _HOST_SOCK_EOTHER,
};
#define _HOST_SOCK_POLL_RX 0x01
#define _HOST_SOCK_POLL_TX 0x02
extern int _host_sock_open(bool stream, int bufsize);
extern int _host_sock_open_icmp(void);
extern int _host_sock_bind(int fd, uint32_t addr, uint16_t port);
extern int _host_sock_bind_group(int fd, uint16_t port, uint32_t group, bool local);
extern void _host_sock_multicast_local(int fd);
extern int _host_sock_listen(int fd);
extern int _host_sock_accept(int fd, uint32_t *addr, uint16_t *port, int bufsize);
extern int _host_sock_connect(int fd, uint32_t addr, uint16_t port);
extern int _host_sock_connect_result(int fd);
extern int _host_sock_send(int fd, const void *buf, size_t len, uint32_t addr, uint16_t port);
extern int _host_sock_recv(int fd, void *buf, size_t len, uint32_t *addr, uint16_t *port);
extern int _host_sock_send_icmp(int fd, const void *buf, size_t len, uint32_t addr);
extern int _host_sock_recv_icmp(int fd, void *buf, size_t len, uint32_t *addr);
extern int _host_sock_keepalive(int fd, unsigned period_s);
extern void _host_sock_shutdown(int fd, bool rd, bool wr);
extern void _host_sock_close(int fd);
extern int _host_sock_poll(int fd, int events);
extern uint32_t _host_sock_local_address(void);
extern int _host_sock_resolve(const char *name, uint32_t *addr);

/* USB device (USB/IP server), one connection at a time */
extern bool _host_usbip_is_available(void);
extern bool _host_usbip_poll(void);
extern size_t _host_usbip_available(void);
extern int _host_usbip_read(void *buf, size_t len);
extern int _host_usbip_write(const void *buf, size_t len);
extern void _host_usbip_close(void);

/* USB host (USB/IP client), one device */
extern bool _host_usbh_is_available(void);
extern const char *_host_usbh_get_busid(void);
extern bool _host_usbh_connect(void);
extern bool _host_usbh_is_connected(void);
extern size_t _host_usbh_available(void);
extern int _host_usbh_read(void *buf, size_t len);
extern int _host_usbh_write(const void *buf, size_t len);
extern void _host_usbh_close(void);

/* disks */
extern int _host_disk_open(int disk, uint64_t *size, bool *read_only);
extern void _host_disk_close(int disk);
extern int _host_disk_read(int disk, uint64_t offset, void *buf, size_t len);
extern int _host_disk_write(int disk, uint64_t offset, const void *buf, size_t len);
extern int _host_disk_sync(int disk);

/* host file system (directory shared with simulator) */
extern int _host_fs_open(const char *path, uint32_t flags, uint32_t perm, int *fd);
extern int _host_fs_close(int fd);
extern int _host_fs_read(int fd, uint64_t offset, void *buf, size_t len, size_t *rdcnt);
extern int _host_fs_write(int fd, uint64_t offset, const void *buf, size_t len, size_t *wrcnt);
extern int _host_fs_sync(int fd);
extern int _host_fs_syncfs(const char *path);
extern int _host_fs_fstat(int fd, struct _host_stat *stat);
extern int _host_fs_stat(const char *path, struct _host_stat *stat);
extern int _host_fs_mkdir(const char *path, uint32_t perm);
extern int _host_fs_remove(const char *path);
extern int _host_fs_rename(const char *old_path, const char *new_path);
extern int _host_fs_chmod(const char *path, uint32_t perm);
extern int _host_fs_opendir(const char *path, void **dir);
extern int _host_fs_readdir(void *dir, char *name, size_t name_len, struct _host_stat *stat);
extern void _host_fs_rewinddir(void *dir);
extern int _host_fs_closedir(void *dir);
extern int _host_fs_statfs(const char *path, struct _host_statfs *statfs);

#ifdef __cplusplus
}
#endif

#endif /* _HOST_H_ */
/*==============================================================================
  End of file
==============================================================================*/
