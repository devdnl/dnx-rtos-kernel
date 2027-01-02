/*==============================================================================
@file    board.h

@author  Daniel Zorychta

@brief   Interface of the board model (POSIX simulator). The board model
         (board.c) simulates hardware connected to the microcontroller
         (GPIO, I2C devices, ...) described by the Lua script selected by the
         simulator option --board.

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
 * NOTE: This file is used by the host part of the simulator only (host
 *       headers). Functions are called from simulator threads, the module
 *       must be thread safe and functions must not block for a long time.
 */

#ifndef _HOST_BOARD_H_
#define _HOST_BOARD_H_

/*==============================================================================
  Include files
==============================================================================*/
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** version of board interface */
#define _HOST_BOARD_INTERFACE_VERSION 11

/** I2C address flag: 10-bit address */
#define _HOST_BOARD_I2C_ADDR_10BIT 0x8000

/** I2C transfer results */
#define _HOST_BOARD_I2C_ACK        0    /*!< device acknowledged */
#define _HOST_BOARD_I2C_NACK       1    /*!< device not acknowledged (or not exist) */
#define _HOST_BOARD_I2C_ERROR      (-1) /*!< board error (e.g. board does not respond) */

/** SPI transfer flags: bits 0-1 SPI mode (CPOL, CPHA) */
#define _HOST_BOARD_SPI_MODE_MASK  0x03
#define _HOST_BOARD_SPI_LSB_FIRST  0x04 /*!< LSB first bit order */

/** number of UARTs that can be connected to board models */
#define _HOST_BOARD_UART_PORTS     16

/*==============================================================================
  Exported functions
==============================================================================*/
/**
 * @brief  Load board description and start board model. Called before the
 *         system start.
 *
 * @param  script       board description file
 * @param  panel        path of panel socket (Unix domain socket created by
 *                      module, tools/simpanel.py connects to it), NULL: no panel
 *
 * @return 0 on success, otherwise -1 (error message is printed by module).
 */
extern int _host_board_init(const char *script, const char *panel);

/**
 * @brief  Stop board model (simulator exit).
 */
extern void _host_board_exit(void);

/**
 * @brief  LCD framebuffer of the LTDC driver is shown by the panel as LCD
 *         "ltdc" (changed lines are sent periodically). Framebuffer must be
 *         valid until it is detached.
 *
 * @param  fb           framebuffer (NULL: detach)
 * @param  width        width in pixels
 * @param  height       height in pixels
 * @param  format       pixel format (LTDC_pixel_format_t: 0 ARGB8888, 1 RGB888,
 *                      2 RGB565, 3 ARGB1555, 4 ARGB4444, 5 L8, 6 AL44, 7 AL88)
 * @param  bg_r         background color (red)
 * @param  bg_g         background color (green)
 * @param  bg_b         background color (blue)
 */
extern void _host_board_lcd_attach(const void *fb, uint16_t width, uint16_t height, int format, uint8_t bg_r,
                                   uint8_t bg_g, uint8_t bg_b);

/**
 * @brief  GPIO output state was changed by system.
 *
 * @param  port         port index
 * @param  state        port output state
 * @param  changed      mask of changed pins
 */
extern void _host_board_gpio_output(int port, uint32_t state, uint32_t changed);

/**
 * @brief  Get state of GPIO pins driven by board.
 *
 * @param  port         port index
 * @param  level        levels of driven pins
 *
 * @return Mask of pins driven by board.
 */
extern uint32_t _host_board_gpio_input(int port, uint32_t *level);

/**
 * @brief  Get voltage of ADC channel set by board.
 *
 * @param  adc          converter number
 * @param  channel      channel (16: temperature sensor, 17: internal reference)
 * @param  uv           voltage [uV]
 *
 * @return 0 on success, -1 if converter or channel does not exist.
 */
extern int _host_board_adc_read(int adc, int channel, uint32_t *uv);

/**
 * @brief  Settings of PWM channel were changed by system.
 *
 * @param  pwm          PWM timer number (PWM driver major, board script name "PWM:<major>")
 * @param  channel      channel (PWM driver minor)
 * @param  enabled      channel is enabled
 * @param  clock        timer clock [Hz]
 * @param  prescaler    timer prescaler (1..65536)
 * @param  reload       timer reload value (top)
 * @param  value        PWM value (output is high for value of reload + 1 timer cycles)
 */
extern void _host_board_pwm_output(int pwm, int channel, bool enabled, uint32_t clock, uint32_t prescaler,
        uint32_t reload, uint32_t value);

/**
 * @brief  Number of pulses counted on an IRQ line: edges of connected pin selected
 *         by the trigger or value set by board (e.g. tachometer).
 *
 * @param  irq          IRQ controller number (IRQ driver major, board script name "IRQ:<major>")
 * @param  line         IRQ line number (IRQ driver minor)
 * @param  count        number of pulses counted on the line
 *
 * @return 0 on success, -1 if controller or line does not exist.
 */
extern int _host_board_irq_counter(int irq, int line, uint32_t *count);

/**
 * @brief  Trigger of an IRQ line: edges of the connected pin that are counted.
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  falling      falling edge is counted
 * @param  rising       rising edge is counted
 */
extern void _host_board_irq_configure(int irq, int line, bool falling, bool rising);

/**
 * @brief  Port of the pin connected to an IRQ line selected by system (driver
 *         interface), it is used instead of the pin connected by board script.
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  port         port index, -1: pin connected by board script
 *
 * @return 0 on success, -1 if controller, line or port does not exist.
 */
extern int _host_board_irq_connect(int irq, int line, int port);

/**
 * @brief  Software trigger of an IRQ line (counted when the line is enabled).
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 */
extern void _host_board_irq_trigger(int irq, int line);

/**
 * @brief  I2C master: START or repeated START condition.
 *
 * @param  bus          bus index (I2C driver major, board script name "I2C:<major>")
 *
 * @return _HOST_BOARD_I2C_ACK or _HOST_BOARD_I2C_ERROR.
 */
extern int _host_board_i2c_start(int bus);

/**
 * @brief  I2C master: send device address.
 *
 * @param  bus          bus index (I2C driver major, board script name "I2C:<major>")
 * @param  address      7-bit address or 10-bit address with _HOST_BOARD_I2C_ADDR_10BIT flag
 * @param  read         true: read transfer, false: write transfer
 *
 * @return _HOST_BOARD_I2C_ACK, _HOST_BOARD_I2C_NACK or _HOST_BOARD_I2C_ERROR.
 */
extern int _host_board_i2c_address(int bus, uint16_t address, bool read);

/**
 * @brief  I2C master: transmit bytes to selected device.
 *
 * @param  bus          bus index (I2C driver major, board script name "I2C:<major>")
 * @param  src          data
 * @param  count        number of bytes
 * @param  written      number of acknowledged bytes
 *
 * @return _HOST_BOARD_I2C_ACK, _HOST_BOARD_I2C_NACK or _HOST_BOARD_I2C_ERROR.
 */
extern int _host_board_i2c_write(int bus, const uint8_t *src, size_t count, size_t *written);

/**
 * @brief  I2C master: receive bytes from selected device.
 *
 * @param  bus          bus index (I2C driver major, board script name "I2C:<major>")
 * @param  dst          data destination
 * @param  count        number of bytes
 *
 * @return _HOST_BOARD_I2C_ACK, _HOST_BOARD_I2C_NACK or _HOST_BOARD_I2C_ERROR.
 */
extern int _host_board_i2c_read(int bus, uint8_t *dst, size_t count);

/**
 * @brief  I2C master: STOP condition.
 *
 * @param  bus          bus index (I2C driver major, board script name "I2C:<major>")
 */
extern void _host_board_i2c_stop(int bus);

/**
 * @brief  SPI master: full duplex transfer. Devices are selected by CS pins
 *         (GPIO events sent before transfer).
 *
 * @param  bus          bus index (SPI driver major, board script name "SPI:<major>")
 * @param  tx           data to transmit (NULL: fill byte is transmitted)
 * @param  rx           received data (can be NULL)
 * @param  count        number of bytes
 * @param  fill         byte transmitted when tx is NULL
 * @param  flags        SPI mode and bit order (_HOST_BOARD_SPI_*)
 *
 * @return 0 on success, -1 on error (board does not respond).
 */
extern int _host_board_spi_transfer(int bus, const uint8_t *tx, uint8_t *rx, size_t count, uint8_t fill,
                                    unsigned flags);

/**
 * @brief  Check if camera model is attached by board script to the camera
 *         interface (dci.attach()).
 *
 * @param  dci          camera interface index (DCI driver major, board script name "DCI:<major>")
 *
 * @return true if camera model is attached.
 */
extern bool _host_board_dci_attached(int dci);

/**
 * @brief  Camera interface: capture frame of the camera model (the model
 *         returns the frame, e.g. the image of the configured resolution and
 *         pixel format).
 *
 * @param  dci          camera interface index (DCI driver major, board script name "DCI:<major>")
 * @param  buf          buffer of the frame
 * @param  size         buffer size (longer frame is truncated)
 * @param  len          length of the frame of the model (greater than size: frame is truncated)
 *
 * @return 0 on success, -1 when the model does not return a frame (or board does not respond).
 */
extern int _host_board_dci_capture(int dci, void *buf, size_t size, size_t *len);

/**
 * @brief  Allow connection of UART to board model (uart.attach() of board
 *         script). Called before _host_board_init() for UARTs that are not
 *         connected to the terminal, PTY or host serial port.
 *
 * @param  port         UART index (UART driver major: /dev/ttyS<n>, board script name "UART:<n>")
 * @param  allowed      true: board model can be connected
 */
extern void _host_board_uart_allow(int port, bool allowed);

/**
 * @brief  Check if UART is connected to board model.
 *
 * @param  port         UART index
 *
 * @return true if board model is attached to UART.
 */
extern bool _host_board_uart_attached(int port);

/**
 * @brief  UART configuration changed by system (model is notified).
 *
 * @param  port         UART index
 * @param  baud         baud rate
 * @param  parity       0: none, 1: odd, 2: even
 * @param  stop_bits    1 or 2
 *
 * @return 0 on success, otherwise errno value.
 */
extern int _host_board_uart_configure(int port, uint32_t baud, int parity, int stop_bits);

/**
 * @brief  UART: data received by system (sent by board model). With
 *         transmission timing bytes are available at time of their reception
 *         (baud rate).
 *
 * @param  port         UART index
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Number of read bytes (0: no data).
 */
extern int _host_board_uart_read(int port, void *buf, size_t len);

/**
 * @brief  UART: data transmitted by system (received by board model). With
 *         transmission timing bytes are accepted at baud rate (0: transmitter
 *         busy, the system tries again).
 *
 * @param  port         UART index
 * @param  buf          data
 * @param  len          number of bytes
 *
 * @return Number of accepted bytes.
 */
extern int _host_board_uart_write(int port, const void *buf, size_t len);

/**
 * @brief  Check if Ethernet model is attached by board script (eth.attach()).
 *         Models, the system and host TAP interface are connected as hub: each
 *         frame is delivered to all other parts.
 *
 * @return true if Ethernet model is attached.
 */
extern bool _host_board_eth_attached(void);

/**
 * @brief  Ethernet: frame of the network (sent by system or received by host
 *         TAP interface) is delivered to models (frame is copied).
 *
 * @param  frame        frame (without FCS)
 * @param  len          frame length
 */
extern void _host_board_eth_input(const void *frame, size_t len);

/**
 * @brief  Ethernet: frame sent by models to the network.
 *
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Frame length (0: no frame).
 */
extern int _host_board_eth_output(void *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* _HOST_BOARD_H_ */
/*==============================================================================
  End of file
==============================================================================*/
