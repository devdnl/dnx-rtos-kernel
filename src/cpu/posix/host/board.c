/*==============================================================================
@file    board.c

@author  Daniel Zorychta

@brief   Board model of the POSIX simulator. The board (hardware connected to
         the microcontroller) is described by a Lua script selected by the
         simulator option --board. The script is executed in a separate host
         thread that owns the Lua state; events of the system (e.g. GPIO
         output changes) are queued and handled in this thread. Bus
         transfers (I2C, SPI) are synchronous requests: the caller waits until
         the board thread handles the request.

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
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>

#include "lua/lua.h"
#include "lua/lauxlib.h"
#include "lua/lualib.h"

#include "board.h"
#include "board_gfx.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define GPIO_PORTS      26  /* PA..PZ */
#define ADC_COUNT       4   /* ADC:0..ADC:3 */
#define ADC_CHANNELS    18  /* 0..15, 16: temperature sensor, 17: internal reference */
#define PWM_COUNT       14  /* PWM:0..PWM:13 */
#define PWM_CHANNELS    4
#define IRQ_COUNT       1   /* IRQ:0 */
#define IRQ_LINES       16  /* EXTI lines 0..15 */
#define GPIO_PINS       32
#define EVENT_QUEUE_LEN 1024
#define I2C_BUSES       16
#define SPI_BUSES       16
#define DCI_COUNT       4   /* DCI:0..DCI:3 (camera interfaces) */
#define REQUEST_TIMEOUT 5000 /* ms */
#define PANEL_LINE_MAX  4096 /* max length of panel message */
#define PANEL_SEND_TMO  1000 /* ms */
#define LCD_REFRESH_MS  50   /* period of LCD refresh (changed lines are sent) */
#define LCD_MAX         8    /* max number of LCDs (LTDC driver and board models) */
#define LCD_ID_LEN      32   /* max length of LCD id (with terminating zero) */
#define LCD_SIZE_MAX    4096 /* max width and height of LCD of board model */
#define LCD_FORMATS     8
#define LCD_METATABLE   "board.lcd"
#define UART_PORTS      _HOST_BOARD_UART_PORTS
#define UART_FIFO_SIZE  4096 /* bytes waiting for reception (both directions) */
#define UART_TX_WINDOW  10.0 /* ms: transmitter accepts bytes sent in this time (driver polls UART) */
#define UART_OVERRUN_MS 200.0 /* ms: received byte not read by system in this time is lost */
#define ETH_FRAME_MAX   1514  /* Ethernet frame without FCS */
#define ETH_QUEUE_LEN   256   /* frames waiting for models or for the network */

/*==============================================================================
  Local object types
==============================================================================*/
typedef enum {
        EVENT__GPIO_OUTPUT,
        EVENT__PANEL_CONNECT,
        EVENT__PANEL_MESSAGE,
        EVENT__PANEL_DISCONNECT,
        EVENT__UART_CONFIG,
        EVENT__PWM_OUTPUT,
} event_type_t;

/* settings of PWM channel */
typedef struct {
        bool enabled;
        uint32_t clock;     /* timer clock [Hz] */
        uint32_t prescaler; /* 1..65536 */
        uint32_t reload;
        uint32_t value;
} pwm_channel_t;

/* IRQ line (EXTI) */
typedef struct {
        uint32_t counter; /* pulses counted on line */
        int port;         /* port of connected pin (pin number = line number) + 1, 0: not connected */
        int sys_port;     /* port selected by system + 1 (driver interface), 0: not selected */
        bool falling;     /* edges counted on line, none: line is disabled */
        bool rising;
} irq_line_t;

typedef struct {
        event_type_t type;
        int port;
        uint32_t state;
        uint32_t changed;
        char *text;             /* panel message (allocated) */
        int channel;            /* PWM channel */
        pwm_channel_t pwm;      /* settings of PWM channel */
} event_t;

typedef enum {
        REQUEST__I2C_START,
        REQUEST__I2C_ADDRESS,
        REQUEST__I2C_WRITE,
        REQUEST__I2C_READ,
        REQUEST__I2C_STOP,
        REQUEST__SPI_TRANSFER,
        REQUEST__DCI_CAPTURE,
        REQUEST__GPIO_SYNC,     /* wait until queued events are handled */
} request_type_t;

/* synchronous request (caller waits for result) */
typedef struct {
        bool pending;           /* request waits for result */
        bool taken;             /* request is handled by board thread */
        uint32_t seq;           /* request number */
        request_type_t type;
        int bus;
        int address;
        bool read;
        const uint8_t *src;
        uint8_t *dst;
        size_t len;
        uint8_t fill;
        unsigned flags;
        int result;
        size_t done;
} request_t;

/* LCD shown by the panel: LTDC driver (slot 0, id "ltdc") or board model */
typedef struct {
        char id[LCD_ID_LEN];      /* empty: slot was never used */
        bool used;                /* slot is allocated */
        const uint8_t *fb;        /* framebuffer (NULL: LCD is not active) */
        uint8_t *own;             /* framebuffer of board model (allocated) */
        uint16_t width;
        uint16_t height;
        int format;
        uint8_t bg[3];
        unsigned version;         /* changed by attach, enable, release */

        /* used only by LCD thread */
        uint8_t *shadow;          /* copy of sent framebuffer */
        size_t shadow_size;
        char *enc;                /* base64 buffer */
        unsigned sent_version;
        bool sent_empty;
} lcd_t;

/* LCD object of board script (userdata) */
typedef struct {
        int slot;
} lcd_ref_t;

/* bytes with time of their reception */
typedef struct {
        uint8_t data[UART_FIFO_SIZE];
        double at[UART_FIFO_SIZE];
        size_t head;
        size_t tail;
} uart_fifo_t;

/* UART connected to board model */
typedef struct {
        bool allowed;             /* host allows connection of model */
        bool attached;            /* model is attached */
        bool timing;              /* transmission time of characters */
        uint32_t baud;
        int parity;               /* 0: none, 1: odd, 2: even */
        int stop_bits;
        double char_ms;           /* time of one character */
        double rx_line;           /* time when the last byte sent by model is received */
        double tx_line;           /* time when the last byte sent by system is transmitted */
        uart_fifo_t rx;           /* model -> system */
        uart_fifo_t tx;           /* system -> model */
        size_t overrun;           /* bytes not read by system (lost) */
        bool overrun_reported;    /* overrun reported (until system reads data) */
} uart_port_t;

/* Ethernet frame */
typedef struct {
        uint16_t len;
        uint8_t data[ETH_FRAME_MAX];
} eth_frame_t;

/* queue of Ethernet frames */
typedef struct {
        eth_frame_t frame[ETH_QUEUE_LEN];
        size_t head;
        size_t tail;
        size_t lost;              /* frames lost (queue full), reported by board thread */
} eth_queue_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void *board_thread(void *arg);
static void handle_dci_request(const request_t *req);
static int request(request_t *req);

/*==============================================================================
  Local objects
==============================================================================*/
static struct {
        pthread_t thread;
        pthread_mutex_t mtx;
        pthread_cond_t cond;
        lua_State *L;
        const char *script;
        struct timespec t0;

        event_t queue[EVENT_QUEUE_LEN];
        size_t head;
        size_t tail;
        size_t lost;
        uint32_t gpio_queued;             /* number of queued GPIO events */
        uint32_t gpio_handled;            /* number of GPIO events handled by models */

        uint32_t out_state[GPIO_PORTS];   /* output state of the system */
        uint32_t drive_mask[GPIO_PORTS];  /* pins driven by board */
        uint32_t drive_level[GPIO_PORTS]; /* levels of driven pins */
        uint32_t adc_uv[ADC_COUNT][ADC_CHANNELS]; /* voltages of ADC channels [uV] */
        pwm_channel_t pwm[PWM_COUNT][PWM_CHANNELS]; /* current settings of PWM channels */
        irq_line_t irq[IRQ_COUNT][IRQ_LINES];       /* IRQ lines */
        bool dci_attached[DCI_COUNT];     /* camera models attached to camera interfaces */

        pthread_mutex_t req_mtx;          /* one request at a time */
        pthread_cond_t req_cond;          /* request finished */
        request_t req;

        int ref_next_timeout;
        int ref_run_timers;
        int ref_gpio_event;
        int ref_i2c_request;
        int ref_spi_request;
        int ref_dci_request;
        int ref_run_exit;
        int ref_panel_event;
        int ref_uart_event;
        int ref_eth_event;
        int ref_pwm_event;

        pthread_mutex_t uart_mtx;         /* UART ports */
        uart_port_t uart[UART_PORTS];
        bool uart_kick;                   /* board thread: new data for model */

        pthread_mutex_t eth_mtx;          /* Ethernet queues */
        bool eth_attached;                /* Ethernet model is attached */
        eth_queue_t eth_in;               /* network (system, TAP) -> models */
        eth_queue_t eth_out;              /* models -> network */
        bool eth_kick;                    /* board thread: new frame for models */

        const char *panel_path;           /* panel socket path (NULL: no panel) */
        pthread_t panel_thread;
        int panel_listen;                 /* listening socket */
        int panel_client;                 /* connected panel (-1: none) */
        unsigned panel_conn;              /* number of panel connections */
        pthread_mutex_t panel_send_mtx;   /* messages are not mixed */
        bool panel_started;

        struct {
                pthread_mutex_t mtx;
                pthread_t thread;
                lcd_t slot[LCD_MAX];      /* slot 0: LTDC driver */
        } lcd;

        bool init_done;
        int init_result;
        bool running;
        bool stop;
        bool exit_done;

        /* work of board thread and its start (diagnostics of request timeout) */
        const char *volatile phase;
        volatile double phase_t;
} board = {
        .mtx = PTHREAD_MUTEX_INITIALIZER,
        .cond = PTHREAD_COND_INITIALIZER,
        .req_mtx = PTHREAD_MUTEX_INITIALIZER,
        .req_cond = PTHREAD_COND_INITIALIZER,
        .panel_listen = -1,
        .panel_client = -1,
        .panel_send_mtx = PTHREAD_MUTEX_INITIALIZER,
        .uart_mtx = PTHREAD_MUTEX_INITIALIZER,
        .eth_mtx = PTHREAD_MUTEX_INITIALIZER,
        .lcd = {.mtx = PTHREAD_MUTEX_INITIALIZER, .slot = {[0] = {.id = "ltdc", .used = true}}},
};

/* pixel formats (the same order as in the LTDC driver) */
static const char *const LCD_FORMAT[LCD_FORMATS + 1] = {"argb8888", "rgb888", "rgb565", "argb1555",
                                                        "argb4444", "l8",     "al44",   "al88", NULL};
static const uint8_t LCD_PIXEL_SIZE[LCD_FORMATS] = {4, 3, 2, 2, 2, 1, 1, 2};

/*
 * Board API implemented in Lua. The chunk gets the table of primitives
 * implemented in C and returns functions called by the board thread.
 */
static const char PRELUDE[] =
        "local B = ...\n"
        "\n"
        "-- log -------------------------------------------------------------------\n"
        "local function tostr(...)\n"
        "    local t = {}\n"
        "    for i = 1, select('#', ...) do t[i] = tostring((select(i, ...))) end\n"
        "    return table.concat(t, '\\t')\n"
        "end\n"
        "print = function(...) B.log(tostr(...)) end\n"
        "\n"
        "-- call user function, error is printed (other handlers are called)\n"
        "local function call(fn, ...)\n"
        "    local ok, err = xpcall(fn, debug.traceback, ...)\n"
        "    if not ok then print(err) end\n"
        "end\n"
        "\n"
        "-- host ------------------------------------------------------------------\n"
        "host = {}\n"
        "host.time_ms = B.time_ms\n"
        "host.log = print\n"
        "host.script = B.SCRIPT\n"
        "host.dir = string.match(B.SCRIPT, '^(.*)/[^/]*$') or '.'\n"
        "\n"
        "local timers = {}\n"
        "\n"
        "-- call fn after ms (periodic: every ms), returns timer object with stop()\n"
        "function host.timer(ms, fn, periodic)\n"
        "    assert(type(ms) == 'number' and ms >= 0, 'host.timer: invalid time')\n"
        "    assert(type(fn) == 'function', 'host.timer: function expected')\n"
        "    local t = {due = B.time_ms() + ms, period = periodic and math.max(ms, 1) or nil,\n"
        "               fn = fn, active = true}\n"
        "    function t:stop() self.active = false end\n"
        "    timers[#timers + 1] = t\n"
        "    return t\n"
        "end\n"
        "\n"
        "local exit_handlers = {}\n"
        "\n"
        "-- call fn() at simulator exit or restart (e.g. save state of model)\n"
        "function host.on_exit(fn)\n"
        "    assert(type(fn) == 'function', 'host.on_exit: function expected')\n"
        "    table.insert(exit_handlers, fn)\n"
        "end\n"
        "\n"
        "local function run_exit()\n"
        "    for _, fn in ipairs(exit_handlers) do call(fn) end\n"
        "end\n"
        "\n"
        "local function next_timeout()\n"
        "    local now, tmo = B.time_ms(), nil\n"
        "    for _, t in ipairs(timers) do\n"
        "        if t.active then\n"
        "            local d = math.max(t.due - now, 0)\n"
        "            if not tmo or d < tmo then tmo = d end\n"
        "        end\n"
        "    end\n"
        "    return tmo or -1\n"
        "end\n"
        "\n"
        "local function run_timers()\n"
        "    local now = B.time_ms()\n"
        "    for _, t in ipairs({table.unpack(timers)}) do\n"
        "        if t.active and t.due <= now then\n"
        "            if t.period then\n"
        "                t.due = t.due + t.period\n"
        "                if t.due <= now then t.due = now + t.period end\n"
        "            else\n"
        "                t.active = false\n"
        "            end\n"
        "            call(t.fn, t)\n"
        "        end\n"
        "    end\n"
        "    for i = #timers, 1, -1 do\n"
        "        if not timers[i].active then table.remove(timers, i) end\n"
        "    end\n"
        "end\n"
        "\n"
        "-- gpio ------------------------------------------------------------------\n"
        "gpio = {}\n"
        "\n"
        "local handlers = {}\n"
        "\n"
        "-- pin name in STM32 style: PA0 (port A, pin 0) .. PZ31\n"
        "local function pin(name)\n"
        "    local p, n = string.match(tostring(name), '^P(%u)(%d+)$')\n"
        "    n = tonumber(n)\n"
        "    if not p or n > 31 then error('invalid pin name: ' .. tostring(name), 3) end\n"
        "    return p:byte() - 65, n\n"
        "end\n"
        "\n"
        "local function level(v)\n"
        "    if type(v) == 'number' then return v ~= 0 end\n"
        "    return v and true or false\n"
        "end\n"
        "\n"
        "-- observers of pin level seen by the system (panel)\n"
        "local watchers = {}\n"
        "\n"
        "local function watch_pin(p, n, fn)\n"
        "    local key = p * 32 + n\n"
        "    watchers[key] = watchers[key] or {}\n"
        "    table.insert(watchers[key], fn)\n"
        "end\n"
        "\n"
        "local function notify(p, n)\n"
        "    local list = watchers[p * 32 + n]\n"
        "    if list then\n"
        "        local v = B.level(p, n)\n"
        "        for _, fn in ipairs(list) do call(fn, v) end\n"
        "    end\n"
        "end\n"
        "\n"
        "-- drive input pin of the system (true/1: high, false/0: low)\n"
        "function gpio.set(name, v) local p, n = pin(name); B.drive(p, n, level(v)); notify(p, n) end\n"
        "\n"
        "-- stop driving pin (system sees its own output state)\n"
        "function gpio.release(name) local p, n = pin(name); B.drive(p, n, nil); notify(p, n) end\n"
        "\n"
        "-- pin level seen by the system\n"
        "function gpio.get(name) local p, n = pin(name); return B.level(p, n) end\n"
        "\n"
        "-- call fn(level, name) when system changes output state of pin\n"
        "function gpio.on_change(name, fn)\n"
        "    assert(type(fn) == 'function', 'gpio.on_change: function expected')\n"
        "    local p, n = pin(name)\n"
        "    local key = p * 32 + n\n"
        "    handlers[key] = handlers[key] or {}\n"
        "    table.insert(handlers[key], {fn = fn, name = name})\n"
        "end\n"
        "\n"
        "-- connect system output to system input (wire), optionally inverted\n"
        "function gpio.connect(out_name, in_name, invert)\n"
        "    local function update(v)\n"
        "        if invert then v = not v end\n"
        "        gpio.set(in_name, v)\n"
        "    end\n"
        "    gpio.on_change(out_name, update)\n"
        "    update(gpio.get(out_name))\n"
        "end\n"
        "\n"
        "local function gpio_event(port, state, changed)\n"
        "    for n = 0, 31 do\n"
        "        if (changed >> n) & 1 == 1 then\n"
        "            local list = handlers[port * 32 + n]\n"
        "            if list then\n"
        "                local v = (state >> n) & 1 == 1\n"
        "                for _, h in ipairs(list) do call(h.fn, v, h.name) end\n"
        "            end\n"
        "            notify(port, n)\n"
        "        end\n"
        "    end\n"
        "end\n"
        "\n"
        "-- i2c -------------------------------------------------------------------\n"
        "i2c = {}\n"
        "\n"
        "local buses = {}\n"
        "\n"
        "-- peripheral name as in driver_init(): '<driver>:<major>', e.g. 'I2C:0'\n"
        "-- ('UART:1' is /dev/ttyS1), returns major of the driver\n"
        "local function major_of(driver, name, count, level)\n"
        "    local n = tonumber(string.match(tostring(name), '^' .. driver .. ':(%d+)$'))\n"
        "    if not n or n >= count then\n"
        "        error(string.format(\"invalid %s name: %s (expected '%s:<major>', major 0..%d)\",\n"
        "                            driver, tostring(name), driver, count - 1), level + 1)\n"
        "    end\n"
        "    return n\n"
        "end\n"
        "\n"
        "local function bus_index(name)\n"
        "    local n = major_of('I2C', name, B.I2C_BUSES, 3)   -- no tail call (error level)\n"
        "    return n\n"
        "end\n"
        "\n"
        "local function get_bus(idx)\n"
        "    local b = buses[idx]\n"
        "    if not b then\n"
        "        b = {devices = {}, active = {}}\n"
        "        buses[idx] = b\n"
        "    end\n"
        "    return b\n"
        "end\n"
        "\n"
        "local function addr_key(address, ten_bit, fn)\n"
        "    local max = ten_bit and 0x3FF or 0x7F\n"
        "    if math.type(address) ~= 'integer' or address < 0 or address > max then\n"
        "        error(fn .. ': invalid address: ' .. tostring(address), 3)\n"
        "    end\n"
        "    return ten_bit and (address | B.I2C_ADDR_10BIT) or address\n"
        "end\n"
        "\n"
        "-- attach device model to bus (7-bit address, 10-bit if ten_bit is true)\n"
        "function i2c.attach(bus, address, dev, ten_bit)\n"
        "    local b = get_bus(bus_index(bus))\n"
        "    local key = addr_key(address, ten_bit, 'i2c.attach')\n"
        "    if type(dev) ~= 'table' then error('i2c.attach: device table expected', 2) end\n"
        "    if b.devices[key] then\n"
        "        error(string.format('i2c.attach: address 0x%02X is used on %s', address, bus), 2)\n"
        "    end\n"
        "    b.devices[key] = dev\n"
        "    return dev\n"
        "end\n"
        "\n"
        "-- detach device from bus\n"
        "function i2c.detach(bus, address, ten_bit)\n"
        "    local b = get_bus(bus_index(bus))\n"
        "    b.devices[addr_key(address, ten_bit, 'i2c.detach')] = nil\n"
        "end\n"
        "\n"
        "-- device attached to bus address\n"
        "function i2c.device(bus, address, ten_bit)\n"
        "    local b = get_bus(bus_index(bus))\n"
        "    return b.devices[addr_key(address, ten_bit, 'i2c.device')]\n"
        "end\n"
        "\n"
        "-- call device method (error is printed and false is returned)\n"
        "local function dcall(dev, method, ...)\n"
        "    local fn = dev[method]\n"
        "    if fn == nil then return true, nil end\n"
        "    local ok, r = xpcall(fn, debug.traceback, dev, ...)\n"
        "    if not ok then print(r) end\n"
        "    return ok, r\n"
        "end\n"
        "\n"
        "local ACK, NACK = 0, 1\n"
        "\n"
        "local function i2c_request(op, idx, a, b)\n"
        "    local bus = get_bus(idx)\n"
        "\n"
        "    if op == 0 then -- START or repeated START\n"
        "        bus.sel = nil\n"
        "        return ACK\n"
        "\n"
        "    elseif op == 1 then -- address: a = address key, b = read\n"
        "        bus.sel = nil\n"
        "        local dev = bus.devices[a]\n"
        "        if not dev then return NACK end\n"
        "        local ok, r = dcall(dev, 'select', b)\n"
        "        if not ok or r == false then return NACK end\n"
        "        bus.sel, bus.read = dev, b\n"
        "        local found = false\n"
        "        for _, d in ipairs(bus.active) do if d == dev then found = true end end\n"
        "        if not found then table.insert(bus.active, dev) end\n"
        "        return ACK\n"
        "\n"
        "    elseif op == 2 then -- write: a = data, returns status, number of acknowledged bytes\n"
        "        local dev = bus.sel\n"
        "        if not dev or bus.read then return NACK, 0 end\n"
        "        for i = 1, #a do\n"
        "            local ok, r = dcall(dev, 'write', a:byte(i))\n"
        "            if not ok or r == false then return NACK, i - 1 end\n"
        "        end\n"
        "        return ACK, #a\n"
        "\n"
        "    elseif op == 3 then -- read: a = count, returns status, data\n"
        "        local dev = bus.sel\n"
        "        if not dev or not bus.read then return NACK, '' end\n"
        "        local t = {}\n"
        "        for i = 1, a do\n"
        "            local ok, r = dcall(dev, 'read', i == a)\n"
        "            r = ok and math.tointeger(r) or 0xFF\n"
        "            t[i] = string.char(r & 0xFF)\n"
        "        end\n"
        "        return ACK, table.concat(t)\n"
        "\n"
        "    elseif op == 4 then -- STOP\n"
        "        bus.sel = nil\n"
        "        local list = bus.active\n"
        "        bus.active = {}\n"
        "        for _, dev in ipairs(list) do dcall(dev, 'stop') end\n"
        "        return ACK\n"
        "    end\n"
        "end\n"
        "\n"
        "-- bus on GPIO pins of the system (I2C master generated by software): devices\n"
        "-- attached to the bus are connected to open drain pins. Returned table b:\n"
        "-- b.stretch (ms): SCL is held low after the address byte (clock stretching),\n"
        "-- b.errors: number of incorrect conditions (STOP or START inside a byte).\n"
        "function i2c.connect(bus_name, scl, sda)\n"
        "    local idx = bus_index(bus_name)\n"
        "    local bus = get_bus(idx)\n"
        "    pin(scl)\n"
        "    pin(sda)\n"
        "    local b = {stretch = 0, errors = 0}\n"
        "    local m_scl, m_sda = gpio.get(scl), gpio.get(sda) -- levels of master\n"
        "    local hold = false      -- SCL is held low by device\n"
        "    local out = true        -- level of SDA driven by device\n"
        "    local state = 'idle'    -- idle, address, address2, write, read, ack, nack (not selected)\n"
        "    local n, v, ack, nxt, addr10 = 0, 0, false, nil, nil\n"
        "\n"
        "    local function sda_out(level)\n"
        "        if level ~= out then\n"
        "            out = level\n"
        "            if level then gpio.release(sda) else gpio.set(sda, false) end\n"
        "        end\n"
        "    end\n"
        "\n"
        "    local function ten_bit_device(hi)\n"
        "        for key in pairs(bus.devices) do\n"
        "            if key & B.I2C_ADDR_10BIT ~= 0 and (key >> 8) & 3 == hi then return true end\n"
        "        end\n"
        "        return false\n"
        "    end\n"
        "\n"
        "    local function select(key, read)\n"
        "        return i2c_request(1, idx, key, read) == ACK\n"
        "    end\n"
        "\n"
        "    -- byte received from master, returns ACK (true) and the next state\n"
        "    local function received()\n"
        "        if state == 'address' then\n"
        "            local read = v & 1 == 1\n"
        "            if v & 0xF8 == 0xF0 then\n"
        "                local hi = (v >> 1) & 3\n"
        "                if not read then\n"
        "                    addr10 = hi << 8\n"
        "                    return ten_bit_device(hi), 'address2'\n"
        "                end\n"
        "                local a = addr10 and addr10 >> 8 == hi and addr10\n"
        "                return a and select(a | B.I2C_ADDR_10BIT, true) or false, 'read'\n"
        "            end\n"
        "            addr10 = nil\n"
        "            return select(v >> 1, read), read and 'read' or 'write'\n"
        "        elseif state == 'address2' then\n"
        "            addr10 = addr10 | v\n"
        "            return select(addr10 | B.I2C_ADDR_10BIT, false), 'write'\n"
        "        end\n"
        "        return i2c_request(2, idx, string.char(v)) == ACK, 'write'\n"
        "    end\n"
        "\n"
        "    local function next_read_byte()\n"
        "        local ok, r = dcall(bus.sel, 'read', false)\n"
        "        v = (ok and math.tointeger(r) or 0xFF) & 0xFF\n"
        "    end\n"
        "\n"
        "    local function scl_rise()\n"
        "        if state == 'idle' or state == 'nack' then return end\n"
        "        n = n + 1\n"
        "        if state == 'read' then\n"
        "            if n == 9 then ack = not m_sda end\n"
        "        elseif n <= 8 then\n"
        "            v = ((v << 1) | (m_sda and 1 or 0)) & 0xFF\n"
        "        end\n"
        "    end\n"
        "\n"
        "    local function scl_fall()\n"
        "        if state == 'idle' or state == 'nack' then return end\n"
        "        if n == 8 then\n"
        "            if state == 'read' then\n"
        "                sda_out(true)   -- ACK of master\n"
        "            else\n"
        "                local address = state == 'address'\n"
        "                ack, nxt = received()\n"
        "                sda_out(not ack)\n"
        "                if address and ack and b.stretch > 0 then\n"
        "                    hold = true\n"
        "                    gpio.set(scl, false)\n"
        "                    host.timer(b.stretch, function()\n"
        "                        hold = false\n"
        "                        gpio.release(scl)\n"
        "                        if m_scl then scl_rise() end\n"
        "                    end)\n"
        "                end\n"
        "            end\n"
        "            return\n"
        "        elseif n == 9 then\n"
        "            n = 0\n"
        "            if state ~= 'read' then\n"
        "                state = ack and nxt or 'nack'\n"
        "                if state ~= 'read' then\n"
        "                    v = 0\n"
        "                    sda_out(true)\n"
        "                    return\n"
        "                end\n"
        "            elseif not ack then\n"
        "                state = 'nack'\n"
        "                sda_out(true)\n"
        "                return\n"
        "            end\n"
        "            next_read_byte()\n"
        "        end\n"
        "        if state == 'read' then sda_out((v >> (7 - n)) & 1 == 1) end\n"
        "    end\n"
        "\n"
        "    gpio.on_change(scl, function(level)\n"
        "        m_scl = level\n"
        "        if hold then return end\n"
        "        if level then scl_rise() else scl_fall() end\n"
        "    end)\n"
        "\n"
        "    gpio.on_change(sda, function(level)\n"
        "        m_sda = level\n"
        "        if m_scl and not hold and out then\n"
        "            -- rise of SCL before the condition is counted as a bit\n"
        "            if state ~= 'idle' and state ~= 'nack' and n ~= 1 then b.errors = b.errors + 1 end\n"
        "            if level then\n"
        "                state = 'idle'\n"
        "                i2c_request(4, idx)\n"
        "            else\n"
        "                state = 'address'\n"
        "                i2c_request(0, idx)\n"
        "            end\n"
        "            n, v = 0, 0\n"
        "        end\n"
        "    end)\n"
        "\n"
        "    -- device interrupted in the middle of read: SDA is held low for the given\n"
        "    -- number of SCL pulses\n"
        "    function b.hang(pulses)\n"
        "        state = 'idle'\n"
        "        gpio.set(sda, false)\n"
        "        out = false\n"
        "        local cnt = 0\n"
        "        gpio.on_change(scl, function(level)\n"
        "            if cnt < pulses and not level then\n"
        "                cnt = cnt + 1\n"
        "                if cnt == pulses then\n"
        "                    gpio.release(sda)\n"
        "                    out = true\n"
        "                end\n"
        "            end\n"
        "        end)\n"
        "    end\n"
        "\n"
        "    return b\n"
        "end\n"
        "\n"
        "-- spi -------------------------------------------------------------------\n"
        "spi = {}\n"
        "\n"
        "local spi_buses = {}\n"
        "\n"
        "local function spi_bus_index(name)\n"
        "    local n = major_of('SPI', name, B.SPI_BUSES, 3)   -- no tail call (error level)\n"
        "    return n\n"
        "end\n"
        "\n"
        "-- bit reverse table (LSB first transfers)\n"
        "local REV = {}\n"
        "for v = 0, 255 do\n"
        "    local r = 0\n"
        "    for b = 0, 7 do if (v >> b) & 1 == 1 then r = r | (1 << (7 - b)) end end\n"
        "    REV[v] = r\n"
        "end\n"
        "\n"
        "-- attach device model to bus, device is selected by CS pin (nil: always\n"
        "-- selected), CS is active low (opts.cs_active_high: active high)\n"
        "function spi.attach(bus, cs, dev, opts)\n"
        "    local idx = spi_bus_index(bus)\n"
        "    if type(dev) ~= 'table' then error('spi.attach: device table expected', 2) end\n"
        "    if cs ~= nil then pin(cs) end\n"
        "    spi_buses[idx] = spi_buses[idx] or {}\n"
        "    local e = {dev = dev, cs = cs, active = (opts and opts.cs_active_high) and true or false}\n"
        "    if cs then\n"
        "        e.selected = gpio.get(cs) == e.active\n"
        "        gpio.on_change(cs, function(level)\n"
        "            local sel = level == e.active\n"
        "            if sel ~= e.selected then\n"
        "                e.selected = sel\n"
        "                dcall(dev, sel and 'select' or 'deselect')\n"
        "                for _, fn in ipairs(spi_buses[idx].on_select or {}) do call(fn, e) end\n"
        "            end\n"
        "        end)\n"
        "    else\n"
        "        e.selected = true\n"
        "    end\n"
        "    table.insert(spi_buses[idx], e)\n"
        "    return dev\n"
        "end\n"
        "\n"
        "-- character map of bit reversed bytes (LSB first transfers of block models)\n"
        "local REVC = {}\n"
        "for v = 0, 255 do REVC[string.char(v)] = string.char(REV[v]) end\n"
        "\n"
        "-- transfer of one device by dev:transfer(byte), byte by byte\n"
        "local function exchange_bytes(e, data)\n"
        "    local dev, fn, rev = e.dev, e.dev.transfer, e.rev\n"
        "    local out, t, char = {}, {}, string.char\n"
        "    local n = #data\n"
        "    for k = 1, n, 4096 do\n"
        "        local m = math.min(4096, n - k + 1)\n"
        "        for i = 1, m do\n"
        "            local tx = data:byte(k + i - 1)\n"
        "            local v = fn and math.tointeger(fn(dev, rev and REV[tx] or tx)) or 0xFF\n"
        "            v = v & 0xFF\n"
        "            t[i] = rev and REV[v] or v\n"
        "        end\n"
        "        out[#out + 1] = char(table.unpack(t, 1, m))\n"
        "    end\n"
        "    return table.concat(out)\n"
        "end\n"
        "\n"
        "-- transfer of one device: dev:transfer_block(data) gets the whole transfer\n"
        "-- (nil: transfer is done by dev:transfer(byte)), missing bytes are 0xFF\n"
        "local function exchange_device(e, data)\n"
        "    local fn = e.dev.transfer_block\n"
        "    if fn then\n"
        "        local r = fn(e.dev, e.rev and (data:gsub('.', REVC)) or data)\n"
        "        if r ~= nil then\n"
        "            r = type(r) == 'string' and r or ''\n"
        "            if #r < #data then\n"
        "                r = r .. string.rep('\\xFF', #data - #r)\n"
        "            elseif #r > #data then\n"
        "                r = r:sub(1, #data)\n"
        "            end\n"
        "            return e.rev and (r:gsub('.', REVC)) or r\n"
        "        end\n"
        "    end\n"
        "    return exchange_bytes(e, data)\n"
        "end\n"
        "\n"
        "-- exchange data with selected devices (one protected call for transfer),\n"
        "-- data received from more devices are combined by AND (bus conflict)\n"
        "local function spi_exchange(sel, data)\n"
        "    local res = exchange_device(sel[1], data)\n"
        "    for j = 2, #sel do\n"
        "        local r, out = exchange_device(sel[j], data), {}\n"
        "        for i = 1, #data do\n"
        "            out[i] = string.char(res:byte(i) & r:byte(i))\n"
        "        end\n"
        "        res = table.concat(out)\n"
        "    end\n"
        "    return res\n"
        "end\n"
        "\n"
        "-- full duplex transfer: data sent by system, returns data received by system\n"
        "local function spi_request(idx, data, flags)\n"
        "    local mode, lsb = flags & 3, (flags & B.SPI_LSB_FIRST) ~= 0\n"
        "    local sel = {}\n"
        "    for _, e in ipairs(spi_buses[idx] or {}) do\n"
        "        if e.selected then\n"
        "            local m = e.dev.mode\n"
        "            if m ~= nil and m ~= mode and not (type(m) == 'table' and m[mode]) then\n"
        "                if e.warned ~= mode then\n"
        "                    e.warned = mode\n"
        "                    print(string.format('SPI:%d: device does not support mode %d: no response',\n"
        "                                        idx, mode))\n"
        "                end\n"
        "            else\n"
        "                e.rev = (e.dev.lsb_first and true or false) ~= lsb\n"
        "                sel[#sel + 1] = e\n"
        "            end\n"
        "        end\n"
        "    end\n"
        "    if #sel == 0 then return string.rep('\\xFF', #data) end\n"
        "    local ok, res = xpcall(spi_exchange, debug.traceback, sel, data)\n"
        "    if not ok then\n"
        "        print(res)\n"
        "        return string.rep('\\xFF', #data)\n"
        "    end\n"
        "    return res\n"
        "end\n"
        "\n"
        "-- bus on GPIO pins of the system (SPI master generated by software): devices\n"
        "-- attached to the bus (spi.attach()) work bit by bit in their SPI mode\n"
        "-- (dev.mode, the first one of a set, default 0). A device sends a bit before it\n"
        "-- receives the byte, so its output must be known: dev:peek() returns the byte\n"
        "-- which will be sent (returned by the next dev:transfer()), nil or no method:\n"
        "-- 0xFF. pins: {sck = , mosi = , miso = } (mosi, miso: optional).\n"
        "function spi.connect(bus_name, pins)\n"
        "    local idx = spi_bus_index(bus_name)\n"
        "    spi_buses[idx] = spi_buses[idx] or {}\n"
        "    local bus = spi_buses[idx]\n"
        "    bus.on_select = bus.on_select or {}\n"
        "    pin(pins.sck)\n"
        "    local mosi = true\n"
        "    if pins.mosi then\n"
        "        mosi = gpio.get(pins.mosi)\n"
        "        gpio.on_change(pins.mosi, function(level) mosi = level end)\n"
        "    end\n"
        "    if pins.miso then gpio.set(pins.miso, true) end\n"
        "\n"
        "    local function mode(e)\n"
        "        local m = e.dev.mode\n"
        "        if type(m) == 'table' then\n"
        "            for i = 0, 3 do if m[i] then return i end end\n"
        "        end\n"
        "        return math.type(m) == 'integer' and m or 0\n"
        "    end\n"
        "\n"
        "    local function bit_of(e, n) return e.dev.lsb_first and n or 7 - n end\n"
        "\n"
        "    -- MISO: wired AND of selected devices, pull-up\n"
        "    local function drive()\n"
        "        if not pins.miso then return end\n"
        "        local level = true\n"
        "        for _, e in ipairs(bus) do\n"
        "            if e.selected and e.out == false then level = false end\n"
        "        end\n"
        "        gpio.set(pins.miso, level)\n"
        "    end\n"
        "\n"
        "    local function shift_out(e)\n"
        "        if e.n == 0 then\n"
        "            local ok, r = dcall(e.dev, 'peek')\n"
        "            e.tx = (ok and math.tointeger(r) or 0xFF) & 0xFF\n"
        "            e.rx = 0\n"
        "        end\n"
        "        e.out = (e.tx >> bit_of(e, e.n)) & 1 == 1\n"
        "    end\n"
        "\n"
        "    table.insert(bus.on_select, function(e)\n"
        "        e.n, e.out = 0, true\n"
        "        if e.selected then shift_out(e) end\n"
        "        drive()\n"
        "    end)\n"
        "\n"
        "    gpio.on_change(pins.sck, function(level)\n"
        "        for _, e in ipairs(bus) do\n"
        "            if e.selected then\n"
        "                if not e.n then e.n = 0; shift_out(e) end -- CS not used\n"
        "                local m = mode(e)\n"
        "                if level == (m == 0 or m == 3) then\n"
        "                    if mosi then e.rx = e.rx | (1 << bit_of(e, e.n)) end\n"
        "                    e.n = e.n + 1\n"
        "                    if e.n == 8 then\n"
        "                        e.n = 0\n"
        "                        local ok, r = dcall(e.dev, 'transfer', e.rx)\n"
        "                        r = ok and math.tointeger(r) or 0xFF\n"
        "                        if ok and r ~= e.tx and not e.peek_warned then\n"
        "                            e.peek_warned = true\n"
        "                            print(string.format('SPI:%d: byte of transfer() is not returned by peek()', idx))\n"
        "                        end\n"
        "                    end\n"
        "                else\n"
        "                    shift_out(e)\n"
        "                end\n"
        "            end\n"
        "        end\n"
        "        drive()\n"
        "    end)\n"
        "end\n"
        "\n"
        "-- dci -------------------------------------------------------------------\n"
        "dci = {}\n"
        "\n"
        "local dci_devs = {}\n"
        "\n"
        "-- 'DCI:<major>': camera interface (major of the DCI driver)\n"
        "local function dci_index(name)\n"
        "    local n = major_of('DCI', name, B.DCI_COUNT, 3)   -- no tail call (error level)\n"
        "    return n\n"
        "end\n"
        "\n"
        "-- attach camera model to camera interface: dev:capture(max_size) returns\n"
        "-- the frame (string of bytes, nil: no frame)\n"
        "function dci.attach(bus, dev)\n"
        "    local idx = dci_index(bus)\n"
        "    if type(dev) ~= 'table' then error('dci.attach: device table expected', 2) end\n"
        "    if dci_devs[idx] then error('dci.attach: ' .. bus .. ' is used', 2) end\n"
        "    dci_devs[idx] = dev\n"
        "    B.dci_attach(idx, true)\n"
        "    return dev\n"
        "end\n"
        "\n"
        "-- detach camera model from camera interface\n"
        "function dci.detach(bus)\n"
        "    local idx = dci_index(bus)\n"
        "    dci_devs[idx] = nil\n"
        "    B.dci_attach(idx, false)\n"
        "end\n"
        "\n"
        "-- camera model attached to camera interface\n"
        "function dci.device(bus) return dci_devs[dci_index(bus)] end\n"
        "\n"
        "-- frame of the camera model (nil: no frame, system reports timeout)\n"
        "local function dci_request(idx, max_size)\n"
        "    local dev = dci_devs[idx]\n"
        "    if not dev then return nil end\n"
        "    local ok, r = dcall(dev, 'capture', max_size)\n"
        "    if not ok or type(r) ~= 'string' then return nil end\n"
        "    return r\n"
        "end\n"
        "\n"
        "-- uart ------------------------------------------------------------------\n"
        "uart = {}\n"
        "\n"
        "local uart_devs = {}\n"
        "local uart_full = {}\n"
        "local PARITY = {[0] = 'none', 'odd', 'even'}\n"
        "\n"
        "-- 'UART:<major>': /dev/ttyS<major>, simulator option --uart <major>\n"
        "local function uart_index(name)\n"
        "    local n = major_of('UART', name, B.UART_PORTS, 3)   -- no tail call (error level)\n"
        "    return n\n"
        "end\n"
        "\n"
        "-- attach device model to UART: dev:receive(data) gets data sent by the system,\n"
        "-- dev:configure(cfg) the configuration set by the system; opts.timing = false:\n"
        "-- data is transferred immediately (default: transmission time of characters)\n"
        "function uart.attach(name, dev, opts)\n"
        "    local idx = uart_index(name)\n"
        "    if type(dev) ~= 'table' then error('uart.attach: device table expected', 2) end\n"
        "    local ok, err = B.uart_attach(idx, not (opts and opts.timing == false))\n"
        "    if not ok then error('uart.attach: ' .. tostring(name) .. ': ' .. err, 2) end\n"
        "    uart_devs[idx] = dev\n"
        "    return dev\n"
        "end\n"
        "\n"
        "-- UART can be attached (not connected by simulator option --uart, not used)\n"
        "function uart.available(name)\n"
        "    return B.uart_available(uart_index(name))\n"
        "end\n"
        "\n"
        "-- send data to the system, returns number of queued bytes\n"
        "function uart.send(name, data)\n"
        "    local idx = uart_index(name)\n"
        "    data = tostring(data)\n"
        "    local n = B.uart_send(idx, data)\n"
        "    if n < #data and not uart_full[idx] then\n"
        "        print(string.format('%s: model sends data faster than baud rate, buffer full, '\n"
        "                            .. 'data is lost', name))\n"
        "    end\n"
        "    if n < #data then uart_full[idx] = true elseif B.uart_pending(idx) == 0 then uart_full[idx] = false end\n"
        "    return n\n"
        "end\n"
        "\n"
        "-- configuration set by the system: {baud = , parity = 'none'|'odd'|'even', stop_bits = }\n"
        "function uart.config(name)\n"
        "    local baud, parity, stop = B.uart_config(uart_index(name))\n"
        "    return {baud = baud, parity = PARITY[parity] or 'none', stop_bits = stop}\n"
        "end\n"
        "\n"
        "-- number of bytes sent by model and not yet received by the system\n"
        "function uart.pending(name)\n"
        "    return B.uart_pending(uart_index(name))\n"
        "end\n"
        "\n"
        "-- UART event: 0 data sent by the system, 1 configuration changed\n"
        "local function uart_event(kind, idx, data)\n"
        "    local dev = uart_devs[idx]\n"
        "    if not dev then return end\n"
        "    if kind == 0 then\n"
        "        dcall(dev, 'receive', data)\n"
        "    else\n"
        "        dcall(dev, 'configure', uart.config('UART:' .. idx))\n"
        "    end\n"
        "end\n"
        "\n"
        "-- adc -------------------------------------------------------------------\n"
        "adc = {}\n"
        "\n"
        "local ADC_INTERNAL = {temp = 16, vref = 17}\n"
        "\n"
        "-- 'ADC:<major>', channel: number or 'temp', 'vref'\n"
        "local function adc_args(name, ch, fn)\n"
        "    local n = major_of('ADC', name, B.ADC_COUNT, 4)\n"
        "    local c = ADC_INTERNAL[ch] or ch\n"
        "    if math.type(c) ~= 'integer' or c < 0 or c >= B.ADC_CHANNELS then\n"
        "        error(fn .. ': invalid channel: ' .. tostring(ch), 3)\n"
        "    end\n"
        "    return n, c\n"
        "end\n"
        "\n"
        "-- voltage of channel [V] (read by the system at conversion)\n"
        "function adc.set(name, ch, volts)\n"
        "    local n, c = adc_args(name, ch, 'adc.set')\n"
        "    B.adc_set(n, c, math.floor(math.max(0, volts) * 1e6 + 0.5))\n"
        "end\n"
        "\n"
        "function adc.get(name, ch)\n"
        "    local n, c = adc_args(name, ch, 'adc.get')\n"
        "    return B.adc_get(n, c) / 1e6\n"
        "end\n"
        "\n"
        "-- temperature of chip: voltage of sensor 0.76 V at 25 C, 2.5 mV/C\n"
        "function adc.set_temperature(name, celsius)\n"
        "    adc.set(name, 'temp', 0.76 + 0.0025 * (celsius - 25))\n"
        "end\n"
        "\n"
        "-- pwm -------------------------------------------------------------------\n"
        "pwm = {}\n"
        "\n"
        "local pwm_handlers = {}\n"
        "\n"
        "-- 'PWM:<major>', channel number\n"
        "local function pwm_args(name, ch, fn)\n"
        "    local n = major_of('PWM', name, B.PWM_COUNT, 3)\n"
        "    if math.type(ch) ~= 'integer' or ch < 0 or ch >= B.PWM_CHANNELS then\n"
        "        error(fn .. ': invalid channel: ' .. tostring(ch), 3)\n"
        "    end\n"
        "    return n, ch\n"
        "end\n"
        "\n"
        "-- settings of channel (arguments: result of B.pwm_get()): frequency [Hz], duty 0..1,\n"
        "-- the timer does not count when reload is 0 (constant output level)\n"
        "local function pwm_state(enabled, clock, prescaler, reload, value)\n"
        "    local s = {enabled = enabled, frequency = 0, duty = 0,\n"
        "               value = value, reload = reload, prescaler = prescaler}\n"
        "    if enabled then\n"
        "        if reload > 0 then s.frequency = clock / prescaler / (reload + 1) end\n"
        "        s.duty = math.min(value / (reload + 1), 1)\n"
        "    end\n"
        "    return s\n"
        "end\n"
        "\n"
        "-- current settings of channel\n"
        "function pwm.get(name, ch)\n"
        "    local n, c = pwm_args(name, ch, 'pwm.get')\n"
        "    return pwm_state(B.pwm_get(n, c))\n"
        "end\n"
        "\n"
        "-- call fn(state, name, channel) when system changes settings of channel\n"
        "function pwm.on_change(name, ch, fn)\n"
        "    assert(type(fn) == 'function', 'pwm.on_change: function expected')\n"
        "    local n, c = pwm_args(name, ch, 'pwm.on_change')\n"
        "    local key = n * B.PWM_CHANNELS + c\n"
        "    pwm_handlers[key] = pwm_handlers[key] or {}\n"
        "    table.insert(pwm_handlers[key], {fn = fn, name = name})\n"
        "end\n"
        "\n"
        "local function pwm_event(n, ch, ...)\n"
        "    local list = pwm_handlers[n * B.PWM_CHANNELS + ch]\n"
        "    if list then\n"
        "        for _, h in ipairs(list) do call(h.fn, pwm_state(...), h.name, ch) end\n"
        "    end\n"
        "end\n"
        "\n"
        "-- irq -------------------------------------------------------------------\n"
        "irq = {}\n"
        "\n"
        "-- 'IRQ:<major>', line number (IRQ driver minor)\n"
        "local function irq_args(name, line, fn)\n"
        "    local n = major_of('IRQ', name, B.IRQ_COUNT, 3)\n"
        "    if math.type(line) ~= 'integer' or line < 0 or line >= B.IRQ_LINES then\n"
        "        error(fn .. ': invalid line: ' .. tostring(line), 3)\n"
        "    end\n"
        "    return n, line\n"
        "end\n"
        "\n"
        "-- connect GPIO pin to line, nil: disconnect. As in EXTI of microcontrollers, a line\n"
        "-- has one pin and its number is the number of the pin (line 3: PA3, PB3, ...). Edges\n"
        "-- of the level seen by the system are counted according to the trigger set by the\n"
        "-- system, no edge is counted when the line is disabled\n"
        "function irq.connect(name, line, pin_name)\n"
        "    local n, l = irq_args(name, line, 'irq.connect')\n"
        "    if pin_name == nil then return B.irq_connect(n, l, nil) end\n"
        "    local p, bit = pin(pin_name)\n"
        "    if bit ~= l then\n"
        "        error(string.format('irq.connect: pin %s cannot be connected to line %d (other number)',\n"
        "                            pin_name, l), 2)\n"
        "    end\n"
        "    B.irq_connect(n, l, p)\n"
        "end\n"
        "\n"
        "-- number of pulses counted on line (read by the system with IOCTL_IRQ__GET_COUNTER)\n"
        "function irq.counter(name, line)\n"
        "    local n, l = irq_args(name, line, 'irq.counter')\n"
        "    return B.irq_get_counter(n, l)\n"
        "end\n"
        "\n"
        "-- set counter of line, e.g. pulses of a tachometer that are too fast for a pin\n"
        "function irq.set_counter(name, line, count)\n"
        "    local n, l = irq_args(name, line, 'irq.set_counter')\n"
        "    if math.type(count) ~= 'integer' or count < 0 or count > 4294967295 then\n"
        "        error('irq.set_counter: invalid count: ' .. tostring(count), 3)\n"
        "    end\n"
        "    B.irq_set_counter(n, l, count)\n"
        "end\n"
        "\n"
        "-- eth -------------------------------------------------------------------\n"
        "eth = {}\n"
        "\n"
        "local eth_devs = {}\n"
        "local eth_seg = setmetatable({}, {__mode = 'k'})   -- segment of device\n"
        "local eth_local, eth_busy = {}, false\n"
        "local ETH_SYSTEM = 'lan'                             -- segment of the system interface\n"
        "\n"
        "-- deliver frames sent by models to other models of the segment (in order, without recursion)\n"
        "local function eth_flush()\n"
        "    if eth_busy then return end\n"
        "    eth_busy = true\n"
        "    while #eth_local > 0 do\n"
        "        local f = table.remove(eth_local, 1)\n"
        "        for _, d in ipairs({table.unpack(eth_devs)}) do\n"
        "            if d ~= f.from and eth_seg[d] == f.seg then dcall(d, 'receive', f.frame) end\n"
        "        end\n"
        "    end\n"
        "    eth_busy = false\n"
        "end\n"
        "\n"
        "-- attach device model to Ethernet: dev:receive(frame) gets frames of the network\n"
        "-- (system, host TAP interface, other models); call it when the script is loaded\n"
        "-- (the system checks the interface at start); segment: name of separate network\n"
        "-- (hub) of models, default 'lan' is connected to the system interface (/dev/eth)\n"
        "-- and host TAP, other segments only to models (e.g. W5500 model of the system)\n"
        "function eth.attach(dev, segment)\n"
        "    if type(dev) ~= 'table' then error('eth.attach: device table expected', 2) end\n"
        "    segment = segment or ETH_SYSTEM\n"
        "    if type(segment) ~= 'string' then error('eth.attach: segment name expected', 2) end\n"
        "    eth_seg[dev] = segment\n"
        "    for _, d in ipairs(eth_devs) do\n"
        "        if d == dev then return dev end\n"
        "    end\n"
        "    table.insert(eth_devs, dev)\n"
        "    if segment == ETH_SYSTEM then B.eth_attach() end\n"
        "    return dev\n"
        "end\n"
        "\n"
        "-- detach device model (frames are not delivered)\n"
        "function eth.detach(dev)\n"
        "    for i, d in ipairs(eth_devs) do\n"
        "        if d == dev then table.remove(eth_devs, i) return true end\n"
        "    end\n"
        "    return false\n"
        "end\n"
        "\n"
        "-- send Ethernet frame (destination MAC, source MAC, type, payload; without FCS)\n"
        "-- to other models of the segment of `from` (except `from`) and, in segment 'lan',\n"
        "-- to the system and host TAP interface, returns false if the frame is lost\n"
        "-- (system does not receive frames)\n"
        "function eth.send(frame, from)\n"
        "    frame = tostring(frame)\n"
        "    if #frame < 14 or #frame > B.ETH_FRAME_MAX then\n"
        "        error('eth.send: invalid frame length: ' .. #frame, 2)\n"
        "    end\n"
        "    local seg = (from and eth_seg[from]) or ETH_SYSTEM\n"
        "    local ok = true\n"
        "    if seg == ETH_SYSTEM then ok = B.eth_send(frame) end\n"
        "    table.insert(eth_local, {frame = frame, from = from, seg = seg})\n"
        "    eth_flush()\n"
        "    return ok\n"
        "end\n"
        "\n"
        "-- frame sent by the system or received by host TAP interface\n"
        "local function eth_event(frame)\n"
        "    for _, d in ipairs({table.unpack(eth_devs)}) do\n"
        "        if eth_seg[d] == ETH_SYSTEM then dcall(d, 'receive', frame) end\n"
        "    end\n"
        "    eth_flush()\n"
        "end\n"
        "\n"
        "-- panel -----------------------------------------------------------------\n"
        "panel = {}\n"
        "\n"
        "local signals, order = {}, {}     -- id -> {id, kind, ui, value}, definition order\n"
        "local controls = {}               -- id -> list of fn(value, id)\n"
        "local dirty, dirty_list = {}, {}\n"
        "local page_name = string.match(B.SCRIPT, '([^/]+)%.lua$') or 'default'\n"
        "local connected = false\n"
        "local flush_timer = nil\n"
        "local FLUSH_MS = 20\n"
        "\n"
        "local ARRAY = {}\n"
        "\n"
        "local ESC = {['\"'] = '\\\\\"', ['\\\\'] = '\\\\\\\\', ['\\n'] = '\\\\n', ['\\r'] = '\\\\r', ['\\t'] = '\\\\t'}\n"
        "\n"
        "local function json(v)\n"
        "    local t = type(v)\n"
        "    if t == 'string' then\n"
        "        return '\"' .. (v:gsub('[%c\"\\\\]', function(c)\n"
        "            return ESC[c] or string.format('\\\\u%04x', c:byte())\n"
        "        end)) .. '\"'\n"
        "    elseif t == 'number' then\n"
        "        if v ~= v or v == math.huge or v == -math.huge then return 'null' end\n"
        "        if math.type(v) == 'integer' then return tostring(v) end\n"
        "        return string.format('%.14g', v)\n"
        "    elseif t == 'boolean' then\n"
        "        return tostring(v)\n"
        "    elseif t == 'table' then\n"
        "        local out = {}\n"
        "        if getmetatable(v) == ARRAY or #v > 0 then\n"
        "            for i = 1, #v do out[i] = json(v[i]) end\n"
        "            return '[' .. table.concat(out, ',') .. ']'\n"
        "        end\n"
        "        local keys = {}\n"
        "        for k in pairs(v) do keys[#keys + 1] = tostring(k) end\n"
        "        table.sort(keys)\n"
        "        for i, k in ipairs(keys) do out[i] = json(k) .. ':' .. json(v[k]) end\n"
        "        return '{' .. table.concat(out, ',') .. '}'\n"
        "    end\n"
        "    return 'null'\n"
        "end\n"
        "\n"
        "local function send(obj)\n"
        "    if connected and not B.panel_send(json(obj)) then\n"
        "        connected = false\n"
        "    end\n"
        "end\n"
        "\n"
        "local function send_init()\n"
        "    local list, state = setmetatable({}, ARRAY), {}\n"
        "    for _, id in ipairs(order) do\n"
        "        local e = signals[id]\n"
        "        list[#list + 1] = {id = id, kind = e.kind, ui = e.ui}\n"
        "        if e.value ~= nil then state[id] = e.value end\n"
        "    end\n"
        "    dirty, dirty_list = {}, {}\n"
        "    send({t = 'init', page = page_name, board = B.SCRIPT, signals = list, state = state})\n"
        "end\n"
        "\n"
        "local function flush()\n"
        "    flush_timer = nil\n"
        "    local state = {}\n"
        "    for _, id in ipairs(dirty_list) do state[id] = signals[id].value end\n"
        "    dirty, dirty_list = {}, {}\n"
        "    if next(state) ~= nil then send({t = 'state', state = state}) end\n"
        "end\n"
        "\n"
        "local function publish(id, v)\n"
        "    local e = signals[id]\n"
        "    if e.value == v and type(v) ~= 'table' then return end\n"
        "    e.value = v\n"
        "    if not connected then return end\n"
        "    if not dirty[id] then\n"
        "        dirty[id] = true\n"
        "        dirty_list[#dirty_list + 1] = id\n"
        "    end\n"
        "    if not flush_timer then flush_timer = host.timer(FLUSH_MS, flush) end\n"
        "end\n"
        "\n"
        "local function define(id, kind, opts, value)\n"
        "    if type(id) ~= 'string' or not string.match(id, '^[%w_%.%-]+$') then\n"
        "        error('panel: invalid signal id: ' .. tostring(id), 3)\n"
        "    end\n"
        "    if signals[id] then error('panel: signal ' .. id .. ' is already defined', 3) end\n"
        "    local ui = {}\n"
        "    for k, v in pairs(opts or {}) do\n"
        "        local t = type(v)\n"
        "        if type(k) == 'string' and (t == 'string' or t == 'number' or t == 'boolean') then ui[k] = v end\n"
        "    end\n"
        "    signals[id] = {id = id, kind = kind, ui = ui, value = value}\n"
        "    order[#order + 1] = id\n"
        "    if connected then send_init() end\n"
        "end\n"
        "\n"
        "local function add_control(id, fn)\n"
        "    controls[id] = controls[id] or {}\n"
        "    table.insert(controls[id], fn)\n"
        "end\n"
        "\n"
        "-- select page of the panel (directory sim-env/panel/<name>, default: board script name)\n"
        "function panel.page(name)\n"
        "    page_name = tostring(name)\n"
        "    if connected then send_init() end\n"
        "end\n"
        "\n"
        "-- show pin level seen by the system (e.g. LED), opts.active_low: inverted\n"
        "function panel.output(id, name, opts)\n"
        "    local p, n = pin(name)\n"
        "    local inv = (opts and opts.active_low) and true or false\n"
        "    define(id, 'output', opts, B.level(p, n) ~= inv)\n"
        "    watch_pin(p, n, function(v) publish(id, v ~= inv) end)\n"
        "end\n"
        "\n"
        "-- panel control drives input pin of the system (button, switch),\n"
        "-- opts.active_low: inverted, opts.value: initial state (default false)\n"
        "function panel.input(id, name, opts)\n"
        "    pin(name)\n"
        "    local inv = (opts and opts.active_low) and true or false\n"
        "    local init = (opts and opts.value) and true or false\n"
        "    define(id, 'input', opts, init)\n"
        "    gpio.set(name, init ~= inv)\n"
        "    add_control(id, function(v)\n"
        "        v = level(v)\n"
        "        gpio.set(name, v ~= inv)\n"
        "        publish(id, v)\n"
        "    end)\n"
        "end\n"
        "\n"
        "-- value shown by the panel: initial value or function polled every\n"
        "-- opts.period ms (default 500), changed by panel.set()\n"
        "function panel.value(id, v, opts)\n"
        "    if type(v) == 'function' then\n"
        "        local fn = v\n"
        "        define(id, 'value', opts, fn())\n"
        "        host.timer((opts and opts.period) or 500, function() publish(id, fn()) end, true)\n"
        "    else\n"
        "        define(id, 'value', opts, v)\n"
        "    end\n"
        "end\n"
        "\n"
        "-- panel control (slider, field, button): fn(value, id) is called when the\n"
        "-- value is changed in the panel, opts.value: initial value\n"
        "function panel.control(id, fn, opts)\n"
        "    assert(type(fn) == 'function', 'panel.control: function expected')\n"
        "    define(id, 'control', opts, opts and opts.value)\n"
        "    add_control(id, function(v, i)\n"
        "        publish(id, v)\n"
        "        fn(v, i)\n"
        "    end)\n"
        "end\n"
        "\n"
        "-- set value of signal (sent to the panel)\n"
        "function panel.set(id, v)\n"
        "    if not signals[id] then error('panel.set: unknown signal: ' .. tostring(id), 2) end\n"
        "    publish(id, v)\n"
        "end\n"
        "\n"
        "-- current value of signal\n"
        "function panel.get(id)\n"
        "    local e = signals[id]\n"
        "    return e and e.value\n"
        "end\n"
        "\n"
        "-- panel is connected\n"
        "function panel.connected()\n"
        "    return connected\n"
        "end\n"
        "\n"
        "local touch_handlers = {}\n"
        "\n"
        "-- call fn(x, y, pressed, lcd_id) when LCD of the panel is touched (pressed\n"
        "-- false: released), lcd_id: only touch of this LCD (default: all LCDs)\n"
        "function panel.on_touch(fn, lcd_id)\n"
        "    assert(type(fn) == 'function', 'panel.on_touch: function expected')\n"
        "    table.insert(touch_handlers, {fn = fn, id = lcd_id})\n"
        "end\n"
        "\n"
        "-- LCD of board model (e.g. model of LCD controller) shown by the panel\n"
        "-- (<canvas data-lcd=\"<id>\">), id \"ltdc\" is the LCD of the LTDC driver,\n"
        "-- opts.format: pixel format (default rgb565), opts.bg: {r, g, b} background\n"
        "-- color (blended with alpha of pixels), opts.enabled: false - not shown\n"
        "local lcds = {}\n"
        "local LCD = B.LCD_METHODS\n"
        "\n"
        "function LCD:on_touch(fn) panel.on_touch(fn, self.id) end\n"
        "\n"
        "function panel.lcd(id, width, height, opts)\n"
        "    opts = opts or {}\n"
        "    if type(id) ~= 'string' or not string.match(id, '^[%w_%.%-]+$') then\n"
        "        error('panel.lcd: invalid LCD id: ' .. tostring(id), 2)\n"
        "    end\n"
        "    local bg = opts.bg or {}\n"
        "    local ok, d = pcall(B.lcd_new, id, width, height, opts.format or 'rgb565', bg[1], bg[2], bg[3])\n"
        "    if not ok then error(d, 2) end\n"
        "    if opts.enabled == false then d:enable(false) end\n"
        "    lcds[id] = d      -- LCD exists until the board is stopped\n"
        "    return d\n"
        "end\n"
        "\n"
        "-- panel event: 0 connected, 1 message, 2 disconnected\n"
        "local function panel_event(kind, text)\n"
        "    if kind == 0 then\n"
        "        connected = true\n"
        "        send_init()\n"
        "    elseif kind == 2 then\n"
        "        connected = false\n"
        "    elseif kind == 1 and string.sub(text, 1, 6) == 'touch ' then\n"
        "        -- touch <x> <y> <pressed: 0/1> <LCD id>\n"
        "        local x, y, p, id = string.match(text, '^touch (%d+) (%d+) ([01]) ([%w_%.%-]+)$')\n"
        "        if not x then\n"
        "            print('panel: invalid message: ' .. text)\n"
        "        else\n"
        "            for _, h in ipairs(touch_handlers) do\n"
        "                if h.id == nil or h.id == id then call(h.fn, tonumber(x), tonumber(y), p == '1', id) end\n"
        "            end\n"
        "        end\n"
        "    elseif kind == 1 then\n"
        "        -- set <id> <type><value>, type: b (0/1), n (number), s (string)\n"
        "        local id, t, v = string.match(text, '^set ([%w_%.%-]+) (%a)(.*)$')\n"
        "        if t == 'b' then v = (v == '1')\n"
        "        elseif t == 'n' then v = tonumber(v)\n"
        "        elseif t ~= 's' then v = nil end\n"
        "        if not id or v == nil then\n"
        "            print('panel: invalid message: ' .. text)\n"
        "        elseif not controls[id] then\n"
        "            print('panel: signal is not a control: ' .. id)\n"
        "        else\n"
        "            for _, fn in ipairs(controls[id]) do call(fn, v, id) end\n"
        "        end\n"
        "    end\n"
        "end\n"
        "\n"
        "return next_timeout, run_timers, gpio_event, i2c_request, run_exit, spi_request, panel_event, uart_event,\n"
        "       eth_event, dci_request, pwm_event\n";

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Print board message (simulator terminal can be in raw mode).
 *
 * @param  msg          message
 */
//==============================================================================
static void board_log(const char *msg)
{
        const char *p = msg;
        fputs("[board] ", stderr);

        while (*p) {
                const char *nl = strchr(p, '\n');
                size_t len = nl ? (size_t)(nl - p) : strlen(p);
                fwrite(p, 1, len, stderr);
                if (!nl) {
                        break;
                }
                fputs("\r\n[board] ", stderr);
                p = nl + 1;
        }

        fputs("\r\n", stderr);
        fflush(stderr);
}

//==============================================================================
/**
 * @brief  Time from board start in milliseconds.
 */
//==============================================================================
static double time_ms(void)
{
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return (double)(t.tv_sec - board.t0.tv_sec) * 1000.0 + (double)(t.tv_nsec - board.t0.tv_nsec) / 1e6;
}

//==============================================================================
/**
 * @brief  Set work of board thread (shown by request timeout).
 *
 * @param  phase        name of work
 */
//==============================================================================
static void set_phase(const char *phase)
{
        board.phase_t = time_ms();
        board.phase = phase;
}

//==============================================================================
/**
 * @brief  Lua: B.time_ms()
 */
//==============================================================================
static int l_time_ms(lua_State *L)
{
        lua_pushnumber(L, time_ms());
        return 1;
}

//==============================================================================
/**
 * @brief  Lua: B.log(str)
 */
//==============================================================================
static int l_log(lua_State *L)
{
        board_log(luaL_checkstring(L, 1));
        return 0;
}

//==============================================================================
/**
 * @brief  Levels of port pins seen by the system (board.mtx is locked).
 *
 * @param  port         port
 *
 * @return Levels of pins.
 */
//==============================================================================
static uint32_t port_level(int port)
{
        return (board.out_state[port] & ~board.drive_mask[port]) | (board.drive_level[port] & board.drive_mask[port]);
}

//==============================================================================
/**
 * @brief  Count edges of port pins connected to IRQ lines (board.mtx is locked).
 *
 * @param  port         port
 * @param  before       levels of port pins before the change
 */
//==============================================================================
static void count_edges(int port, uint32_t before)
{
        uint32_t now = port_level(port);
        uint32_t changed = before ^ now;

        for (int n = 0; changed && (n < IRQ_COUNT); n++) {
                for (int i = 0; i < IRQ_LINES; i++) {
                        irq_line_t *line = &board.irq[n][i];
                        int connected = line->sys_port ? line->sys_port : line->port;

                        if ((connected == port + 1) && (changed & (1UL << i))) {
                                if ((now & (1UL << i)) ? line->rising : line->falling) {
                                        line->counter++;
                                }
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Lua: B.drive(port, pin, level|nil)
 */
//==============================================================================
static int l_drive(lua_State *L)
{
        int port = (int)luaL_checkinteger(L, 1);
        int pin = (int)luaL_checkinteger(L, 2);
        luaL_argcheck(L, (port >= 0) && (port < GPIO_PORTS), 1, "invalid port");
        luaL_argcheck(L, (pin >= 0) && (pin < GPIO_PINS), 2, "invalid pin");

        uint32_t mask = 1UL << pin;

        pthread_mutex_lock(&board.mtx);
        uint32_t before = port_level(port);
        if (lua_isnil(L, 3)) {
                board.drive_mask[port] &= ~mask;
        } else {
                board.drive_mask[port] |= mask;
                if (lua_toboolean(L, 3)) {
                        board.drive_level[port] |= mask;
                } else {
                        board.drive_level[port] &= ~mask;
                }
        }
        count_edges(port, before);
        pthread_mutex_unlock(&board.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Lua: B.level(port, pin) -> level seen by the system
 */
//==============================================================================
static int l_level(lua_State *L)
{
        int port = (int)luaL_checkinteger(L, 1);
        int pin = (int)luaL_checkinteger(L, 2);
        luaL_argcheck(L, (port >= 0) && (port < GPIO_PORTS), 1, "invalid port");
        luaL_argcheck(L, (pin >= 0) && (pin < GPIO_PINS), 2, "invalid pin");

        uint32_t mask = 1UL << pin;

        pthread_mutex_lock(&board.mtx);
        uint32_t state = port_level(port);
        pthread_mutex_unlock(&board.mtx);

        lua_pushboolean(L, (state & mask) != 0);
        return 1;
}

//==============================================================================
/**
 * @brief  Send message (line) to the connected panel. Message consists of
 *         parts, new line is added. The connection is closed on error (e.g. the
 *         panel does not read data).
 *
 * @param  part         message parts
 * @param  size         sizes of parts
 * @param  count        number of parts
 *
 * @return true on success.
 */
//==============================================================================
static bool panel_write(const char *const part[], const size_t size[], size_t count)
{
        pthread_mutex_lock(&board.panel_send_mtx);

        pthread_mutex_lock(&board.mtx);
        int fd = board.panel_client;
        pthread_mutex_unlock(&board.mtx);

        bool ok = (fd >= 0);

        for (size_t i = 0; ok && (i <= count); i++) {
                const char *p = (i < count) ? part[i] : "\n";
                size_t n = (i < count) ? size[i] : 1;

                while (n > 0) {
                        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
                        if (r > 0) {
                                p += r;
                                n -= (size_t)r;
                        } else if ((r < 0) && (errno == EINTR)) {
                                continue;
                        } else {
                                ok = false;
                                break;
                        }
                }
        }

        if (!ok && (fd >= 0)) {
                /* reader thread closes the connection */
                shutdown(fd, SHUT_RDWR);
        }

        pthread_mutex_unlock(&board.panel_send_mtx);

        return ok;
}

//==============================================================================
/**
 * @brief  Lua: B.panel_send(line) -> true on success. Line (JSON) is sent to the
 *         connected panel.
 */
//==============================================================================
static int l_panel_send(lua_State *L)
{
        size_t len;
        const char *msg = luaL_checklstring(L, 1, &len);

        lua_pushboolean(L, panel_write(&msg, &len, 1));
        return 1;
}

//==============================================================================
/**
 * @brief  LCD slot of LCD object (argument of Lua function).
 *
 * @param  L            Lua state
 * @param  size         size of framebuffer in bytes (can be NULL)
 *
 * @return LCD slot.
 */
//==============================================================================
static lcd_t *check_lcd(lua_State *L, size_t *size)
{
        lcd_ref_t *ref = luaL_checkudata(L, 1, LCD_METATABLE);
        luaL_argcheck(L, ref->slot > 0, 1, "LCD is released");

        lcd_t *lcd = &board.lcd.slot[ref->slot];

        if (size) {
                *size = (size_t)lcd->width * lcd->height * LCD_PIXEL_SIZE[lcd->format];
        }

        return lcd;
}

//==============================================================================
/**
 * @brief  Write pixel value (little endian, as in the framebuffer of LTDC).
 *
 * @param  dst          destination
 * @param  value        pixel value
 * @param  size         pixel size in bytes
 */
//==============================================================================
static void lcd_put(uint8_t *dst, uint32_t value, int size)
{
        for (int i = 0; i < size; i++) {
                dst[i] = (uint8_t)(value >> (8 * i));
        }
}

//==============================================================================
/**
 * @brief  Lua: B.lcd_new(id, width, height, format, r, g, b) -> LCD object
 *         (framebuffer of board model shown by the panel)
 */
//==============================================================================
static int l_lcd_new(lua_State *L)
{
        const char *id = luaL_checkstring(L, 1);
        lua_Integer width = luaL_checkinteger(L, 2);
        lua_Integer height = luaL_checkinteger(L, 3);
        int format = luaL_checkoption(L, 4, "rgb565", LCD_FORMAT);
        uint8_t bg[3];

        for (int i = 0; i < 3; i++) {
                bg[i] = (uint8_t)luaL_optinteger(L, 5 + i, 0);
        }

        luaL_argcheck(L, (strlen(id) > 0) && (strlen(id) < LCD_ID_LEN), 1, "invalid LCD id");
        luaL_argcheck(L, (width > 0) && (width <= LCD_SIZE_MAX), 2, "invalid width");
        luaL_argcheck(L, (height > 0) && (height <= LCD_SIZE_MAX), 3, "invalid height");

        size_t size = (size_t)width * (size_t)height * LCD_PIXEL_SIZE[format];
        uint8_t *fb = calloc(1, size);
        if (!fb) {
                return luaL_error(L, "panel.lcd: out of memory");
        }

        lcd_ref_t *ref = lua_newuserdatauv(L, sizeof(lcd_ref_t), 0);
        ref->slot = 0;
        luaL_setmetatable(L, LCD_METATABLE);

        const char *err = NULL;

        pthread_mutex_lock(&board.lcd.mtx);

        for (int i = 0; i < LCD_MAX; i++) {
                if (board.lcd.slot[i].used && (strcmp(board.lcd.slot[i].id, id) == 0)) {
                        err = "panel.lcd: LCD %s is already defined";
                        break;
                }
        }

        for (int i = 1; !err && (i < LCD_MAX); i++) {
                lcd_t *lcd = &board.lcd.slot[i];
                if (!lcd->used) {
                        strcpy(lcd->id, id);
                        lcd->used = true;
                        lcd->own = fb;
                        lcd->fb = fb;
                        lcd->width = (uint16_t)width;
                        lcd->height = (uint16_t)height;
                        lcd->format = format;
                        memcpy(lcd->bg, bg, sizeof(bg));
                        lcd->version++;
                        ref->slot = i;
                        break;
                }
        }

        if (!err && (ref->slot == 0)) {
                err = "panel.lcd: too many LCDs (%s)";
        }

        pthread_mutex_unlock(&board.lcd.mtx);

        if (err) {
                free(fb);
                return luaL_error(L, err, id);
        }

        return 1;
}

//==============================================================================
/**
 * @brief  Lua: lcd:write(offset, data) -> number of written bytes
 *         (raw data of framebuffer, offset in bytes)
 */
//==============================================================================
static int l_lcd_write(lua_State *L)
{
        size_t size, len;
        lcd_t *lcd = check_lcd(L, &size);
        lua_Integer offset = luaL_checkinteger(L, 2);
        const char *data = luaL_checklstring(L, 3, &len);

        size_t n = 0;
        if ((offset >= 0) && ((size_t)offset < size)) {
                n = (len < size - (size_t)offset) ? len : size - (size_t)offset;
                pthread_mutex_lock(&board.lcd.mtx);
                memcpy(lcd->own + offset, data, n);
                pthread_mutex_unlock(&board.lcd.mtx);
        }

        lua_pushinteger(L, (lua_Integer)n);
        return 1;
}

//==============================================================================
/**
 * @brief  Lua: lcd:read(offset, len) -> data (raw data of framebuffer)
 */
//==============================================================================
static int l_lcd_read(lua_State *L)
{
        size_t size;
        lcd_t *lcd = check_lcd(L, &size);
        lua_Integer offset = luaL_checkinteger(L, 2);
        lua_Integer len = luaL_checkinteger(L, 3);

        if ((offset < 0) || ((size_t)offset >= size) || (len <= 0)) {
                lua_pushliteral(L, "");
        } else {
                size_t n = ((size_t)len < size - (size_t)offset) ? (size_t)len : size - (size_t)offset;
                lua_pushlstring(L, (const char *)lcd->own + offset, n); /* written only by this thread */
        }

        return 1;
}

//==============================================================================
/**
 * @brief  Lua: lcd:pixel(x, y [, value]) -> value (pixel value in LCD format,
 *         pixels out of LCD are not written, nil is returned)
 */
//==============================================================================
static int l_lcd_pixel(lua_State *L)
{
        lcd_t *lcd = check_lcd(L, NULL);
        lua_Integer x = luaL_checkinteger(L, 2);
        lua_Integer y = luaL_checkinteger(L, 3);

        if ((x < 0) || (y < 0) || (x >= lcd->width) || (y >= lcd->height)) {
                lua_pushnil(L);
                return 1;
        }

        int ps = LCD_PIXEL_SIZE[lcd->format];
        uint8_t *p = lcd->own + ((size_t)y * lcd->width + (size_t)x) * ps;

        if (!lua_isnoneornil(L, 4)) {
                uint32_t v = (uint32_t)luaL_checkinteger(L, 4);
                pthread_mutex_lock(&board.lcd.mtx);
                lcd_put(p, v, ps);
                pthread_mutex_unlock(&board.lcd.mtx);
        }

        uint32_t v = 0;
        for (int i = 0; i < ps; i++) {
                v |= (uint32_t)p[i] << (8 * i);
        }

        lua_pushinteger(L, v);
        return 1;
}

//==============================================================================
/**
 * @brief  Lua: lcd:fill(value [, x, y, w, h]) (rectangle is clipped)
 */
//==============================================================================
static int l_lcd_fill(lua_State *L)
{
        lcd_t *lcd = check_lcd(L, NULL);
        uint32_t v = (uint32_t)luaL_checkinteger(L, 2);
        lua_Integer x = luaL_optinteger(L, 3, 0);
        lua_Integer y = luaL_optinteger(L, 4, 0);
        lua_Integer w = luaL_optinteger(L, 5, lcd->width);
        lua_Integer h = luaL_optinteger(L, 6, lcd->height);

        if (x < 0) {
                w += x;
                x = 0;
        }

        if (y < 0) {
                h += y;
                y = 0;
        }

        if (w > lcd->width - x) {
                w = lcd->width - x;
        }

        if (h > lcd->height - y) {
                h = lcd->height - y;
        }

        if ((w > 0) && (h > 0)) {
                int ps = LCD_PIXEL_SIZE[lcd->format];
                pthread_mutex_lock(&board.lcd.mtx);
                for (lua_Integer j = y; j < y + h; j++) {
                        uint8_t *p = lcd->own + ((size_t)j * lcd->width + (size_t)x) * ps;
                        for (lua_Integer i = 0; i < w; i++, p += ps) {
                                lcd_put(p, v, ps);
                        }
                }
                pthread_mutex_unlock(&board.lcd.mtx);
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Pixel value in LCD format (components 0..255, l8/al44/al88:
 *         luminance).
 */
//==============================================================================
static uint32_t lcd_color_value(int format, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
        uint32_t l = (r * 77 + g * 150 + b * 29) >> 8;
        uint32_t v = 0;

        switch (format) {
        case 0: v = (a << 24) | (r << 16) | (g << 8) | b; break;                                 /* argb8888 */
        case 1: v = (r << 16) | (g << 8) | b; break;                                             /* rgb888 */
        case 2: v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3); break;                        /* rgb565 */
        case 3: v = ((a >> 7) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3); break;     /* argb1555 */
        case 4: v = ((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4); break;      /* argb4444 */
        case 5: v = l; break;                                                                    /* l8 */
        case 6: v = ((a >> 4) << 4) | (l >> 4); break;                                           /* al44 */
        case 7: v = (a << 8) | l; break;                                                         /* al88 */
        }

        return v;
}

//==============================================================================
/**
 * @brief  Lua: lcd:color(r, g, b [, a]) -> pixel value in LCD format
 *         (components 0..255, l8/al44/al88: luminance)
 */
//==============================================================================
static int l_lcd_color(lua_State *L)
{
        lcd_t *lcd = check_lcd(L, NULL);
        uint32_t c[4];

        for (int i = 0; i < 4; i++) {
                c[i] = (uint32_t)luaL_optinteger(L, 2 + i, 255) & 0xFF;
        }

        lua_pushinteger(L, lcd_color_value(lcd->format, c[0], c[1], c[2], c[3]));
        return 1;
}

//==============================================================================
/**
 * @brief  Write rows of canvas (0xRRGGBB pixels) to LCD object at stack index
 *         idx (gfx canvas:push): pixels are converted to LCD format, only
 *         changed rows are written (common part of canvas and LCD).
 *
 * @return Number of written rows.
 */
//==============================================================================
int board_lcd_write_canvas(lua_State *L, int idx, const uint32_t *px, int width, int height)
{
        lcd_ref_t *ref = luaL_checkudata(L, idx, LCD_METATABLE);
        luaL_argcheck(L, ref->slot > 0, idx, "LCD is released");
        lcd_t *lcd = &board.lcd.slot[ref->slot];

        int ps = LCD_PIXEL_SIZE[lcd->format];
        int w = (width < lcd->width) ? width : lcd->width;
        int h = (height < lcd->height) ? height : lcd->height;
        size_t line = (size_t)lcd->width * ps;
        int rows = 0;

        uint8_t *buf = malloc((size_t)w * ps);
        if (!buf) {
                return luaL_error(L, "canvas:push: not enough memory");
        }

        for (int y = 0; y < h; y++) {
                const uint32_t *src = &px[(size_t)y * width];
                uint8_t *d = buf;

                if (lcd->format == 2) { /* rgb565: the most used format */
                        for (int x = 0; x < w; x++, d += 2) {
                                uint32_t p = src[x];
                                uint32_t v = ((p >> 8) & 0xF800) | ((p >> 5) & 0x07E0) | ((p >> 3) & 0x001F);
                                d[0] = (uint8_t)v;
                                d[1] = (uint8_t)(v >> 8);
                        }
                } else {
                        for (int x = 0; x < w; x++, d += ps) {
                                uint32_t p = src[x];
                                uint32_t r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
                                lcd_put(d, lcd_color_value(lcd->format, r, g, b, 255), ps);
                        }
                }

                uint8_t *dst = lcd->own + (size_t)y * line;
                if (memcmp(dst, buf, (size_t)w * ps) != 0) {
                        pthread_mutex_lock(&board.lcd.mtx);
                        memcpy(dst, buf, (size_t)w * ps);
                        pthread_mutex_unlock(&board.lcd.mtx);
                        rows++;
                }
        }

        free(buf);
        return rows;
}

//==============================================================================
/**
 * @brief  Lua: lcd:enable(on) (disabled LCD is not shown by the panel)
 */
//==============================================================================
static int l_lcd_enable(lua_State *L)
{
        lcd_t *lcd = check_lcd(L, NULL);
        const uint8_t *fb = lua_toboolean(L, 2) ? lcd->own : NULL;

        pthread_mutex_lock(&board.lcd.mtx);
        if (lcd->fb != fb) {
                lcd->fb = fb;
                lcd->version++;
        }
        pthread_mutex_unlock(&board.lcd.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Lua: lcd fields: id, width, height, format, pixel_size, enabled;
 *         methods from the method table.
 */
//==============================================================================
static int l_lcd_index(lua_State *L)
{
        lcd_t *lcd = check_lcd(L, NULL);
        const char *key = luaL_checkstring(L, 2);

        if (strcmp(key, "id") == 0) {
                lua_pushstring(L, lcd->id);
        } else if (strcmp(key, "width") == 0) {
                lua_pushinteger(L, lcd->width);
        } else if (strcmp(key, "height") == 0) {
                lua_pushinteger(L, lcd->height);
        } else if (strcmp(key, "format") == 0) {
                lua_pushstring(L, LCD_FORMAT[lcd->format]);
        } else if (strcmp(key, "pixel_size") == 0) {
                lua_pushinteger(L, LCD_PIXEL_SIZE[lcd->format]);
        } else if (strcmp(key, "enabled") == 0) {
                lua_pushboolean(L, lcd->fb != NULL);
        } else {
                lua_getfield(L, lua_upvalueindex(1), key);
        }

        return 1;
}

//==============================================================================
/**
 * @brief  Lua: LCD object is collected: LCD is removed from the panel.
 */
//==============================================================================
static int l_lcd_gc(lua_State *L)
{
        lcd_ref_t *ref = luaL_checkudata(L, 1, LCD_METATABLE);

        if (ref->slot > 0) {
                pthread_mutex_lock(&board.lcd.mtx);
                lcd_t *lcd = &board.lcd.slot[ref->slot];
                free(lcd->own);
                lcd->own = NULL;
                lcd->fb = NULL;
                lcd->used = false;
                lcd->version++;
                pthread_mutex_unlock(&board.lcd.mtx);
                ref->slot = 0;
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Create metatable of LCD objects, the method table (can be extended
 *         by board API in Lua) is left on the stack.
 */
//==============================================================================
static void lcd_metatable(lua_State *L)
{
        static const luaL_Reg METHODS[] = {
                {"write", l_lcd_write},
                {"read", l_lcd_read},
                {"pixel", l_lcd_pixel},
                {"fill", l_lcd_fill},
                {"color", l_lcd_color},
                {"enable", l_lcd_enable},
                {NULL, NULL},
        };

        luaL_newlib(L, METHODS);                /* methods */
        luaL_newmetatable(L, LCD_METATABLE);    /* methods, mt */
        lua_pushvalue(L, -2);
        lua_pushcclosure(L, l_lcd_index, 1);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, l_lcd_gc);
        lua_setfield(L, -2, "__gc");
        lua_pop(L, 1);                          /* methods */
}

//==============================================================================
/**
 * @brief  Message handler: adds traceback to error message.
 */
//==============================================================================
static int traceback(lua_State *L)
{
        const char *msg = lua_tostring(L, 1);
        luaL_traceback(L, L, msg ? msg : "(error object is not a string)", 1);
        return 1;
}

//==============================================================================
/**
 * @brief  Call function from registry with arguments on stack (protected).
 *
 * @param  ref          function reference
 * @param  nargs        number of arguments (on stack)
 * @param  nres         number of results
 *
 * @return On success true is returned (results on stack).
 */
//==============================================================================
static bool call_ref(int ref, int nargs, int nres)
{
        lua_State *L = board.L;

        lua_pushcfunction(L, traceback);
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        lua_rotate(L, -(nargs + 2), 2); /* msgh, func, args... */

        int base = lua_gettop(L) - nargs - 1;
        if (lua_pcall(L, nargs, nres, base) != LUA_OK) {
                board_log(lua_tostring(L, -1));
                lua_settop(L, base - 1);
                return false;
        }

        lua_remove(L, base);
        return true;
}

//==============================================================================
/**
 * @brief  Number of bytes in FIFO.
 */
//==============================================================================
static size_t fifo_count(const uart_fifo_t *f)
{
        return (f->head + UART_FIFO_SIZE - f->tail) % UART_FIFO_SIZE;
}

//==============================================================================
/**
 * @brief  Put byte to FIFO.
 *
 * @return true if byte was queued (false: FIFO is full).
 */
//==============================================================================
static bool fifo_put(uart_fifo_t *f, uint8_t byte, double at)
{
        size_t next = (f->head + 1) % UART_FIFO_SIZE;
        if (next == f->tail) {
                return false;
        }
        f->data[f->head] = byte;
        f->at[f->head] = at;
        f->head = next;
        return true;
}

//==============================================================================
/**
 * @brief  Get bytes received until selected time.
 *
 * @return Number of bytes.
 */
//==============================================================================
static size_t fifo_get(uart_fifo_t *f, uint8_t *dst, size_t len, double now)
{
        size_t n = 0;
        while ((n < len) && (f->tail != f->head) && (f->at[f->tail] <= now)) {
                dst[n++] = f->data[f->tail];
                f->tail = (f->tail + 1) % UART_FIFO_SIZE;
        }
        return n;
}

//==============================================================================
/**
 * @brief  Receiver overrun: drop bytes received by system that are not read in
 *         UART_OVERRUN_MS (system does not read UART). Called with locked UART
 *         mutex.
 */
//==============================================================================
static void uart_overrun(uart_port_t *u, double now)
{
        uart_fifo_t *f = &u->rx;
        while ((f->tail != f->head) && (f->at[f->tail] < now - UART_OVERRUN_MS)) {
                f->tail = (f->tail + 1) % UART_FIFO_SIZE;
                u->overrun++;
        }
}

//==============================================================================
/**
 * @brief  Set UART configuration (called with locked UART mutex).
 */
//==============================================================================
static void uart_set_config(uart_port_t *u, uint32_t baud, int parity, int stop_bits)
{
        u->baud = baud;
        u->parity = parity;
        u->stop_bits = stop_bits;
        /* start bit, 8 data bits, parity, stop bits */
        u->char_ms = (double)(1 + 8 + (parity ? 1 : 0) + stop_bits) * 1000.0 / (double)baud;
}

//==============================================================================
/**
 * @brief  Get UART of Lua argument (index).
 */
//==============================================================================
static int check_uart(lua_State *L, int arg)
{
        int port = (int)luaL_checkinteger(L, arg);
        luaL_argcheck(L, (port >= 0) && (port < UART_PORTS), arg, "invalid UART");
        return port;
}

//==============================================================================
/**
 * @brief  Lua: B.uart_attach(port, timing) -> true or nil, message
 */
//==============================================================================
static int l_uart_attach(lua_State *L)
{
        int port = check_uart(L, 1);
        bool timing = lua_toboolean(L, 2);
        const char *err = NULL;

        pthread_mutex_lock(&board.uart_mtx);
        uart_port_t *u = &board.uart[port];
        if (!u->allowed) {
                err = "UART is connected to the terminal, PTY or serial port (simulator option --uart)";
        } else if (u->attached) {
                err = "model is already attached";
        } else {
                u->attached = true;
                u->timing = timing;
        }
        pthread_mutex_unlock(&board.uart_mtx);

        if (err) {
                luaL_pushfail(L);
                lua_pushstring(L, err);
                return 2;
        }

        lua_pushboolean(L, true);
        return 1;
}

//==============================================================================
/**
 * @brief  Lua: B.uart_available(port) -> boolean
 */
//==============================================================================
static int l_uart_available(lua_State *L)
{
        int port = check_uart(L, 1);

        pthread_mutex_lock(&board.uart_mtx);
        bool available = board.uart[port].allowed && !board.uart[port].attached;
        pthread_mutex_unlock(&board.uart_mtx);

        lua_pushboolean(L, available);
        return 1;
}

//==============================================================================
/**
 * @brief  Lua: B.uart_send(port, data) -> number of queued bytes
 */
//==============================================================================
static int l_uart_send(lua_State *L)
{
        int port = check_uart(L, 1);
        size_t len;
        const uint8_t *data = (const uint8_t *)luaL_checklstring(L, 2, &len);
        size_t n = 0;

        pthread_mutex_lock(&board.uart_mtx);
        uart_port_t *u = &board.uart[port];
        if (u->attached) {
                double now = time_ms();
                uart_overrun(u, now);
                if (u->rx_line < now) {
                        u->rx_line = now;
                }
                for (; n < len; n++) {
                        double at = u->timing ? (u->rx_line + u->char_ms) : now;
                        if (!fifo_put(&u->rx, data[n], at)) {
                                break;
                        }
                        if (u->timing) {
                                u->rx_line = at;
                        }
                }
        }
        pthread_mutex_unlock(&board.uart_mtx);

        lua_pushinteger(L, (lua_Integer)n);
        return 1;
}

//==============================================================================
/**
 * @brief  Lua: B.uart_config(port) -> baud, parity, stop_bits
 */
//==============================================================================
static int l_uart_config(lua_State *L)
{
        int port = check_uart(L, 1);

        pthread_mutex_lock(&board.uart_mtx);
        uint32_t baud = board.uart[port].baud;
        int parity = board.uart[port].parity;
        int stop_bits = board.uart[port].stop_bits;
        pthread_mutex_unlock(&board.uart_mtx);

        lua_pushinteger(L, baud);
        lua_pushinteger(L, parity);
        lua_pushinteger(L, stop_bits);
        return 3;
}

//==============================================================================
/**
 * @brief  Lua: B.uart_pending(port) -> bytes not received by system yet
 */
//==============================================================================
static int l_uart_pending(lua_State *L)
{
        int port = check_uart(L, 1);

        pthread_mutex_lock(&board.uart_mtx);
        uart_overrun(&board.uart[port], time_ms());
        size_t n = fifo_count(&board.uart[port].rx);
        pthread_mutex_unlock(&board.uart_mtx);

        lua_pushinteger(L, (lua_Integer)n);
        return 1;
}

//==============================================================================
/**
 * @brief  Put frame to queue (called with locked Ethernet mutex).
 *
 * @param  q            queue
 * @param  data         frame
 * @param  len          frame length
 *
 * @return true if frame was queued, false if queue is full (frame is lost).
 */
//==============================================================================
static bool eth_put(eth_queue_t *q, const void *data, size_t len)
{
        size_t next = (q->head + 1) % ETH_QUEUE_LEN;
        if ((next == q->tail) || (len > ETH_FRAME_MAX)) {
                q->lost++;
                return false;
        }

        q->frame[q->head].len = (uint16_t)len;
        memcpy(q->frame[q->head].data, data, len);
        q->head = next;
        return true;
}

//==============================================================================
/**
 * @brief  Get frame from queue (called with locked Ethernet mutex).
 *
 * @param  q            queue
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Frame length, 0 if queue is empty. Too long frame is dropped.
 */
//==============================================================================
static size_t eth_get(eth_queue_t *q, void *buf, size_t len)
{
        while (q->tail != q->head) {
                eth_frame_t *f = &q->frame[q->tail];
                q->tail = (q->tail + 1) % ETH_QUEUE_LEN;
                if (f->len <= len) {
                        memcpy(buf, f->data, f->len);
                        return f->len;
                }
                q->lost++;
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Lua: B.adc_set(adc, channel, uV)
 */
//==============================================================================
static int l_adc_set(lua_State *L)
{
        lua_Integer n = luaL_checkinteger(L, 1);
        lua_Integer ch = luaL_checkinteger(L, 2);
        lua_Integer uv = luaL_checkinteger(L, 3);
        luaL_argcheck(L, n >= 0 && n < ADC_COUNT, 1, "invalid ADC");
        luaL_argcheck(L, ch >= 0 && ch < ADC_CHANNELS, 2, "invalid channel");
        luaL_argcheck(L, uv >= 0 && uv <= UINT32_MAX, 3, "invalid voltage");

        pthread_mutex_lock(&board.mtx);
        board.adc_uv[n][ch] = (uint32_t)uv;
        pthread_mutex_unlock(&board.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Lua: B.adc_get(adc, channel) -> uV
 */
//==============================================================================
static int l_adc_get(lua_State *L)
{
        lua_Integer n = luaL_checkinteger(L, 1);
        lua_Integer ch = luaL_checkinteger(L, 2);
        luaL_argcheck(L, n >= 0 && n < ADC_COUNT, 1, "invalid ADC");
        luaL_argcheck(L, ch >= 0 && ch < ADC_CHANNELS, 2, "invalid channel");

        pthread_mutex_lock(&board.mtx);
        lua_Integer uv = board.adc_uv[n][ch];
        pthread_mutex_unlock(&board.mtx);

        lua_pushinteger(L, uv);
        return 1;
}

//==============================================================================
/**
 * @brief  Push settings of PWM channel: enabled, clock, prescaler, reload, value.
 *
 * @param  L            Lua state
 * @param  ch           settings of channel
 *
 * @return Number of pushed values.
 */
//==============================================================================
static int push_pwm(lua_State *L, const pwm_channel_t *ch)
{
        lua_pushboolean(L, ch->enabled);
        lua_pushinteger(L, ch->clock);
        lua_pushinteger(L, ch->prescaler);
        lua_pushinteger(L, ch->reload);
        lua_pushinteger(L, ch->value);
        return 5;
}

//==============================================================================
/**
 * @brief  Lua: B.pwm_get(pwm, channel) -> enabled, clock, prescaler, reload, value
 */
//==============================================================================
static int l_pwm_get(lua_State *L)
{
        lua_Integer n = luaL_checkinteger(L, 1);
        lua_Integer ch = luaL_checkinteger(L, 2);
        luaL_argcheck(L, n >= 0 && n < PWM_COUNT, 1, "invalid PWM");
        luaL_argcheck(L, ch >= 0 && ch < PWM_CHANNELS, 2, "invalid channel");

        pthread_mutex_lock(&board.mtx);
        pwm_channel_t cfg = board.pwm[n][ch];
        pthread_mutex_unlock(&board.mtx);

        return push_pwm(L, &cfg);
}

//==============================================================================
/**
 * @brief  Lua: B.irq_connect(irq, line, port|nil)
 */
//==============================================================================
static int l_irq_connect(lua_State *L)
{
        lua_Integer n = luaL_checkinteger(L, 1);
        lua_Integer line = luaL_checkinteger(L, 2);
        lua_Integer port = luaL_optinteger(L, 3, -1);
        luaL_argcheck(L, n >= 0 && n < IRQ_COUNT, 1, "invalid IRQ controller");
        luaL_argcheck(L, line >= 0 && line < IRQ_LINES, 2, "invalid IRQ line");
        luaL_argcheck(L, port >= -1 && port < GPIO_PORTS, 3, "invalid port");

        pthread_mutex_lock(&board.mtx);
        board.irq[n][line].port = (int)port + 1;
        pthread_mutex_unlock(&board.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Lua: B.irq_get_counter(irq, line) -> count
 */
//==============================================================================
static int l_irq_get_counter(lua_State *L)
{
        lua_Integer n = luaL_checkinteger(L, 1);
        lua_Integer line = luaL_checkinteger(L, 2);
        luaL_argcheck(L, n >= 0 && n < IRQ_COUNT, 1, "invalid IRQ controller");
        luaL_argcheck(L, line >= 0 && line < IRQ_LINES, 2, "invalid IRQ line");

        pthread_mutex_lock(&board.mtx);
        lua_Integer count = board.irq[n][line].counter;
        pthread_mutex_unlock(&board.mtx);

        lua_pushinteger(L, count);
        return 1;
}

//==============================================================================
/**
 * @brief  Lua: B.irq_set_counter(irq, line, count)
 */
//==============================================================================
static int l_irq_set_counter(lua_State *L)
{
        lua_Integer n = luaL_checkinteger(L, 1);
        lua_Integer line = luaL_checkinteger(L, 2);
        lua_Integer count = luaL_checkinteger(L, 3);
        luaL_argcheck(L, n >= 0 && n < IRQ_COUNT, 1, "invalid IRQ controller");
        luaL_argcheck(L, line >= 0 && line < IRQ_LINES, 2, "invalid IRQ line");
        luaL_argcheck(L, count >= 0 && count <= UINT32_MAX, 3, "invalid count");

        pthread_mutex_lock(&board.mtx);
        board.irq[n][line].counter = (uint32_t)count;
        pthread_mutex_unlock(&board.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Lua: B.eth_attach() -- Ethernet model is attached
 */
//==============================================================================
static int l_eth_attach(lua_State *L)
{
        (void)L;

        pthread_mutex_lock(&board.eth_mtx);
        board.eth_attached = true;
        pthread_mutex_unlock(&board.eth_mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Camera model is attached to (or detached from) the camera interface:
 *         B.dci_attach(index, attached).
 */
//==============================================================================
static int l_dci_attach(lua_State *L)
{
        int idx = (int)luaL_checkinteger(L, 1);
        bool attached = lua_toboolean(L, 2);

        if ((idx >= 0) && (idx < DCI_COUNT)) {
                pthread_mutex_lock(&board.mtx);
                board.dci_attached[idx] = attached;
                pthread_mutex_unlock(&board.mtx);
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Lua: B.eth_send(frame) -> true if frame is queued for the network
 */
//==============================================================================
static int l_eth_send(lua_State *L)
{
        size_t len;
        const char *frame = luaL_checklstring(L, 1, &len);

        pthread_mutex_lock(&board.eth_mtx);
        bool ok = eth_put(&board.eth_out, frame, len);
        pthread_mutex_unlock(&board.eth_mtx);

        lua_pushboolean(L, ok);
        return 1;
}

//==============================================================================
/**
 * @brief  Deliver frames of the network to models (board thread).
 */
//==============================================================================
static void eth_deliver(void)
{
        static uint8_t buf[ETH_FRAME_MAX];
        static double reported = -1e9; /* lost frames are reported at most every 10 s */

        for (;;) {
                double now = time_ms();
                bool report = (now - reported) >= 10000.0;

                pthread_mutex_lock(&board.eth_mtx);
                size_t n = eth_get(&board.eth_in, buf, sizeof(buf));
                size_t lost_in = board.eth_in.lost;
                size_t lost_out = board.eth_out.lost;
                if (report) {
                        board.eth_in.lost = 0;
                        board.eth_out.lost = 0;
                }
                pthread_mutex_unlock(&board.eth_mtx);

                if (report && (lost_in || lost_out)) {
                        char msg[160];
                        snprintf(msg, sizeof(msg),
                                 "ETH: frames lost: %zu to models (models are too slow), %zu to network "
                                 "(system does not receive frames)",
                                 lost_in, lost_out);
                        board_log(msg);
                        reported = now;
                }

                if (n == 0) {
                        break;
                }

                lua_pushlstring(board.L, (const char *)buf, n);
                call_ref(board.ref_eth_event, 1, 0);
        }
}

//==============================================================================
/**
 * @brief  Time to the next byte transmitted by system (board thread).
 *
 * @return Time in milliseconds or negative value if there is no data.
 */
//==============================================================================
static double uart_next_timeout(void)
{
        double tmo = -1;
        double now = time_ms();

        pthread_mutex_lock(&board.uart_mtx);
        for (int i = 0; i < UART_PORTS; i++) {
                uart_fifo_t *f = &board.uart[i].tx;
                if (f->tail != f->head) {
                        double d = f->at[f->tail] - now;
                        d = (d < 0) ? 0 : d;
                        if ((tmo < 0) || (d < tmo)) {
                                tmo = d;
                        }
                }
        }
        pthread_mutex_unlock(&board.uart_mtx);

        return tmo;
}

//==============================================================================
/**
 * @brief  Deliver bytes transmitted by system to models (board thread).
 */
//==============================================================================
static void uart_deliver(void)
{
        static uint8_t buf[UART_FIFO_SIZE];

        for (int i = 0; i < UART_PORTS; i++) {
                pthread_mutex_lock(&board.uart_mtx);
                uart_port_t *u = &board.uart[i];
                double now = time_ms();
                size_t n = fifo_get(&u->tx, buf, sizeof(buf), now);
                uart_overrun(u, now);
                size_t lost = 0;
                if ((u->overrun > 0) && !u->overrun_reported) {
                        lost = u->overrun;
                        u->overrun_reported = true;
                }
                pthread_mutex_unlock(&board.uart_mtx);

                if (lost) {
                        char msg[128];
                        snprintf(msg, sizeof(msg),
                                "UART:%d: system does not read received data, bytes are lost "
                                "(receiver overrun)",
                                i);
                        board_log(msg);
                }

                if (n > 0) {
                        lua_pushinteger(board.L, 0);
                        lua_pushinteger(board.L, i);
                        lua_pushlstring(board.L, (const char *)buf, n);
                        call_ref(board.ref_uart_event, 3, 0);
                }
        }
}

//==============================================================================
/**
 * @brief  Get time to the next timer.
 *
 * @return Time in milliseconds or negative value if there is no timer.
 */
//==============================================================================
static double next_timeout(void)
{
        double tmo = -1;

        if (call_ref(board.ref_next_timeout, 0, 1)) {
                tmo = lua_tonumber(board.L, -1);
                lua_pop(board.L, 1);
        }

        return tmo;
}

//==============================================================================
/**
 * @brief  Handle SPI transfer request (board thread). Called with locked
 *         mutex, the mutex is unlocked during Lua call.
 *
 * @param  req          request
 */
//==============================================================================
static void handle_spi_request(const request_t *req)
{
        lua_State *L = board.L;

        /* data are copied, caller can give up waiting (timeout) */
        uint8_t *data = malloc(req->len);
        if (data) {
                if (req->src) {
                        memcpy(data, req->src, req->len);
                } else {
                        memset(data, req->fill, req->len);
                }
        }

        pthread_mutex_unlock(&board.mtx);

        int result = -1;
        const char *rdata = NULL;
        size_t rlen = 0;
        int top = lua_gettop(L);

        if (data) {
                lua_pushinteger(L, req->bus);
                lua_pushlstring(L, (const char *)data, req->len);
                lua_pushinteger(L, req->flags);

                if (call_ref(board.ref_spi_request, 3, 1)) {
                        rdata = lua_tolstring(L, -1, &rlen);
                        result = (rdata && (rlen == req->len)) ? 0 : -1;
                }

                free(data);
        }

        pthread_mutex_lock(&board.mtx);

        if (board.req.pending && (board.req.seq == req->seq)) {
                if (req->dst) {
                        if (result == 0) {
                                memcpy(req->dst, rdata, req->len);
                        } else {
                                memset(req->dst, 0xFF, req->len);
                        }
                }

                board.req.result = result;
                board.req.pending = false;
                pthread_cond_broadcast(&board.req_cond);
        }

        lua_settop(L, top);
}

//==============================================================================
/**
 * @brief  Handle pending request (board thread). Called with locked mutex,
 *         the mutex is unlocked during Lua call.
 */
//==============================================================================
static void handle_request(void)
{
        lua_State *L = board.L;
        request_t req = board.req;
        board.req.taken = true;

        if (req.type == REQUEST__SPI_TRANSFER) {
                handle_spi_request(&req);
                return;
        }

        if (req.type == REQUEST__DCI_CAPTURE) {
                handle_dci_request(&req);
                return;
        }

        if (req.type == REQUEST__GPIO_SYNC) {
                board.req.result = 0;
                board.req.pending = false;
                pthread_cond_broadcast(&board.req_cond);
                return;
        }

        /* data are copied, caller can give up waiting (timeout) */
        uint8_t *data = NULL;
        if (req.type == REQUEST__I2C_WRITE) {
                data = malloc(req.len ? req.len : 1);
                if (data) {
                        memcpy(data, req.src, req.len);
                }
        }

        pthread_mutex_unlock(&board.mtx);

        int result = _HOST_BOARD_I2C_ERROR;
        size_t done = 0;
        const char *rdata = NULL;
        size_t rlen = 0;
        int top = lua_gettop(L);

        lua_pushinteger(L, req.type - REQUEST__I2C_START);
        lua_pushinteger(L, req.bus);

        int nargs = 2;
        bool ok = true;

        switch (req.type) {
        case REQUEST__I2C_ADDRESS:
                lua_pushinteger(L, req.address);
                lua_pushboolean(L, req.read);
                nargs += 2;
                break;
        case REQUEST__I2C_WRITE:
                if (data) {
                        lua_pushlstring(L, (const char *)data, req.len);
                        nargs += 1;
                } else {
                        ok = false;
                }
                break;
        case REQUEST__I2C_READ:
                lua_pushinteger(L, (lua_Integer)req.len);
                nargs += 1;
                break;
        default:
                break;
        }

        if (ok && call_ref(board.ref_i2c_request, nargs, 2)) {
                result = lua_tointeger(L, -2) == 0 ? _HOST_BOARD_I2C_ACK : _HOST_BOARD_I2C_NACK;

                if (req.type == REQUEST__I2C_WRITE) {
                        done = (size_t)lua_tointeger(L, -1);
                } else if (req.type == REQUEST__I2C_READ) {
                        rdata = lua_tolstring(L, -1, &rlen);
                }
        }

        free(data);

        pthread_mutex_lock(&board.mtx);

        if (board.req.pending && (board.req.seq == req.seq)) {
                if (req.type == REQUEST__I2C_READ) {
                        size_t n = rdata ? (rlen < req.len ? rlen : req.len) : 0;
                        if (n) {
                                memcpy(req.dst, rdata, n);
                        }
                        memset(req.dst + n, 0xFF, req.len - n);
                        if ((result == _HOST_BOARD_I2C_ACK) && (n < req.len)) {
                                result = _HOST_BOARD_I2C_ERROR;
                        }
                }

                board.req.result = result;
                board.req.done = done;
                board.req.pending = false;
                pthread_cond_broadcast(&board.req_cond);
        }

        lua_settop(L, top);
}

//==============================================================================
/**
 * @brief  Handle frame request of the camera interface (board thread). Called
 *         with locked mutex, the mutex is unlocked during Lua call.
 *
 * @param  req          request
 */
//==============================================================================
static void handle_dci_request(const request_t *req)
{
        lua_State *L = board.L;

        pthread_mutex_unlock(&board.mtx);

        int result = -1;
        size_t done = 0;
        const char *frame = NULL;
        size_t flen = 0;
        int top = lua_gettop(L);

        lua_pushinteger(L, req->bus);
        lua_pushinteger(L, (lua_Integer)req->len);

        if (call_ref(board.ref_dci_request, 2, 1)) {
                frame = lua_tolstring(L, -1, &flen);
                if (frame) {
                        result = 0;
                }
        }

        pthread_mutex_lock(&board.mtx);

        if (board.req.pending && (board.req.seq == req->seq)) {
                if (result == 0) {
                        /* frame longer than the buffer is truncated, the length of the whole
                         * frame is returned (the driver reports the truncated frame) */
                        size_t n = (flen < req->len) ? flen : req->len;
                        if (n && req->dst) {
                                memcpy(req->dst, frame, n);
                        }
                        done = flen;
                }

                board.req.result = result;
                board.req.done = done;
                board.req.pending = false;
                pthread_cond_broadcast(&board.req_cond);
        }

        lua_settop(L, top);
}

//==============================================================================
/**
 * @brief  Load board script and API (board thread).
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool board_load(void)
{
        lua_State *L = luaL_newstate();
        if (!L) {
                board_log("unable to create Lua state");
                return false;
        }

        board.L = L;
        luaL_openlibs(L);

        /* internal channels of ADC: temperature sensor 25 C, reference 1.21 V */
        for (int n = 0; n < ADC_COUNT; n++) {
                board.adc_uv[n][16] = 760000;
                board.adc_uv[n][17] = 1210000;
        }

        /* modules are searched in the script directory, in its parent (sim-env) and in directories
         * of the environment variable DNX_SIM_PATH (separated by ':', e.g. sim-env of the workspace
         * for boards of a project which use models of the workspace) */
        char *path = strdup(board.script);
        char *dir = path ? dirname(path) : ".";
        lua_getglobal(L, "package");
        luaL_Buffer lpath;
        luaL_buffinit(L, &lpath);
        lua_pushfstring(L, "%s/?.lua;%s/?/init.lua;%s/../?.lua;%s/../?/init.lua", dir, dir, dir, dir);
        luaL_addvalue(&lpath);

        const char *simpath = getenv("DNX_SIM_PATH");
        while (simpath && *simpath) {
                size_t len = strcspn(simpath, ":");
                if (len > 0) {
                        luaL_addstring(&lpath, ";");
                        luaL_addlstring(&lpath, simpath, len);
                        luaL_addstring(&lpath, "/?.lua;");
                        luaL_addlstring(&lpath, simpath, len);
                        luaL_addstring(&lpath, "/?/init.lua");
                }
                simpath += len;
                if (*simpath == ':') {
                        simpath++;
                }
        }

        luaL_pushresult(&lpath);
        lua_setfield(L, -2, "path");
        lua_pop(L, 1);
        free(path);

        /* primitives */
        static const luaL_Reg PRIMITIVES[] = {
                {"time_ms", l_time_ms},
                {"log", l_log},
                {"drive", l_drive},
                {"level", l_level},
                {"panel_send", l_panel_send},
                {"lcd_new", l_lcd_new},
                {"uart_attach", l_uart_attach},
                {"uart_available", l_uart_available},
                {"uart_send", l_uart_send},
                {"uart_config", l_uart_config},
                {"uart_pending", l_uart_pending},
                {"adc_set", l_adc_set},
                {"adc_get", l_adc_get},
                {"pwm_get", l_pwm_get},
                {"irq_connect", l_irq_connect},
                {"irq_get_counter", l_irq_get_counter},
                {"irq_set_counter", l_irq_set_counter},
                {"eth_attach", l_eth_attach},
                {"eth_send", l_eth_send},
                {"dci_attach", l_dci_attach},
                {NULL, NULL},
        };

        lua_pushcfunction(L, traceback);
        if (luaL_loadbuffer(L, PRELUDE, sizeof(PRELUDE) - 1, "=board-api") != LUA_OK) {
                board_log(lua_tostring(L, -1));
                return false;
        }

        luaL_newlib(L, PRIMITIVES);
        lua_pushinteger(L, I2C_BUSES);
        lua_setfield(L, -2, "I2C_BUSES");
        lua_pushinteger(L, SPI_BUSES);
        lua_setfield(L, -2, "SPI_BUSES");
        lua_pushinteger(L, UART_PORTS);
        lua_setfield(L, -2, "UART_PORTS");
        lua_pushinteger(L, ETH_FRAME_MAX);
        lua_setfield(L, -2, "ETH_FRAME_MAX");
        lua_pushinteger(L, ADC_COUNT);
        lua_setfield(L, -2, "ADC_COUNT");
        lua_pushinteger(L, DCI_COUNT);
        lua_setfield(L, -2, "DCI_COUNT");
        lua_pushinteger(L, ADC_CHANNELS);
        lua_setfield(L, -2, "ADC_CHANNELS");
        lua_pushinteger(L, PWM_COUNT);
        lua_setfield(L, -2, "PWM_COUNT");
        lua_pushinteger(L, PWM_CHANNELS);
        lua_setfield(L, -2, "PWM_CHANNELS");
        lua_pushinteger(L, IRQ_COUNT);
        lua_setfield(L, -2, "IRQ_COUNT");
        lua_pushinteger(L, IRQ_LINES);
        lua_setfield(L, -2, "IRQ_LINES");
        lua_pushinteger(L, _HOST_BOARD_SPI_LSB_FIRST);
        lua_setfield(L, -2, "SPI_LSB_FIRST");
        lua_pushinteger(L, _HOST_BOARD_I2C_ADDR_10BIT);
        lua_setfield(L, -2, "I2C_ADDR_10BIT");
        lua_pushstring(L, board.script);
        lua_setfield(L, -2, "SCRIPT");
        lcd_metatable(L);
        lua_setfield(L, -2, "LCD_METHODS");

        if (lua_pcall(L, 1, 11, 1) != LUA_OK) {
                board_log(lua_tostring(L, -1));
                return false;
        }

        board.ref_pwm_event = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_dci_request = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_eth_event = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_uart_event = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_panel_event = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_spi_request = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_run_exit = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_i2c_request = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_gpio_event = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_run_timers = luaL_ref(L, LUA_REGISTRYINDEX);
        board.ref_next_timeout = luaL_ref(L, LUA_REGISTRYINDEX);
        lua_settop(L, 0);

        /* graphics helpers of models (memory buffers, canvases) */
        board_gfx_open(L);
        lua_setglobal(L, "gfx");

        /* board description */
        lua_pushcfunction(L, traceback);
        if (luaL_loadfile(L, board.script) != LUA_OK) {
                board_log(lua_tostring(L, -1));
                return false;
        }

        if (lua_pcall(L, 0, 0, 1) != LUA_OK) {
                board_log(lua_tostring(L, -1));
                return false;
        }

        lua_settop(L, 0);
        return true;
}

//==============================================================================
/**
 * @brief  Board thread: owns Lua state, handles events and timers.
 */
//==============================================================================
static void *board_thread(void *arg)
{
        (void)arg;

        bool ok = board_load();

        pthread_mutex_lock(&board.mtx);
        board.init_result = ok ? 0 : -1;
        board.init_done = true;
        board.running = ok;
        pthread_cond_broadcast(&board.cond);
        pthread_mutex_unlock(&board.mtx);

        if (!ok) {
                return NULL;
        }

        static event_t events[EVENT_QUEUE_LEN];

        for (;;) {
                double tmo = next_timeout();
                double uart_tmo = uart_next_timeout();
                if ((uart_tmo >= 0) && ((tmo < 0) || (uart_tmo < tmo))) {
                        tmo = uart_tmo;
                }

                pthread_mutex_lock(&board.mtx);

                bool request = board.req.pending && !board.req.taken;

                if (!board.stop && (board.head == board.tail) && !request && !board.uart_kick && !board.eth_kick) {
                        set_phase("waiting for work");
                        if (tmo < 0) {
                                pthread_cond_wait(&board.cond, &board.mtx);
                        } else if (tmo > 0) {
                                struct timespec t;
                                clock_gettime(CLOCK_MONOTONIC, &t);
                                long long ns = (long long)t.tv_nsec + (long long)(tmo * 1e6);
                                t.tv_sec += (time_t)(ns / 1000000000LL);
                                t.tv_nsec = (long)(ns % 1000000000LL);
                                pthread_cond_timedwait(&board.cond, &board.mtx, &t);
                        }
                }

                size_t n = 0;
                while ((board.head != board.tail) && (n < EVENT_QUEUE_LEN)) {
                        events[n++] = board.queue[board.tail];
                        board.tail = (board.tail + 1) % EVENT_QUEUE_LEN;
                }

                size_t lost = board.lost;
                board.lost = 0;
                bool stop = board.stop;
                board.uart_kick = false;
                board.eth_kick = false;

                if (stop) {
                        board.running = false;
                        if (board.req.pending) {
                                board.req.result = _HOST_BOARD_I2C_ERROR;
                                board.req.pending = false;
                                pthread_cond_broadcast(&board.req_cond);
                        }
                }

                pthread_mutex_unlock(&board.mtx);

                if (stop) {
                        for (size_t i = 0; i < n; i++) {
                                free(events[i].text);
                        }

                        call_ref(board.ref_run_exit, 0, 0);

                        pthread_mutex_lock(&board.mtx);
                        board.exit_done = true;
                        pthread_cond_broadcast(&board.cond);
                        pthread_mutex_unlock(&board.mtx);
                        break;
                }

                if (lost) {
                        char msg[64];
                        snprintf(msg, sizeof(msg), "event queue overflow, %zu event(s) lost", lost);
                        board_log(msg);
                }

                set_phase("events of models");
                uint32_t gpio_events = 0;
                for (size_t i = 0; i < n; i++) {
                        switch (events[i].type) {
                        case EVENT__GPIO_OUTPUT:
                                lua_pushinteger(board.L, events[i].port);
                                lua_pushinteger(board.L, events[i].state);
                                lua_pushinteger(board.L, events[i].changed);
                                call_ref(board.ref_gpio_event, 3, 0);
                                gpio_events++;
                                break;

                        case EVENT__PANEL_CONNECT:
                        case EVENT__PANEL_MESSAGE:
                        case EVENT__PANEL_DISCONNECT:
                                lua_pushinteger(board.L, events[i].type - EVENT__PANEL_CONNECT);
                                lua_pushstring(board.L, events[i].text ? events[i].text : "");
                                call_ref(board.ref_panel_event, 2, 0);
                                break;

                        case EVENT__UART_CONFIG:
                                lua_pushinteger(board.L, 1);
                                lua_pushinteger(board.L, events[i].port);
                                lua_pushnil(board.L);
                                call_ref(board.ref_uart_event, 3, 0);
                                break;

                        case EVENT__PWM_OUTPUT:
                                lua_pushinteger(board.L, events[i].port);
                                lua_pushinteger(board.L, events[i].channel);
                                call_ref(board.ref_pwm_event, 2 + push_pwm(board.L, &events[i].pwm), 0);
                                break;
                        }

                        free(events[i].text);
                }

                /* request after events: events were sent by system before request (events
                 * queued after the queue was read are handled first in the next loop) */
                pthread_mutex_lock(&board.mtx);
                board.gpio_handled += gpio_events;
                if (board.req.pending && !board.req.taken && (board.head == board.tail)) {
                        set_phase("request of system");
                        handle_request();
                }
                pthread_mutex_unlock(&board.mtx);

                set_phase("UART data of models");
                uart_deliver();
                set_phase("ETH frames of models");
                eth_deliver();
                set_phase("timers of models");
                call_ref(board.ref_run_timers, 0, 0);
                set_phase("timeouts of models");
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Queue event for board thread. Called with locked mutex. Text of lost
 *         event is freed.
 *
 * @param  ev           event
 */
//==============================================================================
static void queue_event(const event_t *ev)
{
        size_t next = (board.head + 1) % EVENT_QUEUE_LEN;
        if (next != board.tail) {
                board.queue[board.head] = *ev;
                board.head = next;
                pthread_cond_broadcast(&board.cond);
        } else {
                free(ev->text);
                board.lost++;
        }
}

//==============================================================================
/**
 * @brief  Queue panel event (panel thread).
 *
 * @param  type         event type
 * @param  text         message (copied, can be NULL)
 */
//==============================================================================
static void queue_panel_event(event_type_t type, const char *text)
{
        event_t ev = {.type = type, .text = text ? strdup(text) : NULL};

        pthread_mutex_lock(&board.mtx);
        if (board.running) {
                queue_event(&ev);
        } else {
                free(ev.text);
        }
        pthread_mutex_unlock(&board.mtx);
}

//==============================================================================
/**
 * @brief  Panel thread: accepts panel connection (one at a time) and queues
 *         received lines as events of board thread.
 */
//==============================================================================
static void *panel_thread(void *arg)
{
        (void)arg;

        static char line[PANEL_LINE_MAX];

        for (;;) {
                int fd = accept4(board.panel_listen, NULL, NULL, SOCK_CLOEXEC);
                if (fd < 0) {
                        if (errno == EINTR || errno == ECONNABORTED) {
                                continue;
                        }
                        break;
                }

                struct timeval tmo = {.tv_sec = PANEL_SEND_TMO / 1000,
                                      .tv_usec = (PANEL_SEND_TMO % 1000) * 1000};
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tmo, sizeof(tmo));

                pthread_mutex_lock(&board.mtx);
                board.panel_client = fd;
                board.panel_conn++;
                pthread_mutex_unlock(&board.mtx);

                queue_panel_event(EVENT__PANEL_CONNECT, NULL);

                size_t len = 0;
                bool skip = false; /* too long line is dropped */

                for (;;) {
                        char buf[512];
                        ssize_t r = recv(fd, buf, sizeof(buf), 0);
                        if (r < 0 && errno == EINTR) {
                                continue;
                        }
                        if (r <= 0) {
                                break;
                        }

                        for (ssize_t i = 0; i < r; i++) {
                                char ch = buf[i];
                                if (ch == '\n') {
                                        if (!skip && (len > 0)) {
                                                if (line[len - 1] == '\r') {
                                                        len--;
                                                }
                                                line[len] = '\0';
                                                queue_panel_event(EVENT__PANEL_MESSAGE, line);
                                        }
                                        len = 0;
                                        skip = false;
                                } else if (len < sizeof(line) - 1) {
                                        line[len++] = ch;
                                } else {
                                        skip = true;
                                }
                        }
                }

                pthread_mutex_lock(&board.mtx);
                board.panel_client = -1;
                pthread_mutex_unlock(&board.mtx);

                close(fd);
                queue_panel_event(EVENT__PANEL_DISCONNECT, NULL);
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Base64 encoding.
 *
 * @param  src          data
 * @param  len          data length
 * @param  dst          destination (4 * ((len + 2) / 3) bytes)
 *
 * @return Length of encoded data.
 */
//==============================================================================
static size_t base64(const uint8_t *src, size_t len, char *dst)
{
        static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        char *p = dst;

        for (size_t i = 0; i < len; i += 3) {
                uint32_t v = (uint32_t)src[i] << 16;
                if (i + 1 < len) v |= (uint32_t)src[i + 1] << 8;
                if (i + 2 < len) v |= src[i + 2];

                *p++ = T[(v >> 18) & 63];
                *p++ = T[(v >> 12) & 63];
                *p++ = (i + 1 < len) ? T[(v >> 6) & 63] : '=';
                *p++ = (i + 2 < len) ? T[v & 63] : '=';
        }

        return (size_t)(p - dst);
}

//==============================================================================
/**
 * @brief  Send changed lines of LCD to the panel (LCD thread).
 *         Message: {"t":"lcd","id":"<id>","w":<width>,"h":<height>,
 *         "fmt":"<format>","bg":[r,g,b],"y":<first line>,"n":<lines>,
 *         "data":"<base64>"}, LCD without framebuffer: "w":0.
 *
 * @param  lcd          LCD slot
 * @param  force        all lines are sent
 *
 * @return false when the message cannot be sent (connection is closed).
 */
//==============================================================================
static bool lcd_send(lcd_t *lcd, bool force)
{
        char head[192];
        int first = -1, last = -1;
        size_t line = 0;

        pthread_mutex_lock(&board.lcd.mtx);

        if (lcd->version != lcd->sent_version) {
                lcd->sent_version = lcd->version;
                force = true;
        }

        if (lcd->id[0] == '\0') {
                pthread_mutex_unlock(&board.lcd.mtx);
                return true;
        }

        if (!lcd->fb) {
                snprintf(head, sizeof(head), "{\"t\":\"lcd\",\"id\":\"%s\",\"w\":0,\"h\":0}", lcd->id);
                pthread_mutex_unlock(&board.lcd.mtx);

                if (force || !lcd->sent_empty) {
                        const char *msg = head;
                        size_t len = strlen(msg);
                        lcd->sent_empty = panel_write(&msg, &len, 1);
                        return lcd->sent_empty;
                }

                return true;
        }

        lcd->sent_empty = false;

        int fmt = lcd->format;
        line = (size_t)lcd->width * LCD_PIXEL_SIZE[fmt];
        size_t size = line * lcd->height;

        if (size != lcd->shadow_size) {
                free(lcd->shadow);
                free(lcd->enc);
                lcd->shadow = malloc(size);
                lcd->enc = malloc(4 * ((size + 2) / 3) + 1);
                lcd->shadow_size = (lcd->shadow && lcd->enc) ? size : 0;
                force = true;
        }

        if (lcd->shadow_size) {
                for (int y = 0; y < lcd->height; y++) {
                        const uint8_t *src = lcd->fb + (size_t)y * line;
                        uint8_t *dst = lcd->shadow + (size_t)y * line;
                        if (force || (memcmp(src, dst, line) != 0)) {
                                memcpy(dst, src, line);
                                if (first < 0) first = y;
                                last = y;
                        }
                }
        }

        snprintf(head, sizeof(head),
                 "{\"t\":\"lcd\",\"id\":\"%s\",\"w\":%u,\"h\":%u,\"fmt\":\"%s\",\"bg\":[%u,%u,%u],"
                 "\"y\":%d,\"n\":%d,\"data\":\"",
                 lcd->id, lcd->width, lcd->height, LCD_FORMAT[fmt], lcd->bg[0], lcd->bg[1], lcd->bg[2], first,
                 last - first + 1);

        pthread_mutex_unlock(&board.lcd.mtx);

        /* shadow is used only by this thread, sending can take time */
        if (first >= 0) {
                size_t len = base64(lcd->shadow + (size_t)first * line, (size_t)(last - first + 1) * line, lcd->enc);
                const char *part[] = {head, lcd->enc, "\"}"};
                const size_t psize[] = {strlen(head), len, 2};
                return panel_write(part, psize, 3);
        }

        return true;
}

//==============================================================================
/**
 * @brief  LCD thread: sends changed lines of LCDs (LTDC driver and LCDs of
 *         board models) to the panel. All lines are sent after connection
 *         and after framebuffer change (attach).
 */
//==============================================================================
static void *lcd_thread(void *arg)
{
        (void)arg;

        unsigned conn = 0;

        for (;;) {
                struct timespec t = {.tv_sec = 0, .tv_nsec = LCD_REFRESH_MS * 1000000L};
                nanosleep(&t, NULL);

                pthread_mutex_lock(&board.mtx);
                bool connected = (board.panel_client >= 0);
                unsigned cur_conn = board.panel_conn;
                pthread_mutex_unlock(&board.mtx);

                if (!connected) {
                        continue;
                }

                bool force = (cur_conn != conn);
                conn = cur_conn;

                for (int i = 0; i < LCD_MAX; i++) {
                        if (!lcd_send(&board.lcd.slot[i], force)) {
                                conn = 0; /* all lines after reconnection */
                                break;
                        }
                }
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  LCD framebuffer of LTDC driver is shown by the panel (LCD "ltdc").
 */
//==============================================================================
void _host_board_lcd_attach(const void *fb, uint16_t width, uint16_t height, int format, uint8_t bg_r,
                            uint8_t bg_g, uint8_t bg_b)
{
        if ((format < 0) || (format >= LCD_FORMATS)) {
                fb = NULL;
        }

        pthread_mutex_lock(&board.lcd.mtx);
        lcd_t *lcd = &board.lcd.slot[0];
        lcd->fb = fb;
        lcd->width = fb ? width : 0;
        lcd->height = fb ? height : 0;
        lcd->format = fb ? format : 0;
        lcd->bg[0] = bg_r;
        lcd->bg[1] = bg_g;
        lcd->bg[2] = bg_b;
        lcd->version++;
        pthread_mutex_unlock(&board.lcd.mtx);
}

//==============================================================================
/**
 * @brief  Create panel socket and start panel thread.
 *
 * @return 0 on success, otherwise -1.
 */
//==============================================================================
static int panel_start(void)
{
        struct sockaddr_un addr = {.sun_family = AF_UNIX};

        if (strlen(board.panel_path) >= sizeof(addr.sun_path)) {
                fprintf(stderr, "board: panel socket path is too long: %s\n", board.panel_path);
                return -1;
        }

        strcpy(addr.sun_path, board.panel_path);

        board.panel_listen = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (board.panel_listen < 0) {
                perror("board: panel socket");
                return -1;
        }

        unlink(board.panel_path);

        if (  (bind(board.panel_listen, (struct sockaddr *)&addr, sizeof(addr)) != 0)
           || (listen(board.panel_listen, 1) != 0) ) {
                fprintf(stderr, "board: panel socket %s: %s\n", board.panel_path, strerror(errno));
                close(board.panel_listen);
                board.panel_listen = -1;
                return -1;
        }

        int err = pthread_create(&board.panel_thread, NULL, panel_thread, NULL);
        if (err) {
                fprintf(stderr, "board: unable to create panel thread: %s\n", strerror(err));
                close(board.panel_listen);
                board.panel_listen = -1;
                unlink(board.panel_path);
                return -1;
        }

        err = pthread_create(&board.lcd.thread, NULL, lcd_thread, NULL);
        if (err) {
                fprintf(stderr, "board: unable to create LCD thread: %s\n", strerror(err));
        }

        board.panel_started = true;
        return 0;
}

//==============================================================================
/**
 * @brief  Load board description and start board model.
 *
 * @param  script       board description file
 *
 * @return 0 on success, otherwise -1.
 */
//==============================================================================
int _host_board_init(const char *script, const char *panel)
{
        board.script = script;
        board.panel_path = panel;
        clock_gettime(CLOCK_MONOTONIC, &board.t0);

        /* timeouts of conditions use monotonic clock: change of host time (NTP, resume
         * from suspend) does not end waiting (request timeout) or delay timers of models */
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        pthread_cond_init(&board.cond, &attr);
        pthread_cond_init(&board.req_cond, &attr);
        pthread_condattr_destroy(&attr);

        /* board thread does not handle any signal (scheduler signals are sent to tasks) */
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        int err = pthread_create(&board.thread, NULL, board_thread, NULL);
        pthread_sigmask(SIG_SETMASK, &old, NULL);

        if (err) {
                fprintf(stderr, "board: unable to create thread: %s\n", strerror(err));
                return -1;
        }

        pthread_mutex_lock(&board.mtx);
        while (!board.init_done) {
                pthread_cond_wait(&board.cond, &board.mtx);
        }
        int result = board.init_result;
        pthread_mutex_unlock(&board.mtx);

        if (result != 0) {
                pthread_join(board.thread, NULL);
                fprintf(stderr, "board: unable to load %s\n", script);

        } else if (panel) {
                pthread_sigmask(SIG_SETMASK, &all, &old);
                result = panel_start();
                pthread_sigmask(SIG_SETMASK, &old, NULL);

                if (result != 0) {
                        _host_board_exit();
                }
        }

        return result;
}

//==============================================================================
/**
 * @brief  Stop board model.
 */
//==============================================================================
void _host_board_exit(void)
{
        pthread_mutex_lock(&board.mtx);

        if (board.init_done && (board.init_result == 0) && !board.stop) {
                board.stop = true;
                board.running = false;
                pthread_cond_broadcast(&board.cond);

                /* wait for exit handlers of board */
                struct timespec t;
                clock_gettime(CLOCK_MONOTONIC, &t);
                t.tv_sec += 2;

                while (!board.exit_done) {
                        if (pthread_cond_timedwait(&board.cond, &board.mtx, &t) == ETIMEDOUT) {
                                break;
                        }
                }
        }

        int client = board.panel_client;

        pthread_mutex_unlock(&board.mtx);

        /* panel sees end of connection, socket file is removed */
        if (board.panel_started) {
                if (client >= 0) {
                        shutdown(client, SHUT_RDWR);
                }
                unlink(board.panel_path);
        }
}

//==============================================================================
/**
 * @brief  Wait until the board thread handles GPIO events queued by the system
 *         (pins driven by models are then valid for the current output state).
 *
 * @param  limit        number of not handled events which can be left
 */
//==============================================================================
static void gpio_sync(uint32_t limit)
{
        pthread_mutex_lock(&board.mtx);
        bool wait = board.running && ((board.gpio_queued - board.gpio_handled) > limit);
        pthread_mutex_unlock(&board.mtx);

        if (wait) {
                request(&(request_t){.type = REQUEST__GPIO_SYNC});
        }
}

//==============================================================================
/**
 * @brief  GPIO output state was changed by system (event is queued).
 *
 * @param  port         port index
 * @param  state        port output state
 * @param  changed      mask of changed pins
 */
//==============================================================================
void _host_board_gpio_output(int port, uint32_t state, uint32_t changed)
{
        if ((port < 0) || (port >= GPIO_PORTS)) {
                return;
        }

        /* fast changes (bus generated by software): events are not lost, system waits for models */
        gpio_sync(EVENT_QUEUE_LEN / 2);

        pthread_mutex_lock(&board.mtx);

        uint32_t before = port_level(port);
        board.out_state[port] = state;
        count_edges(port, before);

        size_t lost = board.lost;
        queue_event(&(event_t){
                .type = EVENT__GPIO_OUTPUT,
                .port = port,
                .state = state,
                .changed = changed,
        });
        if (board.lost == lost) {
                board.gpio_queued++;
        }

        pthread_mutex_unlock(&board.mtx);
}

//==============================================================================
/**
 * @brief  Get state of GPIO pins driven by board.
 *
 * @param  port         port index
 * @param  level        levels of driven pins
 *
 * @return Mask of pins driven by board.
 */
//==============================================================================
uint32_t _host_board_gpio_input(int port, uint32_t *level)
{
        if ((port < 0) || (port >= GPIO_PORTS)) {
                *level = 0;
                return 0;
        }

        /* reaction of models to outputs changed before the read */
        gpio_sync(0);

        pthread_mutex_lock(&board.mtx);
        uint32_t mask = board.drive_mask[port];
        *level = board.drive_level[port] & mask;
        pthread_mutex_unlock(&board.mtx);

        return mask;
}

//==============================================================================
/**
 * @brief  Get voltage of ADC channel set by board.
 *
 * @param  adc          converter number
 * @param  channel      channel (16: temperature sensor, 17: internal reference)
 * @param  uv           voltage [uV]
 *
 * @return 0 on success, -1 if converter or channel does not exist.
 */
//==============================================================================
int _host_board_adc_read(int adc, int channel, uint32_t *uv)
{
        if ((adc < 0) || (adc >= ADC_COUNT) || (channel < 0) || (channel >= ADC_CHANNELS)) {
                return -1;
        }

        pthread_mutex_lock(&board.mtx);
        *uv = board.adc_uv[adc][channel];
        pthread_mutex_unlock(&board.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Number of pulses counted on an IRQ line.
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  count        number of pulses counted on the line
 *
 * @return 0 on success, -1 if controller or line does not exist.
 */
//==============================================================================
int _host_board_irq_counter(int irq, int line, uint32_t *count)
{
        if ((irq < 0) || (irq >= IRQ_COUNT) || (line < 0) || (line >= IRQ_LINES)) {
                return -1;
        }

        pthread_mutex_lock(&board.mtx);
        *count = board.irq[irq][line].counter;
        pthread_mutex_unlock(&board.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Trigger of an IRQ line: edges of the connected pin that are counted.
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  falling      falling edge is counted
 * @param  rising       rising edge is counted
 */
//==============================================================================
void _host_board_irq_configure(int irq, int line, bool falling, bool rising)
{
        if ((irq < 0) || (irq >= IRQ_COUNT) || (line < 0) || (line >= IRQ_LINES)) {
                return;
        }

        pthread_mutex_lock(&board.mtx);
        board.irq[irq][line].falling = falling;
        board.irq[irq][line].rising = rising;
        pthread_mutex_unlock(&board.mtx);
}

//==============================================================================
/**
 * @brief  Port of the pin connected to an IRQ line selected by system.
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  port         port index, -1: pin connected by board script
 *
 * @return 0 on success, -1 if controller, line or port does not exist.
 */
//==============================================================================
int _host_board_irq_connect(int irq, int line, int port)
{
        if ((irq < 0) || (irq >= IRQ_COUNT) || (line < 0) || (line >= IRQ_LINES) || (port < -1) ||
                (port >= GPIO_PORTS)) {
                return -1;
        }

        pthread_mutex_lock(&board.mtx);
        board.irq[irq][line].sys_port = port + 1;
        pthread_mutex_unlock(&board.mtx);

        return 0;
}

//==============================================================================
/**
 * @brief  Software trigger of an IRQ line (counted when the line is enabled).
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 */
//==============================================================================
void _host_board_irq_trigger(int irq, int line)
{
        if ((irq < 0) || (irq >= IRQ_COUNT) || (line < 0) || (line >= IRQ_LINES)) {
                return;
        }

        pthread_mutex_lock(&board.mtx);
        if (board.irq[irq][line].falling || board.irq[irq][line].rising) {
                board.irq[irq][line].counter++;
        }
        pthread_mutex_unlock(&board.mtx);
}

//==============================================================================
/**
 * @brief  Settings of PWM channel were changed by system (event is queued when
 *         settings differ from the current ones).
 *
 * @param  pwm          PWM timer number
 * @param  channel      channel
 * @param  enabled      channel is enabled
 * @param  clock        timer clock [Hz]
 * @param  prescaler    timer prescaler (1..65536)
 * @param  reload       timer reload value (top)
 * @param  value        PWM value
 */
//==============================================================================
void _host_board_pwm_output(int pwm, int channel, bool enabled, uint32_t clock, uint32_t prescaler, uint32_t reload,
        uint32_t value)
{
        if ((pwm < 0) || (pwm >= PWM_COUNT) || (channel < 0) || (channel >= PWM_CHANNELS)) {
                return;
        }

        pthread_mutex_lock(&board.mtx);

        pwm_channel_t *ch = &board.pwm[pwm][channel];

        if ((ch->enabled != enabled) || (ch->clock != clock) || (ch->prescaler != prescaler) ||
                (ch->reload != reload) || (ch->value != value)) {

                ch->enabled = enabled;
                ch->clock = clock;
                ch->prescaler = prescaler;
                ch->reload = reload;
                ch->value = value;

                queue_event(&(event_t) {
                        .type = EVENT__PWM_OUTPUT,
                        .port = pwm,
                        .channel = channel,
                        .pwm = *ch,
                });
        }

        pthread_mutex_unlock(&board.mtx);
}

//==============================================================================
/**
 * @brief  Send request to board thread and wait for result.
 *
 * @param  req          request (input fields)
 *
 * @return Request result.
 */
//==============================================================================
static int request(request_t *req)
{
        int result = _HOST_BOARD_I2C_ERROR;
        bool timeout = false;

        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        t.tv_sec += REQUEST_TIMEOUT / 1000;
        t.tv_nsec += (REQUEST_TIMEOUT % 1000) * 1000000L;
        if (t.tv_nsec >= 1000000000L) {
                t.tv_sec++;
                t.tv_nsec -= 1000000000L;
        }

        /* mutexes are locked with the same timeout (pthread_mutex_timedlock() uses
         * real time clock): system never waits without limit in the critical section */
        struct timespec rt;
        clock_gettime(CLOCK_REALTIME, &rt);
        rt.tv_sec += REQUEST_TIMEOUT / 1000;
        rt.tv_nsec += (REQUEST_TIMEOUT % 1000) * 1000000L;
        if (rt.tv_nsec >= 1000000000L) {
                rt.tv_sec++;
                rt.tv_nsec -= 1000000000L;
        }

        const char *busy = NULL;
        if (pthread_mutex_timedlock(&board.req_mtx, &rt) != 0) {
                busy = "previous request is not finished";
        } else if (pthread_mutex_timedlock(&board.mtx, &rt) != 0) {
                pthread_mutex_unlock(&board.req_mtx);
                busy = "board mutex is locked";
        }

        if (busy) {
                char msg[160];
                snprintf(msg, sizeof(msg), "request timeout (%s, board thread: %s for %.0f ms)", busy,
                        board.phase ? board.phase : "?", time_ms() - board.phase_t);
                board_log(msg);
                return result;
        }

        if (board.running) {
                uint32_t seq = board.req.seq + 1;
                board.req = *req;
                board.req.seq = seq;
                board.req.pending = true;
                board.req.taken = false;
                pthread_cond_broadcast(&board.cond);

                while (board.req.pending) {
                        if (pthread_cond_timedwait(&board.req_cond, &board.mtx, &t) == ETIMEDOUT) {
                                if (board.req.pending) {
                                        board.req.pending = false;
                                        timeout = true;
                                }
                                break;
                        }
                }

                if (!timeout) {
                        result = board.req.result;
                        req->done = board.req.done;
                }
        }

        pthread_mutex_unlock(&board.mtx);
        pthread_mutex_unlock(&board.req_mtx);

        if (timeout) {
                char msg[160];
                snprintf(msg, sizeof(msg), "request timeout (board does not respond, board thread: %s for %.0f ms)",
                        board.phase ? board.phase : "?", time_ms() - board.phase_t);
                board_log(msg);
        }

        return result;
}

//==============================================================================
/**
 * @brief  SPI master: full duplex transfer.
 */
//==============================================================================
int _host_board_spi_transfer(int bus, const uint8_t *tx, uint8_t *rx, size_t count, uint8_t fill, unsigned flags)
{
        if ((bus < 0) || (bus >= SPI_BUSES) || (count == 0)) {
                if (rx) {
                        memset(rx, 0xFF, count);
                }
                return (count == 0) ? 0 : -1;
        }

        request_t req = {.type = REQUEST__SPI_TRANSFER, .bus = bus, .src = tx, .dst = rx, .len = count,
                         .fill = fill, .flags = flags};
        return request(&req);
}

//==============================================================================
/**
 * @brief  Check if camera model is attached to camera interface.
 */
//==============================================================================
bool _host_board_dci_attached(int dci)
{
        bool attached = false;

        if ((dci >= 0) && (dci < DCI_COUNT)) {
                pthread_mutex_lock(&board.mtx);
                attached = board.dci_attached[dci];
                pthread_mutex_unlock(&board.mtx);
        }

        return attached;
}

//==============================================================================
/**
 * @brief  Camera interface: capture frame of the camera model.
 */
//==============================================================================
int _host_board_dci_capture(int dci, void *buf, size_t size, size_t *len)
{
        *len = 0;

        if ((dci < 0) || (dci >= DCI_COUNT) || (size == 0)) {
                return -1;
        }

        request_t req = {.type = REQUEST__DCI_CAPTURE, .bus = dci, .dst = buf, .len = size};
        int result = request(&req);

        if (result == 0) {
                *len = req.done;
        }

        return result;
}

//==============================================================================
/**
 * @brief  I2C master: START or repeated START condition.
 */
//==============================================================================
int _host_board_i2c_start(int bus)
{
        if ((bus < 0) || (bus >= I2C_BUSES)) {
                return _HOST_BOARD_I2C_ERROR;
        }

        request_t req = {.type = REQUEST__I2C_START, .bus = bus};
        return request(&req);
}

//==============================================================================
/**
 * @brief  I2C master: send device address.
 */
//==============================================================================
int _host_board_i2c_address(int bus, uint16_t address, bool read)
{
        if ((bus < 0) || (bus >= I2C_BUSES)) {
                return _HOST_BOARD_I2C_NACK;
        }

        request_t req = {.type = REQUEST__I2C_ADDRESS, .bus = bus, .address = address, .read = read};
        return request(&req);
}

//==============================================================================
/**
 * @brief  I2C master: transmit bytes to selected device.
 */
//==============================================================================
int _host_board_i2c_write(int bus, const uint8_t *src, size_t count, size_t *written)
{
        *written = 0;

        if ((bus < 0) || (bus >= I2C_BUSES)) {
                return _HOST_BOARD_I2C_NACK;
        }

        request_t req = {.type = REQUEST__I2C_WRITE, .bus = bus, .src = src, .len = count};
        int result = request(&req);
        if (result != _HOST_BOARD_I2C_ERROR) {
                *written = req.done;
        }

        return result;
}

//==============================================================================
/**
 * @brief  I2C master: receive bytes from selected device.
 */
//==============================================================================
int _host_board_i2c_read(int bus, uint8_t *dst, size_t count)
{
        if ((bus < 0) || (bus >= I2C_BUSES)) {
                memset(dst, 0xFF, count);
                return _HOST_BOARD_I2C_NACK;
        }

        request_t req = {.type = REQUEST__I2C_READ, .bus = bus, .dst = dst, .len = count};
        return request(&req);
}

//==============================================================================
/**
 * @brief  I2C master: STOP condition.
 */
//==============================================================================
void _host_board_i2c_stop(int bus)
{
        if ((bus >= 0) && (bus < I2C_BUSES)) {
                request_t req = {.type = REQUEST__I2C_STOP, .bus = bus};
                request(&req);
        }
}

//==============================================================================
/**
 * @brief  Allow connection of UART to board model.
 *
 * @param  port         UART index
 * @param  allowed      true: board model can be connected
 */
//==============================================================================
void _host_board_uart_allow(int port, bool allowed)
{
        if ((port >= 0) && (port < UART_PORTS)) {
                pthread_mutex_lock(&board.uart_mtx);
                board.uart[port].allowed = allowed;
                uart_set_config(&board.uart[port], 115200, 0, 1);
                pthread_mutex_unlock(&board.uart_mtx);
        }
}

//==============================================================================
/**
 * @brief  Check if UART is connected to board model.
 *
 * @param  port         UART index
 *
 * @return true if board model is attached to UART.
 */
//==============================================================================
bool _host_board_uart_attached(int port)
{
        bool attached = false;

        if ((port >= 0) && (port < UART_PORTS)) {
                pthread_mutex_lock(&board.uart_mtx);
                attached = board.uart[port].attached;
                pthread_mutex_unlock(&board.uart_mtx);
        }

        return attached;
}

//==============================================================================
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
//==============================================================================
int _host_board_uart_configure(int port, uint32_t baud, int parity, int stop_bits)
{
        if ((port < 0) || (port >= UART_PORTS) || (baud == 0) || (parity < 0) || (parity > 2) || (stop_bits < 1) ||
                (stop_bits > 2)) {
                return EINVAL;
        }

        pthread_mutex_lock(&board.uart_mtx);
        uart_set_config(&board.uart[port], baud, parity, stop_bits);
        bool attached = board.uart[port].attached;
        pthread_mutex_unlock(&board.uart_mtx);

        if (attached) {
                event_t ev = {.type = EVENT__UART_CONFIG, .port = port};
                pthread_mutex_lock(&board.mtx);
                if (board.running) {
                        queue_event(&ev);
                }
                pthread_mutex_unlock(&board.mtx);
        }

        return 0;
}

//==============================================================================
/**
 * @brief  UART: data received by system (sent by board model).
 *
 * @param  port         UART index
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Number of read bytes (0: no data).
 */
//==============================================================================
int _host_board_uart_read(int port, void *buf, size_t len)
{
        if ((port < 0) || (port >= UART_PORTS)) {
                return 0;
        }

        pthread_mutex_lock(&board.uart_mtx);
        uart_port_t *u = &board.uart[port];
        double now = time_ms();
        uart_overrun(u, now);
        size_t n = fifo_get(&u->rx, buf, len, now);
        if (n > 0) {
                u->overrun = 0;
                u->overrun_reported = false;
        }
        pthread_mutex_unlock(&board.uart_mtx);

        return (int)n;
}

//==============================================================================
/**
 * @brief  UART: data transmitted by system (received by board model).
 *
 * @param  port         UART index
 * @param  buf          data
 * @param  len          number of bytes
 *
 * @return Number of accepted bytes.
 */
//==============================================================================
int _host_board_uart_write(int port, const void *buf, size_t len)
{
        if ((port < 0) || (port >= UART_PORTS)) {
                return (int)len;
        }

        const uint8_t *src = buf;
        size_t n = 0;

        pthread_mutex_lock(&board.uart_mtx);
        uart_port_t *u = &board.uart[port];
        if (!u->attached) {
                n = len; /* not connected: data is dropped */
        } else {
                double now = time_ms();
                if (u->tx_line < now) {
                        u->tx_line = now;
                }
                for (; n < len; n++) {
                        if (u->timing && (u->tx_line >= now + UART_TX_WINDOW)) {
                                break; /* transmitter busy */
                        }
                        double at = u->timing ? (u->tx_line + u->char_ms) : now;
                        if (!fifo_put(&u->tx, src[n], at)) {
                                break;
                        }
                        if (u->timing) {
                                u->tx_line = at;
                        }
                }
        }
        bool kick = u->attached && (n > 0);
        pthread_mutex_unlock(&board.uart_mtx);

        if (kick) {
                pthread_mutex_lock(&board.mtx);
                board.uart_kick = true;
                pthread_cond_broadcast(&board.cond);
                pthread_mutex_unlock(&board.mtx);
        }

        return (int)n;
}

//==============================================================================
/**
 * @brief  Check if Ethernet model is attached by board script.
 *
 * @return true if board script attached Ethernet model.
 */
//==============================================================================
bool _host_board_eth_attached(void)
{
        pthread_mutex_lock(&board.eth_mtx);
        bool attached = board.eth_attached;
        pthread_mutex_unlock(&board.eth_mtx);

        return attached;
}

//==============================================================================
/**
 * @brief  Ethernet: frame of the network (sent by system or received by host
 *         TAP interface) is delivered to models.
 *
 * @param  frame        frame
 * @param  len          frame length
 */
//==============================================================================
void _host_board_eth_input(const void *frame, size_t len)
{
        pthread_mutex_lock(&board.eth_mtx);
        bool queued = board.eth_attached && eth_put(&board.eth_in, frame, len);
        pthread_mutex_unlock(&board.eth_mtx);

        if (queued) {
                pthread_mutex_lock(&board.mtx);
                board.eth_kick = true;
                pthread_cond_broadcast(&board.cond);
                pthread_mutex_unlock(&board.mtx);
        }
}

//==============================================================================
/**
 * @brief  Ethernet: frame sent by models to the network (system and host TAP
 *         interface).
 *
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Frame length, 0 if there is no frame.
 */
//==============================================================================
int _host_board_eth_output(void *buf, size_t len)
{
        pthread_mutex_lock(&board.eth_mtx);
        size_t n = eth_get(&board.eth_out, buf, len);
        pthread_mutex_unlock(&board.eth_mtx);

        return (int)n;
}

/*==============================================================================
  End of file
==============================================================================*/
