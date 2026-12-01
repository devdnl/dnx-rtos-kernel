/*==============================================================================
File    sdmmc_lld.c

Author  Daniel Zorychta

Brief   SD/MMC Card Driver: low level driver of STM32F4/F7/H7 (ST HAL).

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
        file: doc/license.txt.

==============================================================================*/

#pragma GCC optimize("O3")

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "../sdmmc.h"

#if defined(ARCH_stm32f4)
#include "stm32f4/dma_ddi.h"
#include "../stm32f4/stm32f4xx_hal_mmc.h"
#include "../stm32f4/stm32f4xx_hal_sd.h"
#elif defined(ARCH_stm32f7)
#include "stm32f7/dma_ddi.h"
#include "../stm32f7/stm32f7xx_hal_mmc.h"
#include "../stm32f7/stm32f7xx_hal_sd.h"
#elif defined(ARCH_stm32h7)
#include "../stm32h7/stm32h7xx_hal_mmc.h"
#include "../stm32h7/stm32h7xx_hal_sd.h"
#endif

/*==============================================================================
  Local macros
==============================================================================*/
#define _SDMMC_MODE_POLLING 0
#define _SDMMC_MODE_IRQ     1
#define _SDMMC_MODE_DMA     2
#define _SDMMC_TYPE_SD      (1 << 0)
#define _SDMMC_TYPE_MMC     (1 << 1)
#define _SDMMC_TYPE_BOTH    (_SDMMC_TYPE_SD | _SDMMC_TYPE_MMC)

#define SD_ENABLED ((__SDMMC_CFG_SDMMC1_TYPE__ & _SDMMC_TYPE_SD) || (__SDMMC_CFG_SDMMC2_TYPE__ & _SDMMC_TYPE_SD))

#define MMC_ENABLED ((__SDMMC_CFG_SDMMC1_TYPE__ & _SDMMC_TYPE_MMC) || (__SDMMC_CFG_SDMMC2_TYPE__ & _SDMMC_TYPE_MMC))

/*
 * Differences of families:
 *   EXTERNAL_DMA       DMA controller (F4, F7), H7: internal DMA of SDMMC
 *   SD_CLOCK_BYPASS    ClockBypass field in SD initialization
 *   SPEED_MODES        HAL_SD/MMC_ConfigSpeedBusOperation()
 *   RD_BUF_ALIGN       alignment of read buffer (D-cache invalidation)
 */
#if defined(ARCH_stm32f4)
#define EXTERNAL_DMA       1
#define SD_CLOCK_BYPASS    1
#define SPEED_MODES        0
#define RD_BUF_ALIGN       _HEAP_ALIGN_
#define SDMMC1_INSTANCE    SDIO
#define SDMMC1_IRQ_HANDLER SDIO_IRQHandler
typedef SDIO_TypeDef sdmmc_regs_t;
#define CLOCK_EDGE_RISING    SDIO_CLOCK_EDGE_RISING
#define CLOCK_EDGE_FALLING   SDIO_CLOCK_EDGE_FALLING
#define BUS_WIDE_1B          SDIO_BUS_WIDE_1B
#define BUS_WIDE_4B          SDIO_BUS_WIDE_4B
#define BUS_WIDE_8B          SDIO_BUS_WIDE_8B
#define CLOCK_POWER_SAVE_DIS SDIO_CLOCK_POWER_SAVE_DISABLE
#define CLOCK_POWER_SAVE_EN  SDIO_CLOCK_POWER_SAVE_ENABLE
#define HW_FLOW_CTRL_DIS     SDIO_HARDWARE_FLOW_CONTROL_DISABLE
#define HW_FLOW_CTRL_EN      SDIO_HARDWARE_FLOW_CONTROL_ENABLE
#define CLOCK_BYPASS_DIS     SDIO_CLOCK_BYPASS_DISABLE
#else
#if defined(ARCH_stm32f7)
#define EXTERNAL_DMA    1
#define SD_CLOCK_BYPASS 1
#define SPEED_MODES     0
#else
#define EXTERNAL_DMA    0
#define SD_CLOCK_BYPASS 0
#define SPEED_MODES     1
#endif
#define RD_BUF_ALIGN         _CPUCTL_CACHE_ALIGN
#define SDMMC1_INSTANCE      SDMMC1
#define SDMMC1_IRQ_HANDLER   SDMMC1_IRQHandler
typedef SDMMC_TypeDef sdmmc_regs_t;
#define CLOCK_EDGE_RISING    SDMMC_CLOCK_EDGE_RISING
#define CLOCK_EDGE_FALLING   SDMMC_CLOCK_EDGE_FALLING
#define BUS_WIDE_1B          SDMMC_BUS_WIDE_1B
#define BUS_WIDE_4B          SDMMC_BUS_WIDE_4B
#define BUS_WIDE_8B          SDMMC_BUS_WIDE_8B
#define CLOCK_POWER_SAVE_DIS SDMMC_CLOCK_POWER_SAVE_DISABLE
#define CLOCK_POWER_SAVE_EN  SDMMC_CLOCK_POWER_SAVE_ENABLE
#define HW_FLOW_CTRL_DIS     SDMMC_HARDWARE_FLOW_CONTROL_DISABLE
#define HW_FLOW_CTRL_EN      SDMMC_HARDWARE_FLOW_CONTROL_ENABLE
#define CLOCK_BYPASS_DIS     SDMMC_CLOCK_BYPASS_DISABLE
#endif

/*==============================================================================
  Local object types
==============================================================================*/
enum {
#if defined(SDMMC1_INSTANCE)
        SDMMC_1,
#endif
#if defined(SDMMC2)
        SDMMC_2,
#endif
        SDMMC_COUNT
};

/** data of low level driver */
typedef struct {
        SDMMC_t *hdl;
        u32_t mode;
        ksem_t *sem_xfer_complete;
        bool irq_yield;
#if EXTERNAL_DMA
        DMA_HandleTypeDef *dmah;
#endif

        union {
#if SD_ENABLED
                SD_HandleTypeDef sd;
#endif
#if MMC_ENABLED
                MMC_HandleTypeDef mmc;
#endif
        } handle;
} lld_t;

typedef struct {
        sdmmc_regs_t *instance;
        __IO u32_t *RCC_ENR;
        u32_t RCC_ENR_SDMMCEN;
        IRQn_Type IRQn;
        u32_t IRQ_priority;
        u32_t mode;
#if EXTERNAL_DMA
        u8_t DMA_channel;
        u8_t DMA_major;
        u8_t DMA_stream_pri;
        u8_t DMA_stream_alt;
#endif
} sdmmc_info_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int card_check_sdmmc_error(lld_t *lld);
static int card_write_blocks(lld_t *lld, const u8_t *src, u32_t block_address, u32_t blocks);
static int card_write_blocks_IT(lld_t *lld, const u8_t *src, u32_t block_address, u32_t blocks);
static int card_write_blocks_DMA(lld_t *lld, const u8_t *src, u32_t block_address, u32_t blocks);
static int card_read_blocks(lld_t *lld, u8_t *dst, u32_t block_address, u32_t blocks);
static int card_read_blocks_IT(lld_t *lld, u8_t *dst, u32_t block_address, u32_t blocks);
static int card_read_blocks_DMA(lld_t *lld, u8_t *dst, u32_t block_address, u32_t blocks);
#if EXTERNAL_DMA
static void attach_DMA_channel(lld_t *lld);
#endif

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(SDMMC);

/*
 * For IRQ purpose only.
 */
static lld_t *sdmmc[SDMMC_COUNT];

/*
 * SDMMCx configuration.
 */
static const sdmmc_info_t SDMMC[] = {
#if defined(SDMMC1_INSTANCE)
        {
                .instance = SDMMC1_INSTANCE,
#if defined(ARCH_stm32f4)
                .RCC_ENR = &RCC->APB2ENR,
                .RCC_ENR_SDMMCEN = RCC_APB2ENR_SDIOEN,
                .IRQn = SDIO_IRQn,
#elif defined(ARCH_stm32f7)
                .RCC_ENR = &RCC->APB2ENR,
                .RCC_ENR_SDMMCEN = RCC_APB2ENR_SDMMC1EN,
                .IRQn = SDMMC1_IRQn,
#elif defined(ARCH_stm32h7)
                .RCC_ENR = &RCC->AHB3ENR,
                .RCC_ENR_SDMMCEN = RCC_AHB3ENR_SDMMC1EN,
                .IRQn = SDMMC1_IRQn,
#endif
                .IRQ_priority = __SDMMC_CFG_SDMMC1_IRQ_PRIORITY__,
                .mode = __SDMMC_CFG_SDMMC1_MODE__,
#if EXTERNAL_DMA
                .DMA_channel = 4,
                .DMA_major = 1,
                .DMA_stream_pri = 3,
                .DMA_stream_alt = 6,
#endif
        },
#endif
#if defined(SDMMC2)
        {
                .instance = SDMMC2,
#if defined(ARCH_stm32f7)
                .RCC_ENR = &RCC->APB2ENR,
                .RCC_ENR_SDMMCEN = RCC_APB2ENR_SDMMC2EN,
#elif defined(ARCH_stm32h7)
                .RCC_ENR = &RCC->AHB2ENR,
                .RCC_ENR_SDMMCEN = RCC_AHB2ENR_SDMMC2EN,
#endif
                .IRQn = SDMMC2_IRQn,
                .IRQ_priority = __SDMMC_CFG_SDMMC2_IRQ_PRIORITY__,
                .mode = __SDMMC_CFG_SDMMC2_MODE__,
#if EXTERNAL_DMA
                .DMA_channel = 11,
                .DMA_major = 1,
                .DMA_stream_pri = 0,
                .DMA_stream_alt = 5,
#endif
        }
#endif
};

#if defined(ARCH_stm32h7)
/*
 * SDMMC1 supported memories
 */
static const char *SDMMC1_RAM[] = {__CPU_AXISRAM_NAME__, __CPU_INIT_STACK_RAM_NAME__, "SDRAM", "SRAM", "PSRAM", "NOR",
        NULL};
#endif

static const u32_t CLOCK_EDGE[] = {
        [SDMMC_CLOCK_EDGE__RISING] = CLOCK_EDGE_RISING,
        [SDMMC_CLOCK_EDGE__FALLING] = CLOCK_EDGE_FALLING,
};

static const u32_t BUS_WIDE[] = {
        [SDMMC_BUS_WIDE__1BIT] = BUS_WIDE_1B,
        [SDMMC_BUS_WIDE__4BIT] = BUS_WIDE_4B,
        [SDMMC_BUS_WIDE__8BIT] = BUS_WIDE_8B,
};

static const u32_t BUS_WIDE_BITS[] = {
        [SDMMC_BUS_WIDE__1BIT] = 1,
        [SDMMC_BUS_WIDE__4BIT] = 4,
        [SDMMC_BUS_WIDE__8BIT] = 8,
};

static const u32_t CLOCK_POWER_SAVE[] = {
        [false] = CLOCK_POWER_SAVE_DIS,
        [true] = CLOCK_POWER_SAVE_EN,
};

static const u32_t HARDWARE_FLOW_CONTROL[] = {
        [false] = HW_FLOW_CTRL_DIS,
        [true] = HW_FLOW_CTRL_EN,
};

#if SPEED_MODES
static const u32_t SPEED_MODE[] = {
        [SDMMC_SPEED_MODE__DEFAULT] = SDMMC_SPEED_MODE_DEFAULT,
        [SDMMC_SPEED_MODE__AUTO] = SDMMC_SPEED_MODE_AUTO,
        [SDMMC_SPEED_MODE__HIGH] = SDMMC_SPEED_MODE_HIGH,
        [SDMMC_SPEED_MODE__MMC_DDR] = SDMMC_SPEED_MODE_DDR,
        [SDMMC_SPEED_MODE__SD_ULTRA] = SDMMC_SPEED_MODE_ULTRA,
};

static const char *const SPEED_MODE_NAME[] = {
        [SDMMC_SPEED_MODE__DEFAULT] = "default",
        [SDMMC_SPEED_MODE__AUTO] = "auto",
        [SDMMC_SPEED_MODE__HIGH] = "high",
        [SDMMC_SPEED_MODE__MMC_DDR] = "DDR",
        [SDMMC_SPEED_MODE__SD_ULTRA] = "ultra",
};
#endif

static const char *const MODE_NAME[] = {
        [_SDMMC_MODE_POLLING] = "polling",
        [_SDMMC_MODE_IRQ] = "IRQ",
        [_SDMMC_MODE_DMA] = "DMA",
};

/*==============================================================================
  Exported object
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Initialize controller of instance.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__init(SDMMC_t *hdl)
{
        if (hdl->major >= SDMMC_COUNT) {
                return ENODEV;
        }

        lld_t *lld;
        int err = sys_zalloc(sizeof(*lld), cast(void **, &lld));
        if (!err) {
                lld->hdl = hdl;

                err = sys_semaphore_create(1, 0, &lld->sem_xfer_complete);
                if (!err) {
                        hdl->lld = lld;
                        sdmmc[hdl->major] = lld;
                } else {
                        sys_free(cast(void **, &lld));
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Set keys of configuration string specific for low level driver (none).
 *
 * @param  hdl          device handle
 * @param  str          configuration string
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__configure_str(SDMMC_t *hdl, const char *str)
{
        UNUSED_ARG2(hdl, str);
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Release controller of instance.
 *
 * @param  hdl          device handle
 */
//==============================================================================
void _SDMMC_LLD__release(SDMMC_t *hdl)
{
        lld_t *lld = hdl->lld;

        _SDMMC_LLD__card_deinit(hdl);

        sdmmc[hdl->major] = NULL;

#if EXTERNAL_DMA
        if (lld->dmah) {
                _DMA_DDI_release(lld->dmah->dmad);
                sys_free(cast(void **, &lld->dmah));
        }
#endif

        sys_semaphore_destroy(lld->sem_xfer_complete);
        sys_free(cast(void **, &lld));
        hdl->lld = NULL;
}

//==============================================================================
/**
 * @brief  Card deinitialization (interface of current device type).
 *
 * @param  hdl          device handle
 */
//==============================================================================
void _SDMMC_LLD__card_deinit(SDMMC_t *hdl)
{
        lld_t *lld = hdl->lld;

        if (hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                HAL_SD_DeInit(&lld->handle.sd);
#endif
        } else if (hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                HAL_MMC_DeInit(&lld->handle.mmc);
#endif
        }

        /* handle of other device type uses the same memory */
        memset(&lld->handle, 0, sizeof(lld->handle));
}

//==============================================================================
/**
 * @brief  Card initialization.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__card_init(SDMMC_t *hdl)
{
        lld_t *lld = hdl->lld;
        int err = EFAULT;

        lld->mode = SDMMC[hdl->major].mode;

#if EXTERNAL_DMA
        if (lld->mode == _SDMMC_MODE_DMA) {
                attach_DMA_channel(lld);
        }
#endif

        if (hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                SD_HandleTypeDef *hsd = &lld->handle.sd;

                hsd->CtxPtr = lld;
#if EXTERNAL_DMA
                hsd->hdma = lld->dmah;
#endif
                hsd->Instance = SDMMC[hdl->major].instance;
                hsd->Init.ClockEdge = CLOCK_EDGE[hdl->config.clock_edge];
                hsd->Init.ClockPowerSave = CLOCK_POWER_SAVE[hdl->config.clock_power_save];
#if SD_CLOCK_BYPASS
                hsd->Init.ClockBypass = CLOCK_BYPASS_DIS;
#endif
                hsd->Init.BusWide = BUS_WIDE_1B;
                hsd->Init.HardwareFlowControl = HARDWARE_FLOW_CONTROL[hdl->config.hardware_flow_ctrl];
                hsd->Init.ClockDiv = hdl->config.clock_div;

#if defined(ARCH_stm32f4)
                if (hdl->config.hardware_flow_ctrl) {
                        dev_dbg(hdl, "warning: hardware flow control enabled, hw bug may appear!");
                }
#endif

                for (int i = 0; i < 3; i++) {
                        HAL_SD_DeInit(hsd);

                        err = HAL_SD_Init(hsd);
                        if (!err) {
                                dev_dbg(hdl, "using SD in %s mode", MODE_NAME[lld->mode]);

                                if (HAL_SD_ConfigWideBusOperation(hsd, BUS_WIDE[hdl->config.bus_wide]) == HAL_OK) {
                                        dev_dbg(hdl, "switched to %u-bit bus", BUS_WIDE_BITS[hdl->config.bus_wide]);
                                } else {
                                        dev_dbg(hdl, "%u-bit bus not supported", BUS_WIDE_BITS[hdl->config.bus_wide]);
                                }

#if SPEED_MODES
                                if (hdl->config.speed_mode != SDMMC_SPEED_MODE__DEFAULT) {
                                        const char *speed_mode = SPEED_MODE_NAME[hdl->config.speed_mode];

                                        err = HAL_SD_ConfigSpeedBusOperation(hsd, SPEED_MODE[hdl->config.speed_mode]);
                                        if (not err) {
                                                dev_dbg(hdl, "switched to %s speed mode", speed_mode);
                                        } else {
                                                dev_dbg(hdl, "%s speed mode error: %d", speed_mode, err);
                                                HAL_SD_ConfigSpeedBusOperation(hsd, SDMMC_SPEED_MODE_DEFAULT);
                                        }
                                }
#endif

                                HAL_SD_CardInfoTypeDef info;
                                err = HAL_SD_GetCardInfo(hsd, &info);
                                if (!err) {
                                        dev_dbg(hdl, "found SD%s card", info.CardType == CARD_SDSC ? "SC" : "HC/XC");
                                        dev_dbg(hdl, "%d %u-byte logical blocks", info.BlockNbr, info.BlockSize);

                                        hdl->card_size = cast(u64_t, info.BlockSize) * cast(u64_t, info.BlockNbr);
                                }
                        }

                        if (err) {
                                card_check_sdmmc_error(lld);
                                HAL_SD_DeInit(hsd);
                        } else {
                                break;
                        }
                }
#else
                dev_dbg(hdl, "SD support not enabled!");
                err = ENOTSUP;
#endif
        } else if (hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                MMC_HandleTypeDef *hmmc = &lld->handle.mmc;

                hmmc->CtxPtr = lld;
#if EXTERNAL_DMA
                hmmc->hdma = lld->dmah;
#endif
                hmmc->Instance = SDMMC[hdl->major].instance;
                hmmc->Init.ClockEdge = CLOCK_EDGE[hdl->config.clock_edge];
                hmmc->Init.ClockPowerSave = CLOCK_POWER_SAVE[hdl->config.clock_power_save];
                hmmc->Init.BusWide = BUS_WIDE_1B;
                hmmc->Init.HardwareFlowControl = HARDWARE_FLOW_CONTROL[hdl->config.hardware_flow_ctrl];
                hmmc->Init.ClockDiv = hdl->config.clock_div;

#if defined(ARCH_stm32f4)
                if (hdl->config.hardware_flow_ctrl) {
                        dev_dbg(hdl, "warning: hardware flow control enabled, hw bug may appear!");
                }
#endif

                for (int i = 0; i < 3; i++) {
                        HAL_MMC_DeInit(hmmc);

                        err = HAL_MMC_Init(hmmc);
                        if (!err) {
                                dev_dbg(hdl, "using MMC in %s mode", MODE_NAME[lld->mode]);

                                if (HAL_MMC_ConfigWideBusOperation(hmmc, BUS_WIDE[hdl->config.bus_wide]) == HAL_OK) {
                                        dev_dbg(hdl, "switched to %u-bit bus", BUS_WIDE_BITS[hdl->config.bus_wide]);
                                } else {
                                        dev_dbg(hdl, "%u-bit bus not supported", BUS_WIDE_BITS[hdl->config.bus_wide]);
                                }

#if SPEED_MODES
                                if (hdl->config.speed_mode != SDMMC_SPEED_MODE__DEFAULT) {
                                        const char *speed_mode = SPEED_MODE_NAME[hdl->config.speed_mode];

                                        err = HAL_MMC_ConfigSpeedBusOperation(hmmc, SPEED_MODE[hdl->config.speed_mode]);
                                        if (not err) {
                                                dev_dbg(hdl, "switched to %s speed mode", speed_mode);
                                        } else {
                                                dev_dbg(hdl, "%s speed mode error: %d", speed_mode, err);
                                                HAL_MMC_ConfigSpeedBusOperation(hmmc, SDMMC_SPEED_MODE_DEFAULT);
                                        }
                                }
#endif

                                HAL_MMC_CardInfoTypeDef info;
                                err = HAL_MMC_GetCardInfo(hmmc, &info);
                                if (!err) {
                                        dev_dbg(hdl, "found %s capacity MMC card",
                                                info.CardType == MMC_LOW_CAPACITY_CARD ? "low" : "high");
                                        dev_dbg(hdl, "%d %u-byte logical blocks", info.BlockNbr, info.BlockSize);

                                        hdl->card_size = cast(u64_t, info.BlockSize) * cast(u64_t, info.BlockNbr);
                                }
                        }

                        if (err) {
                                card_check_sdmmc_error(lld);
                                HAL_MMC_DeInit(hmmc);
                        } else {
                                break;
                        }
                }
#else
                dev_dbg(hdl, "MMC support not enabled!");
                err = ENOTSUP;
#endif
        } else {
                dev_dbg(hdl, "unknown device type: %d!", hdl->config.device_type);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Wait for card to be ready.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__wait_ready(SDMMC_t *hdl)
{
        lld_t *lld = hdl->lld;

        /* programming of a block can take up to 250 ms (SD specification), garbage collection of the card more */
        clock_t timeout = sys_get_uptime_ms() + hdl->config.card_timeout;

        while (sys_get_uptime_ms() < timeout) {

                u32_t state = 0;
                u32_t expected_state = 0;

                if (hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                        state = HAL_SD_GetCardState(&lld->handle.sd);
                        expected_state = HAL_SD_CARD_TRANSFER;
#endif
                } else if (hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                        state = HAL_MMC_GetCardState(&lld->handle.mmc);
                        expected_state = HAL_MMC_CARD_TRANSFER;
#endif
                }

                if (state == expected_state) {
                        return 0;
                } else {
                        sys_sleep_ms(1);
                }
        }

        return ETIME;
}

//==============================================================================
/**
 * @brief  Read blocks.
 *
 * @param  hdl                  device handle
 * @param  dst                  destination buffer
 * @param  block                block address
 * @param  blocks               number of blocks
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__read(SDMMC_t *hdl, u8_t *dst, u32_t block, u32_t blocks)
{
        lld_t *lld = hdl->lld;

        switch (lld->mode) {
        case _SDMMC_MODE_POLLING:
                return card_read_blocks(lld, dst, block, blocks);
        case _SDMMC_MODE_IRQ:
                return card_read_blocks_IT(lld, dst, block, blocks);
        case _SDMMC_MODE_DMA:
                return card_read_blocks_DMA(lld, dst, block, blocks);
        default:
                dev_dbg(hdl, "unknown card mode!");
                return EFAULT;
        }
}

//==============================================================================
/**
 * @brief  Write blocks.
 *
 * @param  hdl                  device handle
 * @param  src                  source buffer
 * @param  block                block address
 * @param  blocks               number of blocks
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__write(SDMMC_t *hdl, const u8_t *src, u32_t block, u32_t blocks)
{
        lld_t *lld = hdl->lld;

        switch (lld->mode) {
        case _SDMMC_MODE_POLLING:
                return card_write_blocks(lld, src, block, blocks);
        case _SDMMC_MODE_IRQ:
                return card_write_blocks_IT(lld, src, block, blocks);
        case _SDMMC_MODE_DMA:
                return card_write_blocks_DMA(lld, src, block, blocks);
        default:
                dev_dbg(hdl, "unknown card mode!");
                return EFAULT;
        }
}

//==============================================================================
/**
 * @brief  Data buffer requirements of DMA transfers.
 *
 * @param  hdl                  device handle
 * @param  stat                 device status
 */
//==============================================================================
void _SDMMC_LLD__stat(SDMMC_t *hdl, struct vfs_dev_stat *stat)
{
        lld_t *lld = hdl->lld;

        if (lld->mode == _SDMMC_MODE_DMA) {
                /* read: D-cache invalidation must not affect data around the buffer */
                stat->st_rdbufalign = RD_BUF_ALIGN;
                stat->st_wrbufalign = _HEAP_ALIGN_;
                stat->st_bufdma = true;

#if defined(ARCH_stm32h7)
                /* SDMMC1 IDMA can access only selected memories */
                if (hdl->major == 0) {
                        stat->st_bufregions = SDMMC1_RAM;
                }
#endif
        }
}

#if EXTERNAL_DMA
//==============================================================================
/**
 * @brief  Reserve DMA channel (once per instance) and attach it to the handle
 *         of current device type. If DMA is not accessible IRQ mode is used.
 *
 * @param  lld          low level driver data
 */
//==============================================================================
static void attach_DMA_channel(lld_t *lld)
{
        SDMMC_t *hdl = lld->hdl;
        const sdmmc_info_t *info = &SDMMC[hdl->major];

        if (!lld->dmah) {
                DMA_HandleTypeDef *dmah;
                if (sys_zalloc(sizeof(*dmah), cast(void **, &dmah)) != ESUCC) {
                        dev_dbg(hdl, "DMA not accessible, using IRQ mode");
                        lld->mode = _SDMMC_MODE_IRQ;
                        return;
                }

                dmah->dmad = _DMA_DDI_reserve(info->DMA_major, info->DMA_stream_pri);

                if (!dmah->dmad) {
                        dmah->dmad = _DMA_DDI_reserve(info->DMA_major, info->DMA_stream_alt);
                }

                if (!dmah->dmad) {
                        sys_free(cast(void **, &dmah));
                        dev_dbg(hdl, "DMA not accessible, using IRQ mode");
                        lld->mode = _SDMMC_MODE_IRQ;
                        return;
                }

                dmah->Config.cb_finish = NULL;
                dmah->Config.cb_half = NULL;
                dmah->Config.cb_next = NULL;
                dmah->Config.data_number = 0;
                dmah->Config.peripheral_address = cast(u32_t, &info->instance->FIFO);
                dmah->Config.memory_address[0] = 0;
                dmah->Config.memory_address[1] = 0;
                dmah->Config.IRQ_priority = info->IRQ_priority;
                dmah->Config.channel = info->DMA_channel;
                dmah->Config.release = false;
                dmah->Config.mode = _DMA_DDI_MODE_FIFO;
                dmah->Config.fifo_threshold = _DMA_DDI_FIFO_THRESHOLD_1_2;
                dmah->Config.memory_burst = _DMA_DDI_MEMORY_BURST_4_BEATS;
                dmah->Config.peripheral_burst = _DMA_DDI_PERIPHERAL_BURST_4_BEATS;
                dmah->Config.double_buffer_mode = _DMA_DDI_DOUBLE_BUFFER_MODE_DISABLED;
                dmah->Config.priority_level = _DMA_DDI_PRIORITY_LEVEL_VERY_HIGH;
                dmah->Config.peripheral_increment_offset =
                        _DMA_DDI_PERIPHERAL_INCREMENT_OFFSET_ACCORDING_TO_PERIPHERAL_SIZE;
                dmah->Config.memory_data_size = _DMA_DDI_MEMORY_DATA_SIZE_BYTE;
                dmah->Config.peripheral_data_size = _DMA_DDI_PERIPHERAL_DATA_SIZE_WORD;
                dmah->Config.memory_address_increment = _DMA_DDI_MEMORY_ADDRESS_POINTER_INCREMENTED;
                dmah->Config.peripheral_address_increment = _DMA_DDI_PERIPHERAL_ADDRESS_POINTER_IS_FIXED;
                dmah->Config.circular_mode = _DMA_DDI_CIRCULAR_MODE_DISABLED;
                dmah->Config.transfer_direction = _DMA_DDI_TRANSFER_DIRECTION_MEMORY_TO_PERIPHERAL;
                dmah->Config.flow_controller = _DMA_DDI_FLOW_CONTROLLER_PERIPHERAL;

                lld->dmah = dmah;
        }

        /* handle of current device type */
        if (hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                lld->dmah->Config.user_ctx = &lld->handle.sd;
                lld->dmah->Parent = &lld->handle.sd;
#endif
        } else if (hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                lld->dmah->Config.user_ctx = &lld->handle.mmc;
                lld->dmah->Parent = &lld->handle.mmc;
#endif
        }
}
#endif

//==============================================================================
/**
 * @brief  Check SD/MMC card error.
 *
 * @param  lld          low level driver data
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_check_sdmmc_error(lld_t *lld)
{
        SDMMC_t *hdl = lld->hdl;
        u32_t hal_err = HAL_SD_ERROR_NONE;

        if (hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                hal_err = HAL_SD_GetError(&lld->handle.sd);
#endif
        } else if (hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                hal_err = HAL_MMC_GetError(&lld->handle.mmc);
#endif
        }

        if (hal_err == HAL_SD_ERROR_NONE) {
                return 0;
        }

        int err = EIO;

        if (hal_err & HAL_SD_ERROR_CMD_CRC_FAIL) {
                dev_dbg(hdl, "Command response received (but CRC check failed)");
        }

        if (hal_err & HAL_SD_ERROR_DATA_CRC_FAIL) {
                dev_dbg(hdl, "Data block sent/received (CRC check failed)");
        }

        if (hal_err & HAL_SD_ERROR_CMD_RSP_TIMEOUT) {
                dev_dbg(hdl, "Command response timeout");
                err = ETIME;
        }

        if (hal_err & HAL_SD_ERROR_DATA_TIMEOUT) {
                dev_dbg(hdl, "Data timeout");
                err = ETIME;
        }

        if (hal_err & HAL_SD_ERROR_TX_UNDERRUN) {
                dev_dbg(hdl, "Transmit FIFO underrun");
        }

        if (hal_err & HAL_SD_ERROR_RX_OVERRUN) {
                dev_dbg(hdl, "Receive FIFO overrun");
        }

        if (hal_err & HAL_SD_ERROR_ADDR_MISALIGNED) {
                dev_dbg(hdl, "Misaligned address");
        }

        if (hal_err & HAL_SD_ERROR_BLOCK_LEN_ERR) {
                dev_dbg(hdl,
                        "Transferred block length is not allowed for the card or "
                        "the number of transferred bytes does not match the block "
                        "length");
        }

        if (hal_err & HAL_SD_ERROR_ERASE_SEQ_ERR) {
                dev_dbg(hdl, "An error in the sequence of erase command occurs");
        }

        if (hal_err & HAL_SD_ERROR_BAD_ERASE_PARAM) {
                dev_dbg(hdl, "An invalid selection for erase groups");
        }

        if (hal_err & HAL_SD_ERROR_WRITE_PROT_VIOLATION) {
                dev_dbg(hdl, "Attempt to program a write protect block");
        }

        if (hal_err & HAL_SD_ERROR_LOCK_UNLOCK_FAILED) {
                dev_dbg(hdl,
                        "Sequence or password error has been detected in unlock "
                        "command or if there was an attempt to access a locked card");
        }

        if (hal_err & HAL_SD_ERROR_COM_CRC_FAILED) {
                dev_dbg(hdl, "CRC check of the previous command failed");
        }

        if (hal_err & HAL_SD_ERROR_ILLEGAL_CMD) {
                dev_dbg(hdl, "Command is not legal for the card state ");
        }
        if (hal_err & HAL_SD_ERROR_CARD_ECC_FAILED) {
                dev_dbg(hdl,
                        "Card internal ECC was applied but failed to correct the "
                        "data");
        }
        if (hal_err & HAL_SD_ERROR_CC_ERR) {
                dev_dbg(hdl, "Internal card controller error");
        }

        if (hal_err & HAL_SD_ERROR_GENERAL_UNKNOWN_ERR) {
                dev_dbg(hdl, "General or unknown error");
        }

        if (hal_err & HAL_SD_ERROR_STREAM_READ_UNDERRUN) {
                dev_dbg(hdl, "The card could not sustain data reading in stream rmode");
        }

        if (hal_err & HAL_SD_ERROR_STREAM_WRITE_OVERRUN) {
                dev_dbg(hdl, "The card could not sustain data programming in stream mode", );
        }

        if (hal_err & HAL_SD_ERROR_CID_CSD_OVERWRITE) {
                dev_dbg(hdl, "CID/CSD overwrite error");
        }

        if (hal_err & HAL_SD_ERROR_WP_ERASE_SKIP) {
                dev_dbg(hdl, "Only partial address space was erased");
        }

        if (hal_err & HAL_SD_ERROR_CARD_ECC_DISABLED) {
                dev_dbg(hdl, "Command has been executed without using internal ECC");
        }

        if (hal_err & HAL_SD_ERROR_ERASE_RESET) {
                dev_dbg(hdl,
                        "Erase sequence was cleared before executing because an "
                        "out of erase sequence command was received");
        }

        if (hal_err & HAL_SD_ERROR_AKE_SEQ_ERR) {
                dev_dbg(hdl, "Error in sequence of authentication");
        }

        if (hal_err & HAL_SD_ERROR_INVALID_VOLTRANGE) {
                dev_dbg(hdl, "Invalid voltage range");
        }

        if (hal_err & HAL_SD_ERROR_ADDR_OUT_OF_RANGE) {
                dev_dbg(hdl, "Addressed block is out of range");
        }

        if (hal_err & HAL_SD_ERROR_REQUEST_NOT_APPLICABLE) {
                dev_dbg(hdl, "Command request is not applicable");
        }

        if (hal_err & HAL_SD_ERROR_PARAM) {
                dev_dbg(hdl, "The used parameter is not valid");
        }

        if (hal_err & HAL_SD_ERROR_UNSUPPORTED_FEATURE) {
                dev_dbg(hdl, "Feature is not supported");
        }

        if (hal_err & HAL_SD_ERROR_BUSY) {
                dev_dbg(hdl, "Transfer process is busy");
                err = EBUSY;
        }

        if (hal_err & HAL_SD_ERROR_DMA) {
                dev_dbg(hdl, "Error while DMA transfer");
        }

        if (hal_err & HAL_SD_ERROR_TIMEOUT) {
                dev_dbg(hdl, "Timeout error");
                err = ETIME;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Wait for end of transfer started in IRQ or DMA mode.
 *
 * @param  lld                  low level driver data
 * @param  err                  result of transfer start
 * @param  name                 transfer name (debug)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_wait_transfer(lld_t *lld, int err, const char *name)
{
        if (!err) {
                err = sys_semaphore_wait(lld->sem_xfer_complete, lld->hdl->config.card_timeout);
                if (err) {
                        dev_dbg(lld->hdl, "%s timeout", name);
                        card_check_sdmmc_error(lld);
                } else {
                        err = card_check_sdmmc_error(lld);
                }
        } else {
                err = card_check_sdmmc_error(lld);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Write blocks to SD/MMC by using polling method.
 *
 * @param  lld                  low level driver data
 * @param  src                  source buffer
 * @param  block_address        block address
 * @param  blocks               blocks to write
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_write_blocks(lld_t *lld, const u8_t *src, u32_t block_address, u32_t blocks)
{
        SDMMC_t *hdl = lld->hdl;
        int err = EFAULT;

        if (hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                err = HAL_SD_WriteBlocks(&lld->handle.sd, src, block_address, blocks, hdl->config.card_timeout);
                if (err) {
                        err = card_check_sdmmc_error(lld);
                }
#endif
        } else if (hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                err = HAL_MMC_WriteBlocks(&lld->handle.mmc, src, block_address, blocks, hdl->config.card_timeout);
                if (err) {
                        err = card_check_sdmmc_error(lld);
                }
#endif
        }

        return err;
}

//==============================================================================
/**
 * @brief  Write blocks to SD/MMC by using interrupts.
 *
 * @param  lld                  low level driver data
 * @param  src                  source buffer
 * @param  block_address        block address
 * @param  blocks               blocks to write
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_write_blocks_IT(lld_t *lld, const u8_t *src, u32_t block_address, u32_t blocks)
{
        int err = EFAULT;

        if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                err = HAL_SD_WriteBlocks_IT(&lld->handle.sd, src, block_address, blocks);
#endif
        } else if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                err = HAL_MMC_WriteBlocks_IT(&lld->handle.mmc, src, block_address, blocks);
#endif
        }

        return card_wait_transfer(lld, err, "write");
}

//==============================================================================
/**
 * @brief  Write blocks to SD/MMC by using DMA.
 *
 * @param  lld                  low level driver data
 * @param  src                  source buffer
 * @param  block_address        block address
 * @param  blocks               blocks to write
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_write_blocks_DMA(lld_t *lld, const u8_t *src, u32_t block_address, u32_t blocks)
{
        int err = EFAULT;

        /* buffer meets DMA requirements (bounce buffer is used by the kernel, see _SDMMC_LLD__stat()) */
        sys_dcache_flush(const_cast(src), blocks * SDMMC_BLOCK_SIZE);

        if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                err = HAL_SD_WriteBlocks_DMA(&lld->handle.sd, src, block_address, blocks);
#endif
        } else if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                err = HAL_MMC_WriteBlocks_DMA(&lld->handle.mmc, src, block_address, blocks);
#endif
        }

        return card_wait_transfer(lld, err, "write");
}

//==============================================================================
/**
 * @brief  Read blocks from SD/MMC by using polling method.
 *
 * @param  lld                  low level driver data
 * @param  dst                  destination buffer
 * @param  block_address        block address
 * @param  blocks               blocks to read
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_read_blocks(lld_t *lld, u8_t *dst, u32_t block_address, u32_t blocks)
{
        SDMMC_t *hdl = lld->hdl;
        int err = EFAULT;

        if (hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                err = HAL_SD_ReadBlocks(&lld->handle.sd, dst, block_address, blocks, hdl->config.card_timeout);
#endif
        } else if (hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                err = HAL_MMC_ReadBlocks(&lld->handle.mmc, dst, block_address, blocks, hdl->config.card_timeout);
#endif
        }

        if (err) {
                err = card_check_sdmmc_error(lld);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Read blocks from SD/MMC by using interrupts.
 *
 * @param  lld                  low level driver data
 * @param  dst                  destination buffer
 * @param  block_address        block address
 * @param  blocks               blocks to read
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_read_blocks_IT(lld_t *lld, u8_t *dst, u32_t block_address, u32_t blocks)
{
        int err = EFAULT;

        if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                err = HAL_SD_ReadBlocks_IT(&lld->handle.sd, dst, block_address, blocks);
#endif
        } else if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                err = HAL_MMC_ReadBlocks_IT(&lld->handle.mmc, dst, block_address, blocks);
#endif
        }

        return card_wait_transfer(lld, err, "read");
}

//==============================================================================
/**
 * @brief  Read blocks from SD/MMC by using DMA.
 *
 * @param  lld                  low level driver data
 * @param  dst                  destination buffer
 * @param  block_address        block address
 * @param  blocks               blocks to read
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_read_blocks_DMA(lld_t *lld, u8_t *dst, u32_t block_address, u32_t blocks)
{
        int err = EFAULT;

        /* buffer meets DMA requirements (bounce buffer is used by the kernel, see _SDMMC_LLD__stat()) */
        sys_dcache_invalidate(dst, blocks * SDMMC_BLOCK_SIZE);

        if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                err = HAL_SD_ReadBlocks_DMA(&lld->handle.sd, dst, block_address, blocks);
#endif
        } else if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                err = HAL_MMC_ReadBlocks_DMA(&lld->handle.mmc, dst, block_address, blocks);
#endif
        }

        err = card_wait_transfer(lld, err, "read");

        if (!err) {
                sys_dcache_invalidate(dst, blocks * SDMMC_BLOCK_SIZE);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Basic interface initialization.
 *
 * @param  lld          low level driver data
 */
//==============================================================================
static void HAL_SDMMC_MspInit(lld_t *lld)
{
        const sdmmc_info_t *info = &SDMMC[lld->hdl->major];

        SET_BIT(*info->RCC_ENR, info->RCC_ENR_SDMMCEN);

        if (lld->mode != _SDMMC_MODE_POLLING) {
                NVIC_SetPriority(info->IRQn, info->IRQ_priority);
                NVIC_ClearPendingIRQ(info->IRQn);
                NVIC_EnableIRQ(info->IRQn);
        }
}

//==============================================================================
/**
 * @brief  Basic interface de-initialization.
 *
 * @param  lld          low level driver data
 */
//==============================================================================
static void HAL_SDMMC_MspDeInit(lld_t *lld)
{
        const sdmmc_info_t *info = &SDMMC[lld->hdl->major];

        NVIC_ClearPendingIRQ(info->IRQn);
        NVIC_DisableIRQ(info->IRQn);

        CLEAR_BIT(*info->RCC_ENR, info->RCC_ENR_SDMMCEN);
}

//==============================================================================
/**
 * @brief  Basic SD interface initialization.
 *
 * @param  hsd          SD handle
 */
//==============================================================================
void HAL_SD_MspInit(SD_HandleTypeDef *hsd)
{
        HAL_SDMMC_MspInit(hsd->CtxPtr);
}

//==============================================================================
/**
 * @brief  Basic SD interface de-initialization.
 *
 * @param  hsd          SD handle
 */
//==============================================================================
void HAL_SD_MspDeInit(SD_HandleTypeDef *hsd)
{
        HAL_SDMMC_MspDeInit(hsd->CtxPtr);
}

//==============================================================================
/**
 * @brief  Basic MMC interface initialization.
 *
 * @param  hmmc         MMC handle
 */
//==============================================================================
void HAL_MMC_MspInit(MMC_HandleTypeDef *hmmc)
{
        HAL_SDMMC_MspInit(hmmc->CtxPtr);
}

//==============================================================================
/**
 * @brief  Basic MMC interface de-initialization.
 *
 * @param  hmmc         MMC handle
 */
//==============================================================================
void HAL_MMC_MspDeInit(MMC_HandleTypeDef *hmmc)
{
        HAL_SDMMC_MspDeInit(hmmc->CtxPtr);
}

#if SD_ENABLED
//==============================================================================
/**
 * @brief  Rx complete callback.
 *
 * @param  hsd          SD handle
 */
//==============================================================================
void HAL_SD_RxCpltCallback(SD_HandleTypeDef *hsd)
{
        lld_t *lld = hsd->CtxPtr;
        sys_semaphore_signal_from_ISR(lld->sem_xfer_complete, &lld->irq_yield);
}

//==============================================================================
/**
 * @brief  Tx complete callback.
 *
 * @param  hsd          SD handle
 */
//==============================================================================
void HAL_SD_TxCpltCallback(SD_HandleTypeDef *hsd)
{
        lld_t *lld = hsd->CtxPtr;
        sys_semaphore_signal_from_ISR(lld->sem_xfer_complete, &lld->irq_yield);
}

//==============================================================================
/**
 * @brief  Error callback.
 *
 * @param  hsd          SD handle
 */
//==============================================================================
void HAL_SD_ErrorCallback(SD_HandleTypeDef *hsd)
{
        lld_t *lld = hsd->CtxPtr;
        sys_semaphore_signal_from_ISR(lld->sem_xfer_complete, &lld->irq_yield);
}
#endif

#if MMC_ENABLED
//==============================================================================
/**
 * @brief  Rx complete callback.
 *
 * @param  hmmc         MMC handle
 */
//==============================================================================
void HAL_MMC_RxCpltCallback(MMC_HandleTypeDef *hmmc)
{
        lld_t *lld = hmmc->CtxPtr;
        sys_semaphore_signal_from_ISR(lld->sem_xfer_complete, &lld->irq_yield);
}

//==============================================================================
/**
 * @brief  Tx complete callback.
 *
 * @param  hmmc         MMC handle
 */
//==============================================================================
void HAL_MMC_TxCpltCallback(MMC_HandleTypeDef *hmmc)
{
        lld_t *lld = hmmc->CtxPtr;
        sys_semaphore_signal_from_ISR(lld->sem_xfer_complete, &lld->irq_yield);
}

//==============================================================================
/**
 * @brief  Error callback.
 *
 * @param  hmmc         MMC handle
 */
//==============================================================================
void HAL_MMC_ErrorCallback(MMC_HandleTypeDef *hmmc)
{
        lld_t *lld = hmmc->CtxPtr;
        sys_semaphore_signal_from_ISR(lld->sem_xfer_complete, &lld->irq_yield);
}
#endif

//==============================================================================
/**
 * @brief  Common IRQ handler.
 *
 * @param  major        controller number
 */
//==============================================================================
static inline void IRQ_handler(u8_t major)
{
        lld_t *lld = sdmmc[major];

        if (lld) {
                lld->irq_yield = false;

                if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) {
#if SD_ENABLED
                        HAL_SD_IRQHandler(&lld->handle.sd);
#endif
                } else if (lld->hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) {
#if MMC_ENABLED
                        HAL_MMC_IRQHandler(&lld->handle.mmc);
#endif
                }

                sys_thread_yield_from_ISR(lld->irq_yield);
        }
}

//==============================================================================
/**
 * @brief  SDMMC1 IRQ handler.
 */
//==============================================================================
#if defined(SDMMC1_INSTANCE) && (__SDMMC_CFG_SDMMC1_MODE__ != _SDMMC_MODE_POLLING)
void SDMMC1_IRQ_HANDLER(void)
{
        IRQ_handler(SDMMC_1);
}
#endif

//==============================================================================
/**
 * @brief  SDMMC2 IRQ handler.
 */
//==============================================================================
#if defined(SDMMC2) && (__SDMMC_CFG_SDMMC2_MODE__ != _SDMMC_MODE_POLLING)
void SDMMC2_IRQHandler(void)
{
        IRQ_handler(SDMMC_2);
}
#endif

/*==============================================================================
  End of file
==============================================================================*/
