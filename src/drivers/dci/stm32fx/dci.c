/*==============================================================================
File     dcmi.c

Author   Daniel Zorychta

Brief    Digital Camera Interface Driver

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

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "../dci_ioctl.h"

#if defined(ARCH_stm32f4)
#include "stm32f4/dma_ddi.h"
#include "stm32f4/stm32f4xx.h"
#elif defined(ARCH_stm32f7)
#include "stm32f7/dma_ddi.h"
#include "stm32f7/stm32f7xx.h"
#elif defined(ARCH_stm32h7)
#include "stm32h7/dma_ddi.h"
#include "stm32h7/stm32h7xx.h"
#endif

/*==============================================================================
  Local macros
==============================================================================*/
#if defined(ARCH_stm32h7)
#define DMA_CHANNEL _DMA_DDI_DMA1_2_REQUEST_DCMI
#else
#define DMA_CHANNEL    1
#define DMA_STREAM_PRI 1
#define DMA_STREAM_AUX 7
#endif

/* name of the interrupt handler in the vector table (H7: common with PSSI, also in CPUs without PSSI) */
#if defined(ARCH_stm32h7)
#define DCI_IRQ_HANDLER DCMI_PSSI_IRQHandler
#else
#define DCI_IRQ_HANDLER DCMI_IRQHandler
#endif

#define DMA_MAX_TRANSFER 65535
#define DMA_TIMEOUT      1000

/* size of the captured frame: crop window (in pixels) or the whole image */
#define FRAME_WIDTH  (__DCI_CROP__ ? __DCI_CROP_WIDTH__ : __DCI_CAM_RES_X__)
#define FRAME_HEIGHT (__DCI_CROP__ ? __DCI_CROP_HEIGHT__ : __DCI_CAM_RES_Y__)
#define LINE_SIZE    (FRAME_WIDTH * __DCI_BYTES_PER_PIXEL__)
#define FRAME_SIZE   (LINE_SIZE * FRAME_HEIGHT)

/* JPEG buffer is transferred by words */
#define JPEG_BUF_ALIGN ((_CPUCTL_CACHE_ALIGN > 4) ? _CPUCTL_CACHE_ALIGN : 4)

/* end of JPEG frame: polling of the FIFO of the DCMI and of the DMA stream flush */
#define STOP_POLL_LOOPS 100000

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        ksem_t *event;           // event
        dev_lock_t lock;         // device lock
        u8_t *frame;             // JPEG mode: DMA buffer of the compressed frame
        size_t frame_size;       // JPEG mode: size of the DMA buffer
        volatile bool dma_error; // DMA transfer error (set in ISR)
        u16_t tleft;             // number of DMA transfers to do
        u16_t TSIZEW;            // DMA transfer size (in Words)
        u16_t TCOUNT;            // DMA transfers count
} DCI_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static bool DMA_callback(DMA_Stream_TypeDef *stream, u8_t SR, void *arg);
static int allocate_frame_buffer(DCI_t *hdl, const char *config);
static int stop_jpeg_transfer(DCI_t *hdl, u32_t dmad, size_t *received);
static u32_t reserve_DMA(void);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(DCI);

static DCI_t *DCI;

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
API_MOD_INIT(DCI, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        int err = EFAULT;

        if (major == 0 && minor == 0) {
                err = sys_zalloc(sizeof(DCI_t), device_handle);
                if (!err) {
                        DCI = *device_handle;
                        drv_unlock(&DCI->lock, true);

                        err = sys_semaphore_create(1, 0, &DCI->event);
                        if (!err) {

                                SET_BIT(RCC->AHB2ENR, RCC_AHB2ENR_DCMIEN);
                                (void)READ_BIT(RCC->AHB2ENR, RCC_AHB2ENR_DCMIEN); /* clock enable delay */

                                DCMI->CR = __DCI_EDM__ | __DCI_FCRC__ | __DCI_VSPOL__ | __DCI_HSPOL__ | __DCI_PCKPOL__ |
                                        __DCI_ESS__ | __DCI_JPEG__ | __DCI_CROP__ | DCMI_CR_CM;

                                DCMI->ICR = 0xFF;

                                DCMI->ESCR = (__DCI_FEC__ << 0) | (__DCI_LEC__ << 8) | (__DCI_LSC__ << 16) |
                                        (__DCI_FSC__ << 24);

                                DCMI->ESUR = (__DCI_FSU__ << 0) | (__DCI_LSU__ << 8) | (__DCI_LEU__ << 16) |
                                        (__DCI_FEU__ << 24);

                                /*
                                 * crop window: HOFFCNT and CAPCNT are counts of pixel clocks
                                 * (bytes of 8-bit interface), VST and VLINE are lines; CAPCNT
                                 * and VLINE are counts - 1 (RM0090, DCMI_CWSTRT, DCMI_CWSIZE)
                                 */
                                if (__DCI_CROP__) {
                                        DCMI->CWSTRTR = ((__DCI_CROP_START_X__ * __DCI_BYTES_PER_PIXEL__) << 0) |
                                                (__DCI_CROP_START_Y__ << 16);

                                        DCMI->CWSIZER = ((__DCI_CROP_WIDTH__ * __DCI_BYTES_PER_PIXEL__ - 1) << 0) |
                                                ((__DCI_CROP_HEIGHT__ - 1) << 16);
                                }

                                if (__DCI_JPEG__) {
                                        NVIC_EnableIRQ(DCMI_IRQn);
                                        NVIC_SetPriority(DCMI_IRQn, __DCI_IRQ_PRIORITY__);
                                        NVIC_ClearPendingIRQ(DCMI_IRQn);
                                }

                                SET_BIT(DCMI->CR, DCMI_CR_ENABLE);

                                // calculate max DMA transfer size and number of transfers
                                if (__DCI_JPEG__) {
                                        /*
                                         * JPEG stream has unknown length: the whole frame is
                                         * captured by a single DMA transfer to the buffer of the
                                         * driver (DMA capable memory) and the transfer is finished
                                         * by the frame interrupt of the peripheral.
                                         */
                                        printk("%s: enabled JPEG mode", GET_MODULE_NAME());

                                        err = allocate_frame_buffer(DCI, config);
                                        if (err) {
                                                NVIC_DisableIRQ(DCMI_IRQn);
                                                CLEAR_BIT(DCMI->CR, DCMI_CR_ENABLE);
                                                CLEAR_BIT(RCC->AHB2ENR, RCC_AHB2ENR_DCMIEN);
                                                goto finish;
                                        }

                                        DCI->TSIZEW = DCI->frame_size / sizeof(u32_t);
                                        DCI->TCOUNT = 1;
                                } else {
                                        /*
                                         * frame is captured by transfers of the same size: the
                                         * biggest number of lines which divides the frame, fits in
                                         * the DMA counter (words) and gives whole words
                                         */
                                        size_t max_lines = (sizeof(u32_t) * DMA_MAX_TRANSFER) / LINE_SIZE;

                                        DCI->TSIZEW = 0;
                                        DCI->TCOUNT = 0;

                                        for (size_t i = min(max_lines, cast(size_t, FRAME_HEIGHT)); i > 0; i--) {
                                                if (((FRAME_HEIGHT % i) == 0) &&
                                                        (((LINE_SIZE * i) % sizeof(u32_t)) == 0)) {
                                                        DCI->TSIZEW = (LINE_SIZE * i) / sizeof(u32_t);
                                                        DCI->TCOUNT = FRAME_HEIGHT / i;
                                                        break;
                                                }
                                        }

                                        if (DCI->TCOUNT == 0) {
                                                printk("%s: frame %ux%u (%u B/px) cannot be divided into DMA transfers",
                                                        GET_MODULE_NAME(), FRAME_WIDTH, FRAME_HEIGHT,
                                                        __DCI_BYTES_PER_PIXEL__);
                                                err = EINVAL;
                                        }

                                        if (__DCI_CROP__ and
                                                (((__DCI_CROP_WIDTH__ * __DCI_BYTES_PER_PIXEL__) % sizeof(u32_t)) !=
                                                        0)) {
                                                printk("%s: crop line is not word aligned (%u bytes)",
                                                        GET_MODULE_NAME(),
                                                        __DCI_CROP_WIDTH__ * __DCI_BYTES_PER_PIXEL__);
                                                err = EINVAL;
                                        }

                                        if (err) {
                                                CLEAR_BIT(DCMI->CR, DCMI_CR_ENABLE);
                                                CLEAR_BIT(RCC->AHB2ENR, RCC_AHB2ENR_DCMIEN);
                                                goto finish;
                                        }
                                }

                                printk("%s: transfer size: %d bytes", GET_MODULE_NAME(), DCI->TSIZEW * 4);
                                printk("%s: number of transfers: %d", GET_MODULE_NAME(), DCI->TCOUNT);
                        }

                finish:
                        if (err) {
                                if (DCI->event) {
                                        sys_semaphore_destroy(DCI->event);
                                }

                                if (DCI->frame) {
                                        sys_free(cast(void **, &DCI->frame));
                                }

                                sys_free(device_handle);
                                DCI = NULL;
                        }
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
API_MOD_RELEASE(DCI, void *device_handle)
{
        DCI_t *hdl = device_handle;

        int err = drv_lock(&hdl->lock);
        if (!err) {
                if (__DCI_JPEG__) {
                        NVIC_DisableIRQ(DCMI_IRQn);
                }

                SET_BIT(RCC->AHB2RSTR, RCC_AHB2RSTR_DCMIRST);
                CLEAR_BIT(RCC->AHB2RSTR, RCC_AHB2RSTR_DCMIRST);
                CLEAR_BIT(RCC->AHB2ENR, RCC_AHB2ENR_DCMIEN);

                sys_semaphore_destroy(hdl->event);

                if (hdl->frame) {
                        sys_free(cast(void **, &hdl->frame));
                }

                DCI = NULL;

                sys_free(&device_handle);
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
API_MOD_OPEN(DCI, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        DCI_t *hdl = device_handle;

        return drv_lock(&hdl->lock);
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
API_MOD_CLOSE(DCI, void *device_handle, bool force)
{
        DCI_t *hdl = device_handle;

        return drv_unlock(&hdl->lock, force);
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
API_MOD_WRITE(DCI, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG6(device_handle, src, count, fpos, wrcnt, mode);

        return EPERM;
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
API_MOD_READ(DCI, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        DCI_t *hdl = device_handle;

        size_t frame_size = FRAME_SIZE;

        if (*fpos != 0) {
                printk("DCI: file seek not 0");
                return ESPIPE;
        }

        if (not __DCI_JPEG__) {
                /* raw frame is captured directly to the buffer of the application */
                if (count != frame_size) {
                        printk("DCI: invalid frame size: %u vs %u", count, frame_size);
                        return ENOTSUP;
                }

                if (not drv_mem_is_dma_capable(dst)) {
                        printk("DCI: destination address not DMA capable");
                        return EFAULT;
                }
        }

        u32_t dmad = reserve_DMA();
        if (dmad == 0) {
                return EBUSY;
        }

        /* no dirty cache line can be written to the buffer during the transfer */
        void *dma_buf = __DCI_JPEG__ ? hdl->frame : dst;
        if (drv_mem_is_cacheable(dma_buf)) {
                sys_dcache_flush(NULL, 0);
        }

        _DMA_DDI_config_t config = {0};
        config.user_ctx = DCI;
        config.cb_finish = DMA_callback;
        config.cb_half = NULL;
        config.cb_next = NULL;
        config.data_number = hdl->TSIZEW;
        config.peripheral_address = cast(u32_t, &DCMI->DR);
        config.memory_address[0] = __DCI_JPEG__ ? cast(u32_t, hdl->frame) : cast(u32_t, dst);
        config.memory_address[1] = __DCI_JPEG__ ? cast(u32_t, hdl->frame)
                                                : (cast(u32_t, dst) + (hdl->TSIZEW * sizeof(u32_t)));
        config.IRQ_priority = __DCI_IRQ_PRIORITY__;
        config.channel = DMA_CHANNEL;
        config.release = false;
        config.mode = _DMA_DDI_MODE_FIFO;
        config.fifo_threshold = _DMA_DDI_FIFO_THRESHOLD_1_2;
        config.memory_burst = _DMA_DDI_MEMORY_BURST_SINGLE_TRANSFER;
        config.peripheral_burst = _DMA_DDI_PERIPHERAL_BURST_SINGLE_TRANSFER;
        config.double_buffer_mode = __DCI_JPEG__ ? _DMA_DDI_DOUBLE_BUFFER_MODE_DISABLED
                                                 : _DMA_DDI_DOUBLE_BUFFER_MODE_ENABLED;
        config.priority_level = _DMA_DDI_PRIORITY_LEVEL_HIGH;
        config.peripheral_increment_offset = _DMA_DDI_PERIPHERAL_INCREMENT_OFFSET_ACCORDING_TO_PERIPHERAL_SIZE;
        /*
         * words are written to the memory (4x less memory accesses: important when the buffer
         * is in the external SDRAM), byte writes only for not word aligned buffer of the
         * application (raw frame); the buffer of the JPEG frame is word aligned
         */
        config.memory_data_size = (__DCI_JPEG__ or ((cast(u32_t, dst) % sizeof(u32_t)) == 0))
                ? _DMA_DDI_MEMORY_DATA_SIZE_WORD
                : _DMA_DDI_MEMORY_DATA_SIZE_BYTE;
        config.peripheral_data_size = _DMA_DDI_PERIPHERAL_DATA_SIZE_WORD;
        config.memory_address_increment = _DMA_DDI_MEMORY_ADDRESS_POINTER_INCREMENTED;
        config.peripheral_address_increment = _DMA_DDI_PERIPHERAL_ADDRESS_POINTER_IS_FIXED;
        /*
         * raw frame: double buffer mode works as circular mode (the DMA driver stops a stream
         * without CIRC bit after the first transfer complete interrupt); JPEG: single transfer
         * to the buffer of the driver, finished by the frame interrupt or by the end of buffer
         */
        config.circular_mode = __DCI_JPEG__ ? _DMA_DDI_CIRCULAR_MODE_DISABLED : _DMA_DDI_CIRCULAR_MODE_ENABLED;
        config.transfer_direction = _DMA_DDI_TRANSFER_DIRECTION_PERIPHERAL_TO_MEMORY;
        config.flow_controller = _DMA_DDI_FLOW_CONTROLLER_DMA;

        hdl->tleft = hdl->TCOUNT - 1;
        hdl->dma_error = false;

        /* signal of the previous capture (e.g. frame interrupt after DMA end of buffer) */
        sys_semaphore_wait(hdl->event, 0);

        /* status of the previous capture (overrun, synchronization error, frame) */
        DCMI->ICR = DCMI_ICR_FRAME_ISC | DCMI_ICR_OVR_ISC | DCMI_ICR_ERR_ISC | DCMI_ICR_VSYNC_ISC | DCMI_ICR_LINE_ISC;

        int err = _DMA_DDI_transfer(dmad, &config);
        if (!err) {

                if (__DCI_JPEG__) {
                        /* the frame interrupt finishes the transfer of the JPEG stream */
                        NVIC_ClearPendingIRQ(DCMI_IRQn);
                        SET_BIT(DCMI->IER, DCMI_IER_FRAME_IE);
                }

                SET_BIT(DCMI->CR, DCMI_CR_CAPTURE);

                err = sys_semaphore_wait(hdl->event, DMA_TIMEOUT);

                /* JPEG: data of the frame which are still in the FIFOs are moved to the buffer */
                size_t received = 0;
                if (__DCI_JPEG__) {
                        int serr = stop_jpeg_transfer(hdl, dmad, &received);
                        if (!err) {
                                err = serr;
                        }
                }

                _DMA_DDI_release(dmad);

                /*
                 * data written by the DMA are read from the memory (the DMA driver does it only
                 * in the interrupt, which is not used at the end of the JPEG frame)
                 */
                if (drv_mem_is_cacheable(dma_buf)) {
                        sys_dcache_flush(NULL, 0);
                }

                CLEAR_BIT(DCMI->IER, DCMI_IER_FRAME_IE);
                u32_t RIS = DCMI->RISR;
                CLEAR_BIT(DCMI->CR, DCMI_CR_CAPTURE | DCMI_CR_ENABLE);
                SET_BIT(DCMI->CR, DCMI_CR_ENABLE);

                if (!err and hdl->dma_error) {
                        err = EIO;
                }

                if (!err and (RIS & DCMI_RIS_OVR_RIS)) {
                        /* data of the camera lost: DMA does not keep up (bus load, e.g. SDRAM) */
                        printk("%s: overrun of the DCMI FIFO (data lost)", GET_MODULE_NAME());
                        err = EIO;
                }

                if (!err and (RIS & DCMI_RIS_ERR_RIS)) {
                        printk("%s: synchronization error", GET_MODULE_NAME());
                        err = EIO;
                }

                if (err) {
                        printk("%s: transfer error %d", GET_MODULE_NAME(), err);

                } else if (__DCI_JPEG__) {
                        const u32_t *frame = cast(const u32_t *, hdl->frame);

                        /*
                         * length of the stream is known from the DMA counter; zero words
                         * at the end (zero padding of the DCMI or of the camera) are skipped,
                         * the stream must end with the EOI marker (FFh D9h) in the last data
                         * word or at the end of the previous word (marker split between
                         * words), bytes after the marker are not returned
                         */
                        const u8_t *bytes = hdl->frame;
                        size_t words = received / sizeof(u32_t);
                        size_t imgsz = 0;
                        err = EIO;

                        while ((words > 0) and (frame[words - 1] == 0)) {
                                words--;
                        }

                        if (words > 0) {
                                size_t first = (words >= 2) ? ((words - 2) * sizeof(u32_t)) : 0;

                                for (size_t i = (words * sizeof(u32_t)) - 1; i > first; i--) {
                                        if ((bytes[i] == 0xD9) and (bytes[i - 1] == 0xFF)) {
                                                imgsz = i + 1;
                                                err = ESUCC;
                                                break;
                                        }
                                }
                        }

                        if (err) {
                                printk("%s: broken JPEG stream (no EOI, %u bytes received)", GET_MODULE_NAME(),
                                        received);
                        } else {
                                if (count < imgsz) {
                                        printk("%s: JPEG frame truncated: %u of %u bytes", GET_MODULE_NAME(), count,
                                                imgsz);
                                        imgsz = count;
                                }

                                memcpy(dst, hdl->frame, imgsz);
                                *rdcnt = imgsz;
                        }
                } else {
                        if (hdl->tleft > 0) {
                                printk("%s: %d transfers not captured", GET_MODULE_NAME(), hdl->tleft);
                                err = EIO;
                        } else {
                                *rdcnt = frame_size;
                        }
                }
        }

        return err;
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
API_MOD_IOCTL(DCI, void *device_handle, int request, void *arg)
{
        UNUSED_ARG1(device_handle);

        int err = EINVAL;

        switch (request) {
        case IOCTL_DCI__GET_PARAMS:
                if (arg) {
                        /* size of the captured frame (crop window or the whole image) */
                        cast(DCI_params_t *, arg)->x_resolution = FRAME_WIDTH;
                        cast(DCI_params_t *, arg)->y_resolution = FRAME_HEIGHT;
                        cast(DCI_params_t *, arg)->bytes_per_pixel = __DCI_JPEG__ ? 1 : __DCI_BYTES_PER_PIXEL__;
                        cast(DCI_params_t *, arg)->JPEG_mode = __DCI_JPEG__;
                        err = ESUCC;
                }
                break;

        default:
                err = EBADRQC;
                break;
        }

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
API_MOD_FLUSH(DCI, void *device_handle)
{
        UNUSED_ARG1(device_handle);
        return ESUCC;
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
API_MOD_STAT(DCI, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_size = __DCI_JPEG__ ? __DCI_JPEG_TRANSFER_SIZE__ : FRAME_SIZE;

        return ESUCC;
}

//==============================================================================
/**
 * @brief DCMI DMA finished callback.
 */
//==============================================================================
static bool DMA_callback(DMA_Stream_TypeDef *stream, u8_t SR, void *arg)
{
        DCI_t *hdl = arg;

        bool yield = false;

        if (SR & DMA_SR_TCIF) {
                if (hdl->tleft > 0) {
                        if (stream->CR & DMA_SxCR_CT) {
                                stream->M0AR += 2 * (hdl->TSIZEW * sizeof(u32_t));
                        } else {
                                stream->M1AR += 2 * (hdl->TSIZEW * sizeof(u32_t));
                        }

                        hdl->tleft--;
                } else {
                        stream->CR = 0;
                        sys_semaphore_signal_from_ISR(hdl->event, &yield);
                }
        }

        if (SR & DMA_SR_TEIF) {
                stream->CR = 0;
                hdl->dma_error = true;
                sys_semaphore_signal_from_ISR(hdl->event, &yield);
        }

        return yield;
}

//==============================================================================
/**
 * @brief DCMI IRQ.
 */
//==============================================================================
void DCI_IRQ_HANDLER(void)
{
        CLEAR_BIT(DCMI->IER, DCMI_IER_FRAME_IE | DCMI_IER_VSYNC_IE);
        DCMI->ICR = DCMI_ICR_FRAME_ISC | DCMI_ICR_VSYNC_ISC;

        if (DCI) {
                bool yield = false;
                sys_semaphore_signal_from_ISR(DCI->event, &yield);
                sys_thread_yield_from_ISR(yield);
        }
}

//==============================================================================
/**
 * @brief  Allocate the DMA buffer of the JPEG frame (JPEG mode only).
 *
 * @param  hdl          device handle
 * @param  config       configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int allocate_frame_buffer(DCI_t *hdl, const char *config)
{
        char region_name[24];
        const char *region[] = {region_name, NULL};
        const char **preferred = NULL; // any region

        if (config and sys_opt_get_str_copy(config, "mem_region", region_name, sizeof(region_name))) {
                preferred = region;
        }

        /* transfer size is rounded down to the DMA word, the stream is terminated by the EOI marker */
        hdl->frame_size = (__DCI_JPEG_TRANSFER_SIZE__ / sizeof(u32_t)) * sizeof(u32_t);

        if ((hdl->frame_size == 0) or ((hdl->frame_size / sizeof(u32_t)) > DMA_MAX_TRANSFER)) {
                printk("%s: invalid JPEG transfer size: %u bytes", GET_MODULE_NAME(), hdl->frame_size);
                return EINVAL;
        }

        int err = sys_zalloc2(hdl->frame_size, JPEG_BUF_ALIGN, preferred, _MM_FLAG__DMA, _MM_FLAG__DMA,
                cast(void **, &hdl->frame));
        if (err) {
                printk("%s: unable to allocate %u bytes of the JPEG buffer", GET_MODULE_NAME(), hdl->frame_size);
        } else {
                printk("%s: JPEG buffer: %u bytes @ %p", GET_MODULE_NAME(), hdl->frame_size, hdl->frame);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Stop the DMA transfer of the JPEG frame (thread context, after the
 *         frame interrupt). The last words of the frame can still be in the
 *         FIFO of the DCMI and in the FIFO of the DMA stream: the DCMI FIFO is
 *         emptied by the DMA requests and the DMA FIFO is flushed to the memory
 *         when the stream is disabled (peripheral-to-memory mode, RM0090). The
 *         number of received words is known from the DMA counter (NDTR keeps
 *         the number of not transferred words after the flush).
 *
 * @param  hdl          device handle
 * @param  dmad         DMA descriptor
 * @param  received     number of received bytes (in the JPEG buffer)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int stop_jpeg_transfer(DCI_t *hdl, u32_t dmad, size_t *received)
{
        *received = 0;

        /* words of the frame in the FIFO of the DCMI are taken by DMA requests */
        for (u32_t i = 0; (i < STOP_POLL_LOOPS) and (DCMI->SR & DCMI_SR_FNE); i++) {
                __DSB();
        }

        DMA_Stream_TypeDef *stream = NULL;
        int err = _DMA_DDI_get_stream(dmad, &stream);
        if (err) {
                return err;
        }

        if (stream->CR & DMA_SxCR_EN) {
                /*
                 * interrupts of the stream are disabled first: the transfer complete flag set
                 * at the end of the flush is not the end of the transfer of the driver
                 */
                CLEAR_BIT(stream->CR, DMA_SxCR_TCIE | DMA_SxCR_TEIE | DMA_SxCR_HTIE | DMA_SxCR_DMEIE);
                CLEAR_BIT(stream->CR, DMA_SxCR_EN);

                for (u32_t i = 0; (i < STOP_POLL_LOOPS) and (stream->CR & DMA_SxCR_EN); i++) {
                        __DSB();
                }

                if (stream->CR & DMA_SxCR_EN) {
                        printk("%s: DMA stream not stopped", GET_MODULE_NAME());
                        return EIO;
                }

        } else if (stream->NDTR == 0) {
                /* stream stopped by the end of the buffer: JPEG frame does not fit */
                printk("%s: JPEG frame bigger than the buffer (%u bytes)", GET_MODULE_NAME(), hdl->frame_size);
                return EFBIG;
        }

        *received = (hdl->TSIZEW - min(cast(u32_t, hdl->TSIZEW), stream->NDTR)) * sizeof(u32_t);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Reserve the DMA stream: any stream of DMA1 and DMA2 (H7), stream 1 or 7
 *         of DMA2 (F4, F7).
 *
 * @return DMA descriptor or 0 when streams are used by other drivers.
 */
//==============================================================================
static u32_t reserve_DMA(void)
{
#if defined(ARCH_stm32h7)
        return _DMA_DDI_reserve(_DMA_DDI_DMA1 | _DMA_DDI_DMA2);
#else
        u32_t dmad = _DMA_DDI_reserve(_DMA_DDI_DMA2, DMA_STREAM_PRI);
        if (dmad == 0) {
                dmad = _DMA_DDI_reserve(_DMA_DDI_DMA2, DMA_STREAM_AUX);
        }

        return dmad;
#endif
}

/*==============================================================================
  End of file
==============================================================================*/
