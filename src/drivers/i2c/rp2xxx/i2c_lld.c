/*==============================================================================
@file    i2c_lld.c

@author  Daniel Zorychta

@brief   I2C low level driver of RP2xxx (Synopsys DW_apb_i2c).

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
#include "gpio_ddi.h"
#include "../i2c.h"

#if defined(ARCH_rp20xx)
#include "lib/CMSIS/core_cm0plus.h"
#include "rp20xx/misc/misc.h"
#elif defined(ARCH_rp23xx)
#include "lib/CMSIS6/core_cm33.h"
#include "rp23xx/misc/misc.h"
#endif

#include "hardware/regs/i2c.h"
#include "hardware/regs/resets.h"
#include "hardware/structs/i2c.h"
#include "hardware/structs/resets.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define TRANSFER_TIMEOUT 2000 /* [ms] */

/* size of Tx and Rx FIFO [bytes] */
#define FIFO_SIZE 16

/* master: level of FIFO that generates interrupt */
#define FIFO_THRESHOLD 8

/* number of checks if the controller is disabled */
#define DISABLE_MAX_LOOPS 100000

/* interrupts, the same bits in all interrupt registers */
#define INT_RX_FULL  I2C_IC_RAW_INTR_STAT_RX_FULL_BITS
#define INT_TX_EMPTY I2C_IC_RAW_INTR_STAT_TX_EMPTY_BITS
#define INT_RD_REQ   I2C_IC_RAW_INTR_STAT_RD_REQ_BITS
#define INT_TX_ABRT  I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS
#define INT_RX_DONE  I2C_IC_RAW_INTR_STAT_RX_DONE_BITS
#define INT_STOP_DET I2C_IC_RAW_INTR_STAT_STOP_DET_BITS

/* events: 0 or bits of the register IC_TX_ABRT_SOURCE (master), selection (slave) */
#define EVENT_FINISHED       0
#define EVENT_SELECTED_WRITE 1 /* data from the master is received */
#define EVENT_SELECTED_READ  2 /* the master waits for data */

#define ABORT_ADDRESS_NACK                                                                               \
        (I2C_IC_TX_ABRT_SOURCE_ABRT_7B_ADDR_NOACK_BITS | I2C_IC_TX_ABRT_SOURCE_ABRT_10ADDR1_NOACK_BITS | \
                I2C_IC_TX_ABRT_SOURCE_ABRT_10ADDR2_NOACK_BITS)

/* slave: byte removed from FIFO that belongs to the next transfer */
#define HELD_BYTE_VALID (1 << 15)

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        i2c_hw_t *i2c_hw;
        u32_t resets_mask; //!< the same bits in registers RESET and RESET_DONE
        u32_t SCL_freq;
        IRQn_Type IRQn;
        u8_t IRQ_priority;
} I2C_setup_t;

enum operation {
        OPERATION_NONE,
        OPERATION_MASTER_WRITE,
        OPERATION_MASTER_READ,
        OPERATION_SLAVE_WAIT,
        OPERATION_SLAVE_WRITE,
        OPERATION_SLAVE_READ,
};

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(I2C);

/* clang-format off */
static const I2C_setup_t I2C_HW[_I2C_NUMBER_OF_PERIPHERALS] = {
        [_I2C0] = {
                .i2c_hw = i2c0_hw,
                .resets_mask = RESETS_RESET_I2C0_BITS,
                .SCL_freq = __I2C0_SCL_FREQ__,
                .IRQn = I2C0_IRQ_IRQn,
                .IRQ_priority = __I2C0_IRQ_PRIORITY__,
        },
        [_I2C1] = {
                .i2c_hw = i2c1_hw,
                .resets_mask = RESETS_RESET_I2C1_BITS,
                .SCL_freq = __I2C1_SCL_FREQ__,
                .IRQn = I2C1_IRQ_IRQn,
                .IRQ_priority = __I2C1_IRQ_PRIORITY__,
        },
};
/* clang-format on */

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function configures SCL frequency and SDA timing.
 *
 * @param  major        peripheral number
 */
//==============================================================================
static void configure_timing(u8_t major)
{
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;

        const u32_t clk_sys = clocks__get_clk_sys_frequency();
        const u32_t SCL_freq = max(I2C_HW[major].SCL_freq, 1);

        /* low state 60%, high state 40% of period */
        u32_t period = (clk_sys + (SCL_freq / 2)) / SCL_freq;
        period = min(max(period, 20), 100000);
        u32_t low = (period * 3) / 5;
        u32_t high = period - low;

        /* hold time of SDA after falling edge of SCL: 300 ns, 1 MHz: 120 ns */
        u32_t hold = (clk_sys / 1000000 * ((SCL_freq < 1000000) ? 300 : 120)) / 1000 + 1;

        /* mode 'fast' is used for all frequencies (registers SS are not used) */
        i2c_hw->fs_scl_hcnt = high;
        i2c_hw->fs_scl_lcnt = low;
        i2c_hw->fs_spklen = (low < 16) ? 1 : min(low / 16, 255);
        i2c_hw->sda_hold = min(hold, low - 2) << I2C_IC_SDA_HOLD_IC_SDA_TX_HOLD_LSB;
}

//==============================================================================
/**
 * @brief  Function resets peripheral. The controller is disabled after reset.
 *
 * @param  major        peripheral number
 */
//==============================================================================
static void reset_peripheral(u8_t major)
{
        const u32_t mask = I2C_HW[major].resets_mask;

        hw_set_bits(&resets_hw->reset, mask);
        hw_clear_bits(&resets_hw->reset, mask);
        while ((resets_hw->reset_done & mask) == 0) {
                sys_sleep_ms(1);
        }

        I2C_HW[major].i2c_hw->intr_mask = 0;
        configure_timing(major);

        _I2C[major]->held_byte = 0;
}

//==============================================================================
/**
 * @brief  Function disables controller. FIFOs are cleared, the configuration can
 *         be changed.
 *
 * @param  major        peripheral number
 */
//==============================================================================
static void disable_controller(u8_t major)
{
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;

        i2c_hw->intr_mask = 0;
        i2c_hw->enable = 0;

        u32_t loops = 0;
        while (i2c_hw->enable_status & I2C_IC_ENABLE_STATUS_IC_EN_BITS) {
                if (++loops > DISABLE_MAX_LOOPS) {
                        reset_peripheral(major);
                        break;
                }
        }

        _I2C[major]->held_byte = 0;
}

//==============================================================================
/**
 * @brief  Function releases the bus blocked by a slave device (SDA in low state):
 *         SCL is clocked by GPIO.
 *
 * @param  hdl          device handle
 */
//==============================================================================
static void recover_bus(I2C_dev_t *hdl)
{
        const I2C_recovery_t *recovery = &_I2C[hdl->major]->recovery;

        if (!recovery->enable || (_GPIO_DDI_get_pin(recovery->SDA.port_idx, recovery->SDA.pin_idx) != 0)) {
                return;
        }

        GPIO_pin_in_port_conf_t SCL_conf;
        SCL_conf.pin.port_idx = recovery->SCL.port_idx;
        SCL_conf.pin.pin_idx = recovery->SCL.pin_idx;

        if (_GPIO_DDI_get_pin_conf(&SCL_conf) != 0) {
                dev_dbg(hdl, "invalid SCL pin - recovery skipped");
                return;
        }

        dev_dbg(hdl, "detected SDA low - bus recovery");

        GPIO_pin_in_port_conf_t GPIO_conf = SCL_conf;
        GPIO_conf.mode = GPIO_pin_mode__output_OD;
        GPIO_conf.mux = GPIO_pin_mux__SIO;
        GPIO_conf.state = 1;
        _GPIO_DDI_set_pin_conf(&GPIO_conf);

        for (int i = 0; i < 10; i++) {
                _GPIO_DDI_clear_pin(recovery->SCL.port_idx, recovery->SCL.pin_idx);
                sys_sleep_ms(1);

                _GPIO_DDI_set_pin(recovery->SCL.port_idx, recovery->SCL.pin_idx);
                sys_sleep_ms(1);
        }

        _GPIO_DDI_set_pin_conf(&SCL_conf);
}

//==============================================================================
/**
 * @brief  Function starts operation handled by interrupts and waits for event.
 *
 * @param  major        peripheral number
 * @param  operation    operation
 * @param  interrupts   interrupts to enable
 * @param  timeout_ms   timeout
 * @param  event        event
 *
 * @return One of errno value.
 */
//==============================================================================
static int wait_for_event(u8_t major, enum operation operation, u32_t interrupts, u32_t timeout_ms, u32_t *event)
{
        I2C_mem_t *i2c = _I2C[major];
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;

        sys_queue_reset(i2c->event);

        /*
         * Each core has own interrupt controller. The interrupt is enabled only by
         * one core and only for time of operation (it is disabled by the handler).
         */
        sys_critical_section_begin();
        {
                i2c->operation = operation;
                i2c->irq_core = _cpuctl_get_cpu_id();
                __DMB();
                NVIC_ClearPendingIRQ(I2C_HW[major].IRQn);
                NVIC_SetPriority(I2C_HW[major].IRQn, I2C_HW[major].IRQ_priority);
                NVIC_EnableIRQ(I2C_HW[major].IRQn);
                i2c_hw->intr_mask = interrupts;
        }
        sys_critical_section_end();

        int err = sys_queue_receive(i2c->event, event, timeout_ms);
        if (err) {
                i2c_hw->intr_mask = 0;
                i2c->operation = OPERATION_NONE;

                /* the handler can be still active on the other core */
                sys_sleep_ms(1);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function finishes operation (interrupt).
 *
 * @param  major        peripheral number
 * @param  event        event
 *
 * @return true if thread was woken.
 */
//==============================================================================
static bool finish_operation(u8_t major, u32_t event)
{
        bool woken = false;

        I2C_HW[major].i2c_hw->intr_mask = 0;
        NVIC_DisableIRQ(I2C_HW[major].IRQn);
        _I2C[major]->operation = OPERATION_NONE;
        sys_queue_send_from_ISR(_I2C[major]->event, &event, &woken);

        return woken;
}

//==============================================================================
/**
 * @brief  Master: function writes next commands to FIFO. If FIFO becomes empty
 *         before the last command then the controller holds the bus (SCL low).
 *         Number of requested and not received bytes is never bigger than FIFO,
 *         so received data are not lost when the function is called too late.
 *
 * @param  major        peripheral number
 * @param  read         true: read operation
 */
//==============================================================================
static void master_write_commands(u8_t major, bool read)
{
        I2C_mem_t *i2c = _I2C[major];
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;

        while (i2c_hw->txflr < FIFO_SIZE) {
                u32_t cmd;

                if (i2c->subaddr_len > 0) {
                        cmd = *i2c->subaddr_buf++;
                        i2c->subaddr_len--;

                } else if (i2c->cmd_count == 0) {
                        break;

                } else if (read) {
                        if ((i2c->count - i2c->cmd_count) >= FIFO_SIZE) {
                                break;
                        }

                        cmd = I2C_IC_DATA_CMD_CMD_BITS;
                        if (i2c->restart) {
                                cmd |= I2C_IC_DATA_CMD_RESTART_BITS;
                                i2c->restart = false;
                        }
                        i2c->cmd_count--;

                } else {
                        cmd = *i2c->tx_buf++;
                        i2c->cmd_count--;
                }

                if ((i2c->subaddr_len == 0) && (i2c->cmd_count == 0)) {
                        cmd |= I2C_IC_DATA_CMD_STOP_BITS;
                }

                i2c_hw->data_cmd = cmd;
        }
}

//==============================================================================
/**
 * @brief  Function handles interrupt of master operation.
 *
 * @param  major        peripheral number
 * @param  read         true: read operation
 *
 * @return true if thread was woken.
 */
//==============================================================================
static bool handle_master_IRQ(u8_t major, bool read)
{
        I2C_mem_t *i2c = _I2C[major];
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;
        const u32_t status = i2c_hw->raw_intr_stat;

        if (status & INT_TX_ABRT) {
                /* FIFO is cleared by hardware, STOP is generated after NACK */
                i2c->abort |= i2c_hw->tx_abrt_source & ~I2C_IC_TX_ABRT_SOURCE_TX_FLUSH_CNT_BITS;
                (void)i2c_hw->clr_tx_abrt;
                i2c_hw->intr_mask = INT_STOP_DET;

                if (i2c->abort & I2C_IC_TX_ABRT_SOURCE_ARB_LOST_BITS) {
                        return finish_operation(major, i2c->abort);
                }

        } else if (i2c->abort == 0) {

                if (read) {
                        while ((i2c->count > 0) && (i2c_hw->rxflr > 0)) {
                                *i2c->rx_buf++ = i2c_hw->data_cmd;
                                i2c->count--;
                        }
                }

                master_write_commands(major, read);

                if (read && (i2c->count > 0)) {
                        i2c_hw->rx_tl = min(i2c->count, FIFO_THRESHOLD) - 1;

                } else if ((i2c->cmd_count == 0) && (i2c->subaddr_len == 0)) {
                        i2c_hw->intr_mask = INT_STOP_DET | INT_TX_ABRT;
                }
        }

        if (status & INT_STOP_DET) {
                (void)i2c_hw->clr_stop_det;

                /* STOP of other master is ignored */
                bool finished = read ? (i2c->count == 0)
                                     : ((i2c->cmd_count == 0) && (i2c->subaddr_len == 0) && (i2c_hw->txflr == 0));

                if (finished || i2c->abort) {
                        return finish_operation(major, i2c->abort);
                }
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function handles interrupt of waiting for selection by master.
 *
 * @param  major        peripheral number
 *
 * @return true if thread was woken.
 */
//==============================================================================
static bool handle_slave_wait_IRQ(u8_t major)
{
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;
        const u32_t status = i2c_hw->raw_intr_stat;

        if (i2c_hw->rxflr > 0) {
                return finish_operation(major, EVENT_SELECTED_WRITE);
        }

        if (status & INT_STOP_DET) {
                /* STOP of previous transfer or transfer without data (address only) */
                (void)i2c_hw->clr_stop_det;
        }

        if (status & INT_RD_REQ) {
                /* request is not cleared: SCL is held low until data are written */
                return finish_operation(major, EVENT_SELECTED_READ);
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function handles interrupt of slave-transmitter: the master requests
 *         each byte separately (SCL is held low until the byte is written).
 *         The operation is finished by STOP, not by NACK of the last byte,
 *         otherwise this STOP would finish the next received transfer.
 *
 * @param  major        peripheral number
 *
 * @return true if thread was woken.
 */
//==============================================================================
static bool handle_slave_write_IRQ(u8_t major)
{
        I2C_mem_t *i2c = _I2C[major];
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;
        const u32_t status = i2c_hw->raw_intr_stat;

        if (status & INT_TX_ABRT) {
                (void)i2c_hw->clr_tx_abrt;
        }

        if (status & INT_RX_DONE) {
                /* the last byte: NACK received, STOP or repeated START is next */
                (void)i2c_hw->clr_rx_done;
                i2c->nack_received = true;
        }

        if ((status & INT_RD_REQ) && !i2c->nack_received) {
                u8_t byte = 0;

                if (status & INT_STOP_DET) {
                        /* STOP of the previous transfer */
                        (void)i2c_hw->clr_stop_det;
                }

                if (i2c->count > 0) {
                        byte = *i2c->tx_buf++;
                        i2c->count--;
                }

                (void)i2c_hw->clr_rd_req;
                i2c_hw->data_cmd = byte;

        } else if (status & INT_STOP_DET) {
                (void)i2c_hw->clr_stop_det;
                return finish_operation(major, EVENT_FINISHED);

        } else if (i2c->nack_received && ((status & INT_RD_REQ) || (i2c_hw->rxflr > 0))) {
                /* repeated START: the next transfer */
                return finish_operation(major, EVENT_FINISHED);
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function handles interrupt of slave-receiver. The transfer is finished
 *         by STOP, by read request after repeated START or by the first byte of
 *         the next transfer (when the system reads data too late). Bytes that do
 *         not fit in the buffer are lost.
 *
 * @param  major        peripheral number
 *
 * @return true if thread was woken.
 */
//==============================================================================
static bool handle_slave_read_IRQ(u8_t major)
{
        I2C_mem_t *i2c = _I2C[major];
        i2c_hw_t *i2c_hw = I2C_HW[major].i2c_hw;
        const u32_t status = i2c_hw->raw_intr_stat;

        while (i2c->held_byte || (i2c_hw->rxflr > 0)) {
                u32_t data = i2c->held_byte ? i2c->held_byte : i2c_hw->data_cmd;
                i2c->held_byte = 0;

                if ((data & I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS) && i2c->data_received) {
                        i2c->held_byte = data | HELD_BYTE_VALID;

                        if (i2c_hw->status & I2C_IC_STATUS_SLV_ACTIVITY_BITS) {
                                /* the next transfer is not finished: this is old STOP */
                                (void)i2c_hw->clr_stop_det;
                        }

                        return finish_operation(major, EVENT_FINISHED);
                }

                i2c->data_received = true;

                if (i2c->count > 0) {
                        *i2c->rx_buf++ = data;
                        i2c->count--;
                }
        }

        if (status & INT_STOP_DET) {
                (void)i2c_hw->clr_stop_det;
        }

        if (status & (INT_STOP_DET | INT_RD_REQ)) {
                return finish_operation(major, EVENT_FINISHED);
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function handles I2C interrupt.
 *
 * @param  major        peripheral number
 */
//==============================================================================
static void handle_IRQ(u8_t major)
{
        bool woken = false;
        I2C_mem_t *i2c = _I2C[major];

        if ((i2c == NULL) || (i2c->irq_core != _cpuctl_get_cpu_id())) {
                /* handled by other core */
                NVIC_DisableIRQ(I2C_HW[major].IRQn);

        } else {
                switch (i2c->operation) {
                case OPERATION_MASTER_WRITE:
                        woken = handle_master_IRQ(major, false);
                        break;

                case OPERATION_MASTER_READ:
                        woken = handle_master_IRQ(major, true);
                        break;

                case OPERATION_SLAVE_WAIT:
                        woken = handle_slave_wait_IRQ(major);
                        break;

                case OPERATION_SLAVE_WRITE:
                        woken = handle_slave_write_IRQ(major);
                        break;

                case OPERATION_SLAVE_READ:
                        woken = handle_slave_read_IRQ(major);
                        break;

                default:
                        /* operation is broken (timeout) */
                        NVIC_DisableIRQ(I2C_HW[major].IRQn);
                        break;
                }
        }

        sys_thread_yield_from_ISR(woken);
}

//==============================================================================
/**
 * @brief  Function runs entire master transfer (START, address, sub-address,
 *         data, STOP).
 *
 * @param  hdl          device handle
 * @param  read         true: read operation
 * @param  count        number of data bytes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int master_transfer(I2C_dev_t *hdl, bool read, size_t count)
{
        I2C_mem_t *i2c = _I2C[hdl->major];
        i2c_hw_t *i2c_hw = I2C_HW[hdl->major].i2c_hw;

        i2c->count = count;
        i2c->cmd_count = count;
        i2c->subaddr_len = min(hdl->config.sub_addr_mode, sizeof(i2c->subaddr));
        i2c->subaddr_buf = i2c->subaddr;
        i2c->restart = (i2c->subaddr_len > 0);
        i2c->abort = 0;

        disable_controller(hdl->major);

        u32_t con = I2C_IC_CON_MASTER_MODE_BITS | I2C_IC_CON_IC_SLAVE_DISABLE_BITS | I2C_IC_CON_IC_RESTART_EN_BITS |
                (I2C_IC_CON_SPEED_VALUE_FAST << I2C_IC_CON_SPEED_LSB);

        if (hdl->config.addr_10bit) {
                i2c_hw->con = con | I2C_IC_CON_IC_10BITADDR_MASTER_BITS;
                i2c_hw->tar = hdl->config.address & 0x3FF;
        } else {
                i2c_hw->con = con;
                i2c_hw->tar = hdl->config.address & 0x7F;
        }

        i2c_hw->tx_tl = FIFO_THRESHOLD;
        i2c_hw->rx_tl = min(max(count, 1), FIFO_THRESHOLD) - 1;
        i2c_hw->enable = I2C_IC_ENABLE_ENABLE_BITS;
        (void)i2c_hw->clr_intr;

        /* the transfer is started by the first command */
        master_write_commands(hdl->major, read);

        /* 9 bits for each byte, clock can be stretched by slave */
        u32_t bytes_per_ms = max(I2C_HW[hdl->major].SCL_freq / 10000, 1);
        u32_t timeout = TRANSFER_TIMEOUT + (count / bytes_per_ms);

        u32_t abort = 0;
        int err = wait_for_event(hdl->major, read ? OPERATION_MASTER_READ : OPERATION_MASTER_WRITE,
                (read ? INT_RX_FULL : INT_TX_EMPTY) | INT_TX_ABRT | INT_STOP_DET, timeout, &abort);

        if (err) {
                dev_dbg(hdl, "transfer timeout, interface reset");
                reset_peripheral(hdl->major);
                recover_bus(hdl);

        } else if (abort & ABORT_ADDRESS_NACK) {
                err = ENODEV;

        } else if (abort & I2C_IC_TX_ABRT_SOURCE_ARB_LOST_BITS) {
                err = EAGAIN;

        } else if (abort) {
                err = EIO;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Enables selected I2C peripheral according with configuration
 *
 * @param  major        peripheral number
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__init(u8_t major)
{
        reset_peripheral(major);
        _I2C[major]->initialized = true;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Disables selected I2C peripheral
 *
 * @param  major        I2C peripheral number
 */
//==============================================================================
void _I2C_LLD__release(u8_t major)
{
        hw_set_bits(&resets_hw->reset, I2C_HW[major].resets_mask);
        _I2C[major]->initialized = false;
}

//==============================================================================
/**
 * @brief  Function generate START sequence on I2C bus. Not used in this port:
 *         entire transfer is done by _I2C_LLD__master_transmit() and
 *         _I2C_LLD__master_receive().
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__master_start(I2C_dev_t *hdl)
{
        UNUSED_ARG1(hdl);
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function generate REPEAT START sequence on I2C bus. Not used in this
 *         port.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__master_repeat_start(I2C_dev_t *hdl)
{
        UNUSED_ARG1(hdl);
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function generate STOP sequence on I2C bus. Not used in this port.
 *
 * @param  hdl          device handle
 */
//==============================================================================
void _I2C_LLD__master_stop(I2C_dev_t *hdl)
{
        UNUSED_ARG1(hdl);
}

//==============================================================================
/**
 * @brief  Function send I2C address sequence. Not used in this port.
 *
 * @param  hdl          device handle
 * @param  write        true: compose write address
 * @param  count        number of bytes to be written/read (in transfer).
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__master_send_address(I2C_dev_t *hdl, bool write, size_t count)
{
        UNUSED_ARG3(hdl, write, count);
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function receive bytes from I2C bus (master-receiver)
 *
 * @param  hdl          device handle
 * @param  dst          destination buffer
 * @param  count        number of bytes to receive
 * @param  rdctr        number of read bytes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__master_receive(I2C_dev_t *hdl, u8_t *dst, size_t count, size_t *rdctr)
{
        *rdctr = 0;

        if (count == 0) {
                return ESUCC;
        }

        _I2C[hdl->major]->rx_buf = dst;

        int err = master_transfer(hdl, true, count);
        if (!err) {
                *rdctr = count;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function transmit selected amount bytes to I2C bus
 *
 * @param  hdl          device handle
 * @param  src          data source
 * @param  count        number of bytes to transfer
 * @param  wrctr        number of written bytes
 * @param  subaddr      subaddress transfer
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__master_transmit(I2C_dev_t *hdl, const u8_t *src, size_t count, size_t *wrctr, bool subaddr)
{
        I2C_mem_t *i2c = _I2C[hdl->major];

        *wrctr = 0;

        if (subaddr) {
                /* sub-address is sent together with data */
                memcpy(i2c->subaddr, src, min(count, sizeof(i2c->subaddr)));
                return ESUCC;
        }

        if ((count == 0) && (hdl->config.sub_addr_mode == I2C_SUB_ADDR_MODE__DISABLED)) {
                /* the controller cannot send only address */
                return ESUCC;
        }

        i2c->tx_buf = src;

        int err = master_transfer(hdl, false, count);
        if (!err) {
                *wrctr = count;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function enable peripheral in slave mode.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__slave_mode_setup(I2C_dev_t *hdl)
{
        i2c_hw_t *i2c_hw = I2C_HW[hdl->major].i2c_hw;

        disable_controller(hdl->major);

        if (hdl->config.mode == I2C_MODE__SLAVE) {

                /* SCL is held low when Rx FIFO is full, STOP only of own transfers */
                u32_t con = I2C_IC_CON_RX_FIFO_FULL_HLD_CTRL_BITS | I2C_IC_CON_STOP_DET_IFADDRESSED_BITS |
                        I2C_IC_CON_IC_RESTART_EN_BITS | (I2C_IC_CON_SPEED_VALUE_FAST << I2C_IC_CON_SPEED_LSB);

                if (hdl->config.addr_10bit) {
                        i2c_hw->con = con | I2C_IC_CON_IC_10BITADDR_SLAVE_BITS;
                        i2c_hw->sar = hdl->config.address & 0x3FF;
                } else {
                        i2c_hw->con = con;
                        i2c_hw->sar = hdl->config.address & 0x7F;
                }

                i2c_hw->rx_tl = 0;
                i2c_hw->tx_tl = 0;
                i2c_hw->enable = I2C_IC_ENABLE_ENABLE_BITS;
                (void)i2c_hw->clr_intr;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function wait for selection by the master: the first received byte or
 *         read request. Transfers without data are not reported.
 *
 * @param  hdl          device handle
 * @param  event        event type and timeout
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__slave_wait_for_selection(I2C_dev_t *hdl, I2C_selection_t *event)
{
        if (hdl->config.mode != I2C_MODE__SLAVE) {
                return EINVAL;
        }

        if (I2C_HW[hdl->major].i2c_hw->con & I2C_IC_CON_MASTER_MODE_BITS) {
                /* the peripheral was used by other device in master mode */
                _I2C_LLD__slave_mode_setup(hdl);
        }

        if (_I2C[hdl->major]->held_byte) {
                event->RD_addr = false;
                return ESUCC;
        }

        u32_t selection = 0;
        int err = wait_for_event(hdl->major, OPERATION_SLAVE_WAIT, INT_RX_FULL | INT_RD_REQ | INT_STOP_DET,
                event->timeout_ms, &selection);
        if (!err) {
                event->RD_addr = (selection == EVENT_SELECTED_READ);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function transmit bytes to master device.
 *
 * @param  hdl          device handle
 * @param  src          source buffer
 * @param  count        number of bytes to transfer
 * @param  wrctr        write counter
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__slave_transmit(I2C_dev_t *hdl, const u8_t *src, size_t count, size_t *wrctr)
{
        I2C_mem_t *i2c = _I2C[hdl->major];

        i2c->tx_buf = src;
        i2c->count = count;
        i2c->nack_received = false;

        (void)I2C_HW[hdl->major].i2c_hw->clr_rx_done;

        u32_t event;
        int err = wait_for_event(hdl->major, OPERATION_SLAVE_WRITE,
                INT_RD_REQ | INT_RX_DONE | INT_RX_FULL | INT_TX_ABRT | INT_STOP_DET, TRANSFER_TIMEOUT, &event);

        *wrctr = err ? 0 : (count - i2c->count);

        return err;
}

//==============================================================================
/**
 * @brief  Function receive bytes from master device.
 *
 * @param  hdl          device handle
 * @param  dst          destination buffer
 * @param  count        number of bytes to transfer
 * @param  rdctr        read counter
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _I2C_LLD__slave_receive(I2C_dev_t *hdl, u8_t *dst, size_t count, size_t *rdctr)
{
        I2C_mem_t *i2c = _I2C[hdl->major];

        i2c->rx_buf = dst;
        i2c->count = count;
        i2c->data_received = false;

        u32_t event;
        int err = wait_for_event(hdl->major, OPERATION_SLAVE_READ, INT_RX_FULL | INT_RD_REQ | INT_STOP_DET,
                TRANSFER_TIMEOUT, &event);

        *rdctr = err ? 0 : (count - i2c->count);

        return err;
}

//==============================================================================
/**
 * @brief  I2C0 IRQ handler
 */
//==============================================================================
void I2C0_IRQ_IRQHandler(void)
{
        handle_IRQ(_I2C0);
}

//==============================================================================
/**
 * @brief  I2C1 IRQ handler
 */
//==============================================================================
void I2C1_IRQ_IRQHandler(void)
{
        handle_IRQ(_I2C1);
}

/*==============================================================================
  End of file
==============================================================================*/
