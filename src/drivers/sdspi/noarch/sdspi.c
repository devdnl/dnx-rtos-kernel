/*==============================================================================
@file    sdspi.c

@author  Daniel Zorychta

@brief   This file support SD in SPI mode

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

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "drivers/class/storage/ioctl.h"
#include "drivers/ioctl_requests.h"
#include "noarch/sdspi_cfg.h"
#include "../sdspi_ioctl.h"

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/

/*==============================================================================
  Local types, enums definitions
==============================================================================*/
/** card command definitions */
typedef enum {
        SD_CMD__CMD0 = (0x40 + 0),    // GO_IDLE_STATE, -
        SD_CMD__CMD1 = (0x40 + 1),    // SEND_OP_COND (MMC), -
        SD_CMD__CMD2 = (0x40 + 2),    // ALL_SEND_CID, R2
        SD_CMD__CMD3 = (0x40 + 3),    // SEND_RELATIVE_ADDR, R6
        SD_CMD__CMD4 = (0x40 + 3),    // SET_DSR, -
        SD_CMD__CMD6 = (0x40 + 6),    // SWITCH_FUNC, R1
        SD_CMD__ACMD6 = (0xC0 + 6),   // SET_BUS_WIDTH, R1
        SD_CMD__CMD7 = (0x40 + 7),    // SELECT/DESELECT_CARD, R1b/-
        SD_CMD__CMD8 = (0x40 + 8),    // SEND_IF_COND, R7
        SD_CMD__CMD9 = (0x40 + 9),    // SEND_CSD, R2
        SD_CMD__CMD10 = (0x40 + 10),  // SEND_CID, R2
        SD_CMD__CMD12 = (0x40 + 12),  // STOP_TRANSMISSION, R1b
        SD_CMD__CMD13 = (0x40 + 13),  // SEND_STATUS (SDC), R1
        SD_CMD__ACMD13 = (0xC0 + 13), // SD_STATUS (SDC), R1
        SD_CMD__CMD16 = (0x40 + 16),  // SET_BLOCKLEN, R1
        SD_CMD__CMD17 = (0x40 + 17),  // READ_SINGLE_BLOCK, R1
        SD_CMD__CMD18 = (0x40 + 18),  // READ_MULTIPLE_BLOCK, R1
        SD_CMD__CMD23 = (0x40 + 23),  // SET_BLOCK_COUNT (MMC)
        SD_CMD__ACMD22 = (0xC0 + 22), // SEND_NUM_WR_BLOCKS, R1
        SD_CMD__ACMD23 = (0xC0 + 23), // SET_WR_BLK_ERASE_COUNT, R1
        SD_CMD__CMD24 = (0x40 + 24),  // WRITE_BLOCK, R1
        SD_CMD__CMD25 = (0x40 + 25),  // WRITE_MULTIPLE_BLOCK, R1
        SD_CMD__CMD27 = (0x40 + 27),  // PROGRAM_CSD, R1
        SD_CMD__CMD28 = (0x40 + 28),  // SET_WRITE_PROT, R1b
        SD_CMD__CMD29 = (0x40 + 29),  // CLR_WRITE_PROT, R1b
        SD_CMD__CMD30 = (0x40 + 30),  // SEND_WRITE_PROT, R1
        SD_CMD__CMD32 = (0x40 + 32),  // ERASE_WR_BLK_START, R1
        SD_CMD__CMD33 = (0x40 + 33),  // ERASE_WR_BLK_END, R1
        SD_CMD__CMD38 = (0x40 + 38),  // ERASE, R1b
        SD_CMD__ACMD41 = (0xC0 + 41), // SD_SEND_OP_COND, R3
        SD_CMD__CMD42 = (0x40 + 42),  // LOCK_UNLOCK, R1
        SD_CMD__ACMD42 = (0xC0 + 42), // SET_CLR_CARD_DETECT, R1
        SD_CMD__ACMD51 = (0xC0 + 51), // SEND_SCR, R1
        SD_CMD__CMD55 = (0x40 + 55),  // APP_CMD, R1
        SD_CMD__CMD56 = (0x40 + 56),  // GEN_CMD, R1
        SD_CMD__CMD58 = (0x40 + 58)   // READ_OCR, R1
} SD_cmd_t;

/** card types */
typedef struct {
        enum {
                SD_TYPE__UNKNOWN,
                SD_TYPE__MMC,
                SD_TYPE__SD1,
                SD_TYPE__SD2
        } type;

        bool block;
} SD_type_t;

typedef struct {
        u32_t RESPONSE[4];
} SD_response_t;

/** driver instance */
typedef struct {
        u8_t major;
        u8_t minor;
        kfile_t *SPI_file;
        kmtx_t *protect_mtx;
        u32_t timeout_ms;
        SD_type_t type;
        bool initialized;
        u32_t size_blocks;
} SDSPI_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure(SDSPI_t *hdl, const SDSPI_config_t *sdspi_cfg);
static void SPI_select_card(SDSPI_t *hdl);
static void SPI_deselect_card(SDSPI_t *hdl);
static u8_t SPI_transive(SDSPI_t *hdl, u8_t out);
static int SPI_transmit_block(SDSPI_t *hdl, const u8_t *block, size_t count);
static int SPI_receive_block(SDSPI_t *hdl, u8_t *block, size_t count);
static u8_t card_send_cmd(SDSPI_t *hdl, SD_cmd_t cmd, u32_t arg);
static u8_t card_wait_ready(SDSPI_t *hdl);
static u8_t card_wait_token(SDSPI_t *hdl);
static bool card_leave_idle(SDSPI_t *hdl, SD_cmd_t cmd, u32_t arg, clock_t tref);
static bool card_receive_data_block(SDSPI_t *hdl, u8_t *buff);
static bool card_transmit_data_block(SDSPI_t *hdl, const u8_t *buff, u8_t token);
static ssize_t card_read_sectors(SDSPI_t *hdl, u8_t *dst, size_t nsectors, u64_t lseek);
static ssize_t card_write_sectors(SDSPI_t *hdl, const u8_t *src, size_t nsectors, u64_t lseek);
static int card_initialize(SDSPI_t *hdl);
static int card_initialize_slow(SDSPI_t *hdl);
static int card_read(SDSPI_t *hdl, u8_t *dst, size_t count, u64_t lseek, size_t *rdcnt);
static int card_write(SDSPI_t *hdl, const u8_t *src, size_t count, u64_t lseek, size_t *wrcnt);
static int configure_str(SDSPI_t *hdl, const char *str);

/*==============================================================================
  Local object definitions
==============================================================================*/
MODULE_NAME(SDSPI);

static const u16_t SECTOR_SIZE = 512;

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize device
 *
 * @param[out]          **device_handle        device allocated memory
 * @param[in ]            major                major device number
 * @param[in ]            minor                minor device number
 * @param[in ]            config               configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_INIT(SDSPI, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        SDSPI_t *hdl = NULL;
        int err = sys_zalloc(sizeof(SDSPI_t), cast(void **, &hdl));
        if (!err) {
                hdl->major = major;
                hdl->minor = minor;

                err = sys_mutex_create(KMTX_TYPE_NORMAL, &hdl->protect_mtx);
                if (!err) {
                        if (config) {
                                err = configure_str(hdl, config);
                        }
                }

                if (err) {
                        if (hdl->protect_mtx) {
                                sys_mutex_destroy(hdl->protect_mtx);
                        }

                        sys_free(cast(void **, &hdl));
                }
        }

        *device_handle = hdl;

        return err;
}

//==============================================================================
/**
 * @brief Release device
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_RELEASE(SDSPI, void *device_handle)
{
        SDSPI_t *hdl = device_handle;

        int err = sys_mutex_trylock(hdl->protect_mtx);
        if (!err) {
                sys_fclose(hdl->SPI_file);
                sys_mutex_destroy(hdl->protect_mtx);
                sys_free(cast(void **, &hdl));
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_OPEN(SDSPI, void *device_handle, u32_t flags)
{
        UNUSED_ARG2(device_handle, flags);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Close device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           force                  device force close (true)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_CLOSE(SDSPI, void *device_handle, bool force)
{
        UNUSED_ARG2(device_handle, force);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Write data to device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           mode                   write mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_WRITE(SDSPI, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG1(mode);

        SDSPI_t *hdl = device_handle;
        int err = ENOMEDIUM;

        if (hdl->size_blocks > 0) {
                err = sys_mutex_lock(hdl->protect_mtx, _WAIT_FOREVER_MS);
                if (!err) {
                        u64_t lseek = *fpos;
                        err = card_write(hdl, src, count, lseek, wrcnt);
                        sys_mutex_unlock(hdl->protect_mtx);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Read data from device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           mode                   read mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_READ(SDSPI, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        SDSPI_t *hdl = device_handle;
        int err = ENOMEDIUM;

        if (hdl->size_blocks > 0) {
                err = sys_mutex_lock(hdl->protect_mtx, _WAIT_FOREVER_MS);
                if (!err) {
                        u64_t lseek = *fpos;
                        err = card_read(hdl, dst, count, lseek, rdcnt);
                        sys_mutex_unlock(hdl->protect_mtx);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief IO control
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_IOCTL(SDSPI, void *device_handle, int request, void *arg)
{
        SDSPI_t *hdl = device_handle;

        int err = EBADRQC;

        switch (request) {
        case IOCTL_SDSPI__CONFIGURE: {
                err = configure(hdl, arg);
                break;
        }

        case IOCTL_SDSPI__CONFIGURE_STR:
                err = configure_str(hdl, arg);
                break;

        case IOCTL_SDSPI__INITIALIZE_CARD:
                err = sys_mutex_lock(hdl->protect_mtx, _WAIT_FOREVER_MS);
                if (!err) {
                        err = card_initialize(hdl);
                        sys_mutex_unlock(hdl->protect_mtx);
                }
                break;

        default:
                err = EBADRQC;
        }

        return err;
}

//==============================================================================
/**
 * @brief Flush device
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_FLUSH(SDSPI, void *device_handle)
{
        UNUSED_ARG1(device_handle);

        return ESUCC;
}

//==============================================================================
/**
 * @brief Function make basic configuration.
 *
 * @param[in]   hdl             driver's memory handle
 * @param[in]   sdspi_cfg       configuration
 *
 * @retval One of errno value (errno.h).
 */
//==============================================================================
static int configure(SDSPI_t *hdl, const SDSPI_config_t *sdspi_cfg)
{
        int err = EINVAL;

        if (hdl->SPI_file) {
                err = sys_fclose(hdl->SPI_file);
                if (err) {
                        return err;
                }
        }

        err = sys_fopen(sdspi_cfg->filepath, O_RDWR, 0, &hdl->SPI_file);
        if (!err) {

                hdl->timeout_ms = sdspi_cfg->timeout;

                SPI_config_t spi_cfg;
                err = sys_ioctl(hdl->SPI_file, IOCTL_SPI__GET_CONFIGURATION, &spi_cfg);
                if (!err) {

                        spi_cfg.mode = SPI_MODE__0;
                        spi_cfg.msb_first = true;

                        err = sys_ioctl(hdl->SPI_file, IOCTL_SPI__SET_CONFIGURATION, &spi_cfg);
                }

                if (err) {
                        sys_fclose(hdl->SPI_file);
                        hdl->SPI_file = NULL;

                } else {
                        /* card is initialized at start, other cards by IOCTL_SDSPI__INITIALIZE_CARD */
                        if (sys_mutex_lock(hdl->protect_mtx, _WAIT_FOREVER_MS) == ESUCC) {
                                int cerr = card_initialize(hdl);
                                sys_mutex_unlock(hdl->protect_mtx);

                                if (cerr) {
                                        dev_dbg(hdl, "card not initialized (%d)", cerr);
                                }
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Device information
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *device_stat            device status
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_STAT(SDSPI, void *device_handle, struct vfs_dev_stat *device_stat)
{
        SDSPI_t *hdl = device_handle;

        device_stat->st_blksize = SECTOR_SIZE;

        if (hdl->initialized) {
                device_stat->st_size = cast(u64_t, hdl->size_blocks) * SECTOR_SIZE;
        } else {
                device_stat->st_size = 0;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief Function select card
 *
 * @param[in] hdl       partition handler
 *
 * @return None
 */
//==============================================================================
static void SPI_select_card(SDSPI_t *hdl)
{
        sys_ioctl(hdl->SPI_file, IOCTL_SPI__SELECT);
}

//==============================================================================
/**
 * @brief Function deselect card
 *
 * @param[in] hdl       partition handler
 *
 * @return None
 */
//==============================================================================
static void SPI_deselect_card(SDSPI_t *hdl)
{
        sys_ioctl(hdl->SPI_file, IOCTL_SPI__DESELECT);
}

//==============================================================================
/**
 * @brief Function send byte by SPI peripheral
 *
 * @param[in] hdl       partition handler
 * @param[in] out       data to send
 *
 * @return received byte
 */
//==============================================================================
static u8_t SPI_transive(SDSPI_t *hdl, u8_t out)
{
        SPI_transceive_t tr;
        tr.count = 1;
        tr.rx_buffer = &out;
        tr.tx_buffer = &out;
        tr.separated = false;
        tr.next = NULL;

        if (sys_ioctl(hdl->SPI_file, IOCTL_SPI__TRANSCEIVE, &tr) == ESUCC) {
                return out;
        } else {
                return 0x00;
        }
}

//==============================================================================
/**
 * @brief Transmit block by using SPI
 *
 * @param[in]  hdl      partition handler
 * @param[in]  block    block address
 * @param[in]  count    block size
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int SPI_transmit_block(SDSPI_t *hdl, const u8_t *block, size_t count)
{
        size_t wrcnt;
        return sys_fwrite(block, count, &wrcnt, hdl->SPI_file);
}

//==============================================================================
/**
 * @brief Receive block by usig SPI
 *
 * @param[in]  hdl      partition handler
 * @param[out] block    block address
 * @param[in]  count    block size
 *
 * @return  One of errno value (errno.h).
 */
//==============================================================================
static int SPI_receive_block(SDSPI_t *hdl, u8_t *block, size_t count)
{
        size_t rdcnt;
        return sys_fread(block, count, &rdcnt, hdl->SPI_file);
}

//==============================================================================
/**
 * @brief Function wait for card ready
 *
 * @note  The timeout is checked before each transfer, so the byte received
 *        after the timeout is still checked (one long transfer, e.g. when the
 *        task is preempted, does not end waiting without checking the card).
 *
 * @param[in] hdl       partition handler
 *
 * @return card response
 */
//==============================================================================
static u8_t card_wait_ready(SDSPI_t *hdl)
{
        u8_t response;
        bool expired;
        clock_t tref = sys_get_uptime_ms();

        do {
                expired = sys_is_time_expired(tref, hdl->timeout_ms);
                response = SPI_transive(hdl, 0xFF);
        } while ((response != 0xFF) && !expired);

        return response;
}

//==============================================================================
/**
 * @brief Function wait for data token (first byte other than 0xFF).
 *
 * @note  The timeout is checked as in card_wait_ready().
 *
 * @param[in] hdl       partition handler
 *
 * @return token (0xFE: start of data block), 0xFF on timeout
 */
//==============================================================================
static u8_t card_wait_token(SDSPI_t *hdl)
{
        u8_t token;
        bool expired;
        clock_t tref = sys_get_uptime_ms();

        do {
                expired = sys_is_time_expired(tref, hdl->timeout_ms);
                token = SPI_transive(hdl, 0xFF);
        } while ((token == 0xFF) && !expired);

        return token;
}

//==============================================================================
/**
 * @brief Function send command until card leaves idle state (response 0).
 *
 * @note  The timeout is checked before each command as in card_wait_ready().
 *
 * @param[in] hdl       partition handler
 * @param[in] cmd       card command
 * @param[in] arg       command's argument
 * @param[in] tref      time reference of the timeout
 *
 * @return true if card left idle state, false on timeout
 */
//==============================================================================
static bool card_leave_idle(SDSPI_t *hdl, SD_cmd_t cmd, u32_t arg, clock_t tref)
{
        for (;;) {
                bool expired = sys_is_time_expired(tref, hdl->timeout_ms);

                if (card_send_cmd(hdl, cmd, arg) == 0) {
                        return true;
                }

                if (expired) {
                        return false;
                }

                sys_sleep_ms(1);
        }
}

//==============================================================================
/**
 * @brief Function transmit command to card
 *
 * @param[in] hdl       partition handler
 * @param[in] cmd       card command
 * @param[in] arg       command's argument
 *
 * @return Response byte.
 */
//==============================================================================
static u8_t card_send_cmd(SDSPI_t *hdl, SD_cmd_t cmd, u32_t arg)
{
        u8_t response;

        /* ACMD<n> is the command sequence of CMD55-CMD<n> */
        if (cmd & 0x80) {
                cmd &= 0x7F;
                response = card_send_cmd(hdl, SD_CMD__CMD55, 0);
                if (response > 1) {
                        return response;
                }
        }

        /* select the card and wait for ready */
        SPI_deselect_card(hdl);
        SPI_select_card(hdl);

        if (card_wait_ready(hdl) != 0xFF) {
                return 0xFF;
        }

        /* send command packet */
        u8_t buf[8], len = 0;
        buf[len++] = cmd;
        buf[len++] = arg >> 24;
        buf[len++] = arg >> 16;
        buf[len++] = arg >> 8;
        buf[len++] = arg;

        switch (cmd) {
        case SD_CMD__CMD0:
                buf[len++] = 0x95;
                break;
        case SD_CMD__CMD8:
                buf[len++] = 0x87;
                break;
        default:
                buf[len++] = 0x01;
                break;
        }

        if (cmd == SD_CMD__CMD12) {
                buf[len++] = 0xFF; /* Skip a stuff byte when stop reading */
        }

        SPI_transmit_block(hdl, buf, len);

        /* wait for a valid response in timeout of 10 attempts */
        int n = 10;
        do {
                response = SPI_transive(hdl, 0xFF);

        } while ((response & 0x80) && --n);

        return response;
}

//==============================================================================
/**
 * @brief Function receive data block
 *
 * @param[in]   hdl             partition handler
 * @param[out]  buff            data buffer (sector size)
 *
 * @retval true if success
 * @retval false if error
 */
//==============================================================================
static bool card_receive_data_block(SDSPI_t *hdl, u8_t *buff)
{
        if (card_wait_token(hdl) != 0xFE) {
                return false;
        }

        /* block send */
        SPI_receive_block(hdl, buff, SECTOR_SIZE);

        /* discard CRC */
        u8_t crc[2];
        SPI_receive_block(hdl, crc, 2);

        return true;
}

//==============================================================================
/**
 * @brief Function transmit data block
 *
 * @param[in]  hdl              partition handler
 * @param[in]  buff             source buffer (sector size)
 * @param[in]  toke             token to send
 *
 * @retval true if success
 * @retval false if error
 */
//==============================================================================
static bool card_transmit_data_block(SDSPI_t *hdl, const u8_t *buff, u8_t token)
{
        if (card_wait_ready(hdl) != 0xFF) {
                return false;
        }

        SPI_transive(hdl, token);

        if (token != 0xFD) {
                u8_t dummy_crc_and_response[3];

                SPI_transmit_block(hdl, buff, SECTOR_SIZE);
                SPI_receive_block(hdl, dummy_crc_and_response, 3);

                if ((dummy_crc_and_response[2] & 0x1F) != 0x05) {
                        return false;
                }
        }

        return true;
}

//==============================================================================
/**
 * @brief Function read whole sectors
 *
 * @param[in]   hdl             driver's memory handle
 * @param[out]  dst             destination
 * @param[in]   nsectors        sectors to read
 * @param[in]   lseek           file index
 *
 * @retval number of read sectors
 */
//==============================================================================
static ssize_t card_read_sectors(SDSPI_t *hdl, u8_t *dst, size_t nsectors, u64_t lseek)
{
        if (hdl->type.block) {
                lseek /= 512;
        }

        /* 1 sector to read */
        ssize_t n = -1;
        if (nsectors == 1) {
                if (card_send_cmd(hdl, SD_CMD__CMD17, cast(u32_t, lseek)) == 0) {
                        if (card_receive_data_block(hdl, dst)) {
                                n = 1;
                        }
                }
        } else {
                if (card_send_cmd(hdl, SD_CMD__CMD18, cast(u32_t, lseek)) == 0) {
                        n = 0;
                        do {
                                if (!card_receive_data_block(hdl, dst)) {
                                        break;
                                }

                                dst += SECTOR_SIZE;

                        } while (++n < (ssize_t)nsectors);

                        /* stop transmission */
                        card_send_cmd(hdl, SD_CMD__CMD12, 0);
                }
        }

        return n;
}

//==============================================================================
/**
 * @brief Function write whole sectors
 *
 * @param[in]   hdl             driver's memory handle
 * @param[out]  src             source
 * @param[in]   nsectors        sectors to read
 * @param[in]   lseek           file index
 *
 * @retval number of written sectors
 */
//==============================================================================
static ssize_t card_write_sectors(SDSPI_t *hdl, const u8_t *src, size_t nsectors, u64_t lseek)
{
        if (hdl->type.block) {
                lseek /= 512;
        }

        /* 1 sector to read */
        ssize_t n = -1;
        if (nsectors == 1) {
                if (card_send_cmd(hdl, SD_CMD__CMD24, cast(u32_t, lseek)) == 0) {
                        if (card_transmit_data_block(hdl, src, 0xFE)) {
                                n = 1;
                        }
                }
        } else {
                if (hdl->type.type == SD_TYPE__SD1 || hdl->type.type == SD_TYPE__SD2) {

                        card_send_cmd(hdl, SD_CMD__ACMD23, nsectors);
                }

                if (card_send_cmd(hdl, SD_CMD__CMD25, cast(u32_t, lseek)) == 0) {
                        n = 0;
                        do {
                                if (!card_transmit_data_block(hdl, src, 0xFC)) {
                                        break;
                                }

                                src += SECTOR_SIZE;
                        } while (++n < cast(ssize_t, nsectors));

                        /* stop transmission */
                        if (!card_transmit_data_block(hdl, NULL, 0xFD)) {
                                n = 0;
                        }
                }
        }

        return n;
}

//==============================================================================
/**
 * @brief Function initialize card
 *
 * @param[in]  hdl      SD module data
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int card_initialize(SDSPI_t *hdl)
{
        if (!hdl->SPI_file) {
                return ENODEV;
        }

        /* card in SPI mode is initialized at clock up to 400 kHz */
        SPI_config_t spi_cfg;
        int err = sys_ioctl(hdl->SPI_file, IOCTL_SPI__GET_CONFIGURATION, &spi_cfg);
        if (err) {
                return err;
        }

        SPI_config_t slow_cfg = spi_cfg;
        slow_cfg.clk_divider = SPI_CLK_DIV__256;

        err = sys_ioctl(hdl->SPI_file, IOCTL_SPI__SET_CONFIGURATION, &slow_cfg);
        if (!err) {
                err = card_initialize_slow(hdl);

                int cerr = sys_ioctl(hdl->SPI_file, IOCTL_SPI__SET_CONFIGURATION, &spi_cfg);
                if (!err) {
                        err = cerr;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Function initialize card (SPI clock is slow).
 *
 * @param[in]  hdl      SD module data
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int card_initialize_slow(SDSPI_t *hdl)
{
        int err = EIO;

        SPI_deselect_card(hdl);
        for (int n = 0; n < 50; n++) {
                static const u8_t BYTE = 0xFF;
                err = sys_ioctl(hdl->SPI_file, IOCTL_SPI__TRANSMIT_NO_SELECT, &BYTE);
                if (err) {
                        dev_dbg(hdl, "SPI trasfer fail: %d", err);
                        return err;
                }
        }

        hdl->type.type = SD_TYPE__UNKNOWN;
        hdl->type.block = false;
        hdl->initialized = false;

        clock_t tref = sys_get_uptime_ms();

        err = ENOMEDIUM;

        if (card_send_cmd(hdl, SD_CMD__CMD0, 0) == 0x01) {
                if (card_send_cmd(hdl, SD_CMD__CMD8, 0x1AA) == 0x01) { /* check SDHC card */

                        u8_t OCR[4];
                        SPI_receive_block(hdl, OCR, sizeof(OCR));

                        if (OCR[2] == 0x01 && OCR[3] == 0xAA) {
                                if (card_leave_idle(hdl, SD_CMD__ACMD41, 1UL << 30, tref) &&
                                        card_send_cmd(hdl, SD_CMD__CMD58, 0) == 0) {

                                        SPI_receive_block(hdl, OCR, sizeof(OCR));

                                        hdl->type.type = SD_TYPE__SD2;
                                        hdl->type.block = (OCR[0] & 0x40) ? true : false;
                                        hdl->initialized = true;
                                        err = ESUCC;
                                } else {
                                        err = ETIME;
                                }
                        }
                } else { /* SDSC or MMC */
                        u8_t cmd;
                        if (card_send_cmd(hdl, SD_CMD__ACMD41, 0) <= 0x01) {
                                hdl->type.type = SD_TYPE__SD1;
                                cmd = SD_CMD__ACMD41; /* SDSC */
                        } else {
                                hdl->type.type = SD_TYPE__MMC;
                                cmd = SD_CMD__CMD1; /* MMC */
                        }

                        /* wait for leaving idle state, set R/W block length to 512 */
                        if (!card_leave_idle(hdl, cmd, 0, tref) ||
                                card_send_cmd(hdl, SD_CMD__CMD16, SECTOR_SIZE) != 0) {

                                hdl->type.type = SD_TYPE__UNKNOWN;
                                hdl->type.block = false;
                                err = ETIME;
                        } else {
                                hdl->initialized = true;
                                err = ESUCC;
                        }
                }
        }

        if (!err) {
                /* clear card size (card type and addressing mode are detected above) */
                hdl->size_blocks = 0;

                // read size
                if (card_send_cmd(hdl, SD_CMD__CMD9, 0) == 0) {
                        if (card_wait_token(hdl) == 0xFE) {
                                u8_t CSD[16];
                                memset(CSD, 0, sizeof(CSD));

                                SPI_receive_block(hdl, CSD, sizeof(CSD));
                                SPI_transive(hdl, 0xFF);
                                SPI_transive(hdl, 0xFF);

                                /* SDC version 2.00 */
                                u32_t size;
                                if ((CSD[0] >> 6) == 1) {
                                        u32_t csize = CSD[9] + ((u16_t)CSD[8] << 8) + 1;
                                        size = csize << 10;
                                } else { /* SDC version 1.XX or MMC*/
                                        u32_t n = (CSD[5] & 15) + ((CSD[10] & 128) >> 7) + ((CSD[9] & 3) << 1) + 2;
                                        u32_t csize = (CSD[8] >> 6) + ((u16_t)CSD[7] << 2) +
                                                ((u16_t)(CSD[6] & 3) << 10) + 1;
                                        size = csize << (n - 9);
                                }

                                printk("SDSPI: %d 512-byte logical blocks", size);
                                hdl->size_blocks = size;
                        }
                }
        }

        SPI_deselect_card(hdl);

        return err;
}

//==============================================================================
/**
 * @brief Read data from card
 *
 * @param[in]   hdl             driver's memory handle
 * @param[out]  dst             destination
 * @param[in]   count           bytes to read
 * @param[in]   lseek           file index
 * @param[out]  rdcnt           number of read bytes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int card_read(SDSPI_t *hdl, u8_t *dst, size_t count, u64_t lseek, size_t *rdcnt)
{
        int err = EIO;

        if (hdl->initialized) {
                /* request is aligned to sector size by the kernel (see API_MOD_STAT) */
                ssize_t n = card_read_sectors(hdl, dst, count / SECTOR_SIZE, lseek);
                if (n >= 0) {
                        *rdcnt = n * SECTOR_SIZE;
                        err = ESUCC;
                }

                SPI_deselect_card(hdl);
        }

        return err;
}

//==============================================================================
/**
 * @brief Write data to card
 *
 * @param[in]  hdl              driver's memory handle
 * @param[in]  src              source
 * @param[in]  count            bytes to write
 * @param[in]  lseek            file index
 * @param[out] wrcnt            number of written bytes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int card_write(SDSPI_t *hdl, const u8_t *src, size_t count, u64_t lseek, size_t *wrcnt)
{
        int err = EIO;

        if (hdl->initialized) {
                /* request is aligned to sector size by the kernel (see API_MOD_STAT) */
                ssize_t n = card_write_sectors(hdl, src, count / SECTOR_SIZE, lseek);
                if (n >= 0) {
                        *wrcnt = n * SECTOR_SIZE;
                        err = ESUCC;
                }

                SPI_deselect_card(hdl);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_SDSPI__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(SDSPI_t *hdl, const char *str)
{
        int err = EINVAL;

        char path[64];
        SDSPI_config_t cfg;
        cfg.filepath = path;
        cfg.timeout = sys_opt_get_int(str, "timeout", 1000);

        if (str && sys_opt_get_str_copy(str, "spi_path", path, sizeof(path)) && cfg.timeout > 0) {
                err = configure(hdl, &cfg);
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
