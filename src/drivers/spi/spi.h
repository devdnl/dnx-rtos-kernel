/*==============================================================================
File    spi.h

Author  Daniel Zorychta

Brief   SPI driver.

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

#ifndef _SPI_H_
#define _SPI_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "spi_ioctl.h"

#if defined(ARCH_stm32f1)
#include "stm32fx/spi_cfg.h"
#include "stm32f1/stm32f10x.h"
#include "stm32f1/lib/stm32f10x_rcc.h"
#elif defined(ARCH_stm32f4)
#include "stm32fx/spi_cfg.h"
#include "stm32f4/stm32f4xx.h"
#include "stm32f4/lib/stm32f4xx_rcc.h"
#elif defined(ARCH_stm32f7)
#include "stm32fx/spi_cfg.h"
#include "stm32f7/stm32f7xx.h"
#include "stm32f7/lib/stm32f7xx_ll_rcc.h"
#elif defined(ARCH_stm32h7)
#include "stm32h7/spi_cfg.h"
#include "stm32h7/stm32h7xx.h"
#include "stm32h7/lib/stm32h7xx_ll_rcc.h"
#include "stm32h7/stm32h7xx_hal_spi.h"
#elif defined(ARCH_rp20xx) || defined(ARCH_rp23xx)
#include "rp2xxx/spi_cfg.h"
#elif defined(ARCH_posix)
#include "posix/spi_cfg.h"
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define _SPI_IRQ_WAIT_TIMEOUT 2500

/*==============================================================================
  Exported object types
==============================================================================*/
#if defined(ARCH_stm32f1)
enum {
#if defined(RCC_APB2ENR_SPI1EN)
        _SPI1,
#endif
#if defined(RCC_APB1ENR_SPI2EN)
        _SPI2,
#endif
#if defined(RCC_APB1ENR_SPI3EN)
        _SPI3,
#endif
        _NUMBER_OF_SPI_PERIPHERALS
};
#elif defined(ARCH_stm32f4)
enum {
#if defined(RCC_APB2ENR_SPI1EN)
        _SPI1,
#endif
#if defined(RCC_APB1ENR_SPI2EN)
        _SPI2,
#endif
#if defined(RCC_APB1ENR_SPI3EN)
        _SPI3,
#endif
#if defined(RCC_APB2ENR_SPI4EN)
        _SPI4,
#endif
#if defined(RCC_APB2ENR_SPI5EN)
        _SPI5,
#endif
#if defined(RCC_APB2ENR_SPI6EN)
        _SPI6,
#endif
        _NUMBER_OF_SPI_PERIPHERALS
};
#elif defined(ARCH_stm32f7)
enum {
#if defined(RCC_APB2ENR_SPI1EN)
        _SPI1,
#endif
#if defined(RCC_APB1ENR_SPI2EN)
        _SPI2,
#endif
#if defined(RCC_APB1ENR_SPI3EN)
        _SPI3,
#endif
#if defined(RCC_APB2ENR_SPI4EN)
        _SPI4,
#endif
#if defined(RCC_APB2ENR_SPI5EN)
        _SPI5,
#endif
#if defined(RCC_APB2ENR_SPI6EN)
        _SPI6,
#endif
        _NUMBER_OF_SPI_PERIPHERALS
};
#elif defined(ARCH_stm32h7)
enum {
#if defined(RCC_APB2ENR_SPI1EN)
        _SPI1,
#endif
#if defined(RCC_APB1LENR_SPI2EN)
        _SPI2,
#endif
#if defined(RCC_APB1LENR_SPI3EN)
        _SPI3,
#endif
#if defined(RCC_APB2ENR_SPI4EN)
        _SPI4,
#endif
#if defined(RCC_APB2ENR_SPI5EN)
        _SPI5,
#endif
#if defined(RCC_APB4ENR_SPI6EN)
        _SPI6,
#endif
        _NUMBER_OF_SPI_PERIPHERALS
};
#elif defined(ARCH_rp20xx) || defined(ARCH_rp23xx)
enum {
        _SPI0,
        _SPI1,
        _NUMBER_OF_SPI_PERIPHERALS
};
#elif defined(ARCH_posix)
enum {
        _SPI1,
        _SPI2,
        _SPI3,
        _SPI4,
        _SPI5,
        _SPI6,
        _SPI7,
        _SPI8,
        _SPI9,
        _SPI10,
        _SPI11,
        _SPI12,
        _SPI13,
        _SPI14,
        _SPI15,
        _SPI16,
        _NUMBER_OF_SPI_PERIPHERALS
};
#endif

/* independent SPI instance */
struct SPI_slave {
        dev_lock_t lock;
        u8_t major;
        u8_t minor;
        SPI_config_t config;
};

/* general module data */
struct SPI {
        ksem_t *wait_irq_sem;
        kmtx_t *periph_protect_mtx;
        struct SPI_slave *current_slave;
        const u8_t *tx_buffer;
        u8_t *rx_buffer;
        size_t count;
        dev_lock_t RAW_mode;
        u8_t flush_byte;
        u8_t slave_count;
        bool irq_yield;

#if defined(ARCH_stm32h7)
        SPI_HandleTypeDef hspi;
        u8_t mode;
#endif

#if defined(ARCH_rp20xx) || defined(ARCH_rp23xx)
        size_t tx_count; //!< bytes not sent yet (count: bytes not received yet)
        u8_t irq_core;   //!< core that handles interrupt
        bool lsb_first;  //!< bits are reversed by software
#endif
};

/*==============================================================================
  Exported objects
==============================================================================*/
extern struct SPI *_SPI[];

/*==============================================================================
  Exported functions
==============================================================================*/
extern int _SPI_LLD__turn_on(u8_t major);
extern void _SPI_LLD__turn_off(u8_t major);
extern int _SPI_LLD__transceive(struct SPI_slave *hdl, const u8_t *txbuf, u8_t *rxbuf, size_t count);
extern void _SPI_LLD__apply_config(struct SPI_slave *hdl);
extern void _SPI_LLD__halt(u8_t major);

#ifdef __cplusplus
}
#endif

#endif /* _SPI_H_ */
/*==============================================================================
  End of file
==============================================================================*/
