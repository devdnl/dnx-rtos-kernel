/*=========================================================================*//**
@file    usbd_lld.c

@author  Daniel Zorychta

@brief   USB device driver: simulator (USB/IP protocol).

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
         file: doc/license.txt.


*//*==========================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "../usbd_lld.h"
#include "tusb.h"
#include "device/dcd.h"
#include "cpu/posix/host/host.h"

/*
 * USB peripheral of the simulator: the host is connected by USB/IP protocol
 * (simulator option --usbip), e.g. Linux:
 *
 *      modprobe vhci-hcd
 *      usbip attach -r 127.0.0.1 -b 1-1
 *
 * The service thread is the bus: it receives requests of the host (URB) and
 * completes them by transfers of endpoints started by USB stack.
 */

/*==============================================================================
  Local macros
==============================================================================*/
#define EP_COUNT         16
#define POLL_IDLE_MS     20 /* host is not connected */
#define POLL_MS          1
#define THREAD_STOP_MS   1000
#define URB_SIZE_MAX     (1024 * 1024)
#define BUS_ID           "1-1"
#define USBIP_VERSION    0x0111
#define OP_REQ_DEVLIST   0x8005
#define OP_REP_DEVLIST   0x0005
#define OP_REQ_IMPORT    0x8003
#define OP_REP_IMPORT    0x0003
#define CMD_SUBMIT       1
#define CMD_UNLINK       2
#define RET_SUBMIT       3
#define RET_UNLINK       4
#define OP_HEADER_SIZE   8
#define URB_HEADER_SIZE  48
#define BUS_ID_SIZE      32
#define DEVICE_DESC_SIZE 312
#define DEV_SPEED_FULL   2
#define DEV_SPEED_HIGH   3
/* status of request: errno values of Linux */
#define LINUX_EPIPE      (-32)
#define LINUX_ECONNRESET (-104)

/*==============================================================================
  Local object types
==============================================================================*/
/* request of the host */
typedef struct urb {
        struct urb *next;
        u32_t seqnum;
        u32_t len; /* size of data buffer */
        u32_t pos; /* transferred data */
        u8_t ep;
        bool in;
        bool active; /* control transfer is started */
        u8_t setup[8];
        u8_t data[];
} urb_t;

/* transfer started by USB stack */
typedef struct {
        u8_t *buf;
        u16_t total;
        u16_t done;
        u16_t mps;
        volatile bool active;
        bool stalled;
} ep_xfer_t;

typedef struct {
        ep_xfer_t ep[EP_COUNT][2]; /* [number][direction] */
        urb_t *urbs;               /* in order of reception */
        ksem_t *stopped;
        tid_t thread;
        volatile bool run;
        volatile bool pullup;
        bool attached; /* device is imported by the host */
} dcd_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int service(void *arg);
static bool handle_operation(void);
static bool receive_urb(void);
static bool process_urbs(void);
static bool process_control(urb_t *urb, i32_t *status);
static bool process_data(urb_t *urb, i32_t *status);
static bool xfer_ready(u8_t ep, u8_t dir);
static void xfer_complete(u8_t ep, u8_t dir);
static void detach(void);
static void close_endpoints(u8_t first);
static bool read_all(void *buf, size_t len);
static bool write_all(const void *buf, size_t len);
static bool send_urb_status(const urb_t *urb, i32_t status);
static size_t make_device_desc(u8_t *buf, bool interfaces);
static void put16(u8_t *buf, u16_t val);
static void put32(u8_t *buf, u32_t val);
static u32_t get32(const u8_t *buf);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USBD);

static const _thread_attr_t THREAD_ATTR = {
        .stack_depth = _STACK_DEPTH_LOW,
        .priority = _PRIORITY_NORMAL,
        .detached = true,
};

static dcd_t dcd;
static bool high_speed;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function prepares the peripheral.
 *
 * @param  cfg          configuration of device
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USBD_LLD__init(const USBD_config_t *cfg, u8_t *rhport)
{
        high_speed = _USBD_LLD__is_high_speed(cfg);
        *rhport = 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function disables the peripheral.
 */
//==============================================================================
void _USBD_LLD__release(void)
{
}

//==============================================================================
/**
 * @brief  Function connects or disconnects the device (done by USB stack).
 *
 * @param  connect      true: connect
 */
//==============================================================================
void _USBD_LLD__connect(bool connect)
{
        UNUSED_ARG1(connect);
}

//==============================================================================
/**
 * @brief  Function returns number of endpoint numbers of the port (without 0).
 *
 * @param  port         port (not used)
 *
 * @return Number of endpoints, 0 when simulator option --usbip is not used.
 */
//==============================================================================
u8_t _USBD_LLD__get_endpoints(USBD_port_t port)
{
        UNUSED_ARG1(port);

        return _host_usbip_is_available() ? (EP_COUNT - 1) : 0;
}

//==============================================================================
/**
 * @brief  Function checks if device can work at high speed.
 *
 * @param  cfg          configuration of device
 *
 * @return If high speed is supported then true is returned.
 */
//==============================================================================
bool _USBD_LLD__is_high_speed(const USBD_config_t *cfg)
{
        return TUD_OPT_HIGH_SPEED && (cfg->port == USBD_PORT__HS) && (cfg->speed == USBD_SPEED__HIGH);
}

//==============================================================================
/**
 * @brief  Function sets maximal speed of the peripheral.
 *
 * @param  cfg          configuration of device
 */
//==============================================================================
void _USBD_LLD__set_speed(const USBD_config_t *cfg)
{
        UNUSED_ARG1(cfg); /* set by _USBD_LLD__init() */
}

//==============================================================================
/**
 * @brief  Function returns unique ID of CPU.
 *
 * @param  uid          96-bit ID
 */
//==============================================================================
void _USBD_LLD__get_uid(u32_t uid[3])
{
        uid[0] = 0x73696D00;
        uid[1] = 0;
        uid[2] = 1;
}

//==============================================================================
/**
 * @brief  Function returns clock of the core.
 *
 * @return Frequency [Hz].
 */
//==============================================================================
unsigned long _USBD_LLD__get_core_clock(void)
{
        return 100000000;
}

/*==============================================================================
  Device controller driver of TinyUSB (device/dcd.h)
==============================================================================*/

//==============================================================================
/**
 * @brief  Initialize controller and connect device.
 *
 * @param  rhport       port number
 * @param  rh_init      parameters (not used)
 *
 * @return On success true is returned.
 */
//==============================================================================
bool dcd_init(uint8_t rhport, const tusb_rhport_init_t *rh_init)
{
        UNUSED_ARG2(rhport, rh_init);

        memset(&dcd, 0, sizeof(dcd));

        if (sys_semaphore_create(1, 0, &dcd.stopped) != ESUCC) {
                return false;
        }

        dcd.ep[0][0].mps = CFG_TUD_ENDPOINT0_SIZE;
        dcd.ep[0][1].mps = CFG_TUD_ENDPOINT0_SIZE;
        dcd.pullup = true;
        dcd.run = true;

        if (sys_thread_create(service, &THREAD_ATTR, NULL, &dcd.thread) != ESUCC) {
                sys_semaphore_destroy(dcd.stopped);
                dcd.stopped = NULL;
                dcd.run = false;
                return false;
        }

        return true;
}

//==============================================================================
/**
 * @brief  Release controller.
 *
 * @param  rhport       port number
 *
 * @return On success true is returned.
 */
//==============================================================================
bool dcd_deinit(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        if (dcd.stopped) {
                dcd.run = false;
                sys_semaphore_wait(dcd.stopped, THREAD_STOP_MS);
                sys_semaphore_destroy(dcd.stopped);
                dcd.stopped = NULL;
        }

        return true;
}

//==============================================================================
/**
 * @brief  Interrupt handler (the thread is used instead of interrupts).
 *
 * @param  rhport       port number
 */
//==============================================================================
void dcd_int_handler(uint8_t rhport)
{
        UNUSED_ARG1(rhport);
}

//==============================================================================
/**
 * @brief  Enable interrupts (not used).
 *
 * @param  rhport       port number
 */
//==============================================================================
void dcd_int_enable(uint8_t rhport)
{
        UNUSED_ARG1(rhport);
}

//==============================================================================
/**
 * @brief  Disable interrupts (not used).
 *
 * @param  rhport       port number
 */
//==============================================================================
void dcd_int_disable(uint8_t rhport)
{
        UNUSED_ARG1(rhport);
}

//==============================================================================
/**
 * @brief  Set address of device: only response is sent (USB/IP host does not
 *         send this request).
 *
 * @param  rhport       port number
 * @param  dev_addr     address
 */
//==============================================================================
void dcd_set_address(uint8_t rhport, uint8_t dev_addr)
{
        UNUSED_ARG1(dev_addr);

        dcd_edpt_xfer(rhport, 0x80, NULL, 0, false);
}

//==============================================================================
/**
 * @brief  Wake up the host (not supported).
 *
 * @param  rhport       port number
 */
//==============================================================================
void dcd_remote_wakeup(uint8_t rhport)
{
        UNUSED_ARG1(rhport);
}

//==============================================================================
/**
 * @brief  Connect device to the bus.
 *
 * @param  rhport       port number
 */
//==============================================================================
void dcd_connect(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        dcd.pullup = true;
}

//==============================================================================
/**
 * @brief  Disconnect device from the bus.
 *
 * @param  rhport       port number
 */
//==============================================================================
void dcd_disconnect(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        dcd.pullup = false;
}

//==============================================================================
/**
 * @brief  Enable event of start of frame (not supported).
 *
 * @param  rhport       port number
 * @param  en           enable
 */
//==============================================================================
void dcd_sof_enable(uint8_t rhport, bool en)
{
        UNUSED_ARG2(rhport, en);
}

//==============================================================================
/**
 * @brief  Open endpoint.
 *
 * @param  rhport       port number
 * @param  desc_ep      descriptor of endpoint
 *
 * @return On success true is returned.
 */
//==============================================================================
bool dcd_edpt_open(uint8_t rhport, tusb_desc_endpoint_t const *desc_ep)
{
        UNUSED_ARG1(rhport);

        ep_xfer_t *xfer = &dcd.ep[tu_edpt_number(desc_ep->bEndpointAddress)][tu_edpt_dir(desc_ep->bEndpointAddress)];

        sys_critical_section_begin();
        memset(xfer, 0, sizeof(*xfer));
        xfer->mps = tu_edpt_packet_size(desc_ep);
        sys_critical_section_end();

        return true;
}

//==============================================================================
/**
 * @brief  Close endpoint.
 *
 * @param  rhport       port number
 * @param  ep_addr      endpoint
 */
//==============================================================================
void dcd_edpt_close(uint8_t rhport, uint8_t ep_addr)
{
        UNUSED_ARG1(rhport);

        dcd.ep[tu_edpt_number(ep_addr)][tu_edpt_dir(ep_addr)].active = false;
}

//==============================================================================
/**
 * @brief  Close all endpoints except 0.
 *
 * @param  rhport       port number
 */
//==============================================================================
void dcd_edpt_close_all(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        close_endpoints(1);
}

//==============================================================================
/**
 * @brief  Start transfer of endpoint.
 *
 * @param  rhport       port number
 * @param  ep_addr      endpoint
 * @param  buffer       buffer
 * @param  total_bytes  size of transfer
 * @param  is_isr       called from interrupt (not used)
 *
 * @return On success true is returned.
 */
//==============================================================================
bool dcd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes, bool is_isr)
{
        UNUSED_ARG2(rhport, is_isr);

        ep_xfer_t *xfer = &dcd.ep[tu_edpt_number(ep_addr)][tu_edpt_dir(ep_addr)];

        sys_critical_section_begin();
        xfer->buf = buffer;
        xfer->total = total_bytes;
        xfer->done = 0;
        xfer->active = true;
        sys_critical_section_end();

        return true;
}

//==============================================================================
/**
 * @brief  Stall endpoint.
 *
 * @param  rhport       port number
 * @param  ep_addr      endpoint
 */
//==============================================================================
void dcd_edpt_stall(uint8_t rhport, uint8_t ep_addr)
{
        UNUSED_ARG1(rhport);

        ep_xfer_t *xfer = &dcd.ep[tu_edpt_number(ep_addr)][tu_edpt_dir(ep_addr)];

        sys_critical_section_begin();
        xfer->active = false;
        xfer->stalled = true;
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Clear stall of endpoint.
 *
 * @param  rhport       port number
 * @param  ep_addr      endpoint
 */
//==============================================================================
void dcd_edpt_clear_stall(uint8_t rhport, uint8_t ep_addr)
{
        UNUSED_ARG1(rhport);

        dcd.ep[tu_edpt_number(ep_addr)][tu_edpt_dir(ep_addr)].stalled = false;
}

/*==============================================================================
  USB/IP server
==============================================================================*/

//==============================================================================
/**
 * @brief  Thread of the bus.
 *
 * @param  arg          not used
 *
 * @return Exit status.
 */
//==============================================================================
static int service(void *arg)
{
        UNUSED_ARG1(arg);

        while (dcd.run) {
                bool busy = false;

                if (!dcd.pullup || !_host_usbip_poll()) {
                        detach();
                        sys_sleep_ms(POLL_IDLE_MS);
                        continue;
                }

                bool ok = true;

                if (!dcd.attached) {
                        if (_host_usbip_available() >= OP_HEADER_SIZE) {
                                ok = handle_operation();
                        }
                } else {
                        while (ok && (_host_usbip_available() >= URB_HEADER_SIZE)) {
                                ok = receive_urb();
                                busy = true;
                        }

                        if (ok) {
                                busy = process_urbs() || busy;
                        }
                }

                if (!ok) {
                        detach();
                }

                if (busy) {
                        sys_thread_yield();
                } else {
                        sys_sleep_ms(POLL_MS);
                }
        }

        detach();
        sys_semaphore_signal(dcd.stopped);

        return 0;
}

//==============================================================================
/**
 * @brief  Function handles request of not attached host: list of devices or
 *         attachment of device.
 *
 * @return If connection should be closed then false is returned.
 */
//==============================================================================
static bool handle_operation(void)
{
        u8_t buf[OP_HEADER_SIZE + 4 + DEVICE_DESC_SIZE + 4 * 16];
        memset(buf, 0, sizeof(buf));

        if (!read_all(buf, OP_HEADER_SIZE)) {
                return false;
        }

        u16_t code = get32(buf) & 0xFFFF;
        size_t len = OP_HEADER_SIZE;

        put16(&buf[0], USBIP_VERSION);

        if (code == OP_REQ_DEVLIST) {
                put16(&buf[2], OP_REP_DEVLIST);
                put32(&buf[4], 0);
                put32(&buf[8], 1); /* number of devices */
                len += 4;
                len += make_device_desc(&buf[len], true);
                write_all(buf, len);
                return false;

        } else if (code == OP_REQ_IMPORT) {
                char busid[BUS_ID_SIZE];
                if (!read_all(busid, sizeof(busid))) {
                        return false;
                }

                bool found = strncmp(busid, BUS_ID, sizeof(busid)) == 0;

                put16(&buf[2], OP_REP_IMPORT);
                put32(&buf[4], found ? 0 : 1);

                if (found) {
                        len += make_device_desc(&buf[len], false);
                }

                if (!write_all(buf, len) || !found) {
                        return false;
                }

                close_endpoints(0);
                dcd.attached = true;
                dcd_event_bus_reset(0, high_speed ? TUSB_SPEED_HIGH : TUSB_SPEED_FULL, false);
                return true;
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function receives request of attached host.
 *
 * @return If connection should be closed then false is returned.
 */
//==============================================================================
static bool receive_urb(void)
{
        u8_t hdr[URB_HEADER_SIZE];

        if (!read_all(hdr, sizeof(hdr))) {
                return false;
        }

        u32_t cmd = get32(&hdr[0]);
        u32_t seqnum = get32(&hdr[4]);

        if (cmd == CMD_UNLINK) {
                u32_t unlink = get32(&hdr[20]);
                i32_t status = 0;

                for (urb_t **it = &dcd.urbs; *it; it = &(*it)->next) {
                        if ((*it)->seqnum == unlink) {
                                urb_t *urb = *it;
                                *it = urb->next;
                                sys_free(cast(void **, &urb));
                                status = LINUX_ECONNRESET;
                                break;
                        }
                }

                memset(hdr, 0, sizeof(hdr));
                put32(&hdr[0], RET_UNLINK);
                put32(&hdr[4], seqnum);
                put32(&hdr[20], status);

                return write_all(hdr, sizeof(hdr));
        }

        u32_t len = get32(&hdr[24]);
        u32_t ep = get32(&hdr[16]);

        if ((cmd != CMD_SUBMIT) || (len > URB_SIZE_MAX) || (ep >= EP_COUNT)) {
                return false;
        }

        urb_t *urb = NULL;
        if (sys_malloc(sizeof(urb_t) + len, cast(void **, &urb)) != ESUCC) {
                return false;
        }

        memset(urb, 0, sizeof(*urb));
        urb->seqnum = seqnum;
        urb->in = get32(&hdr[12]) != 0;
        urb->ep = ep;
        urb->len = len;
        memcpy(urb->setup, &hdr[40], sizeof(urb->setup));

        if (!urb->in && !read_all(urb->data, len)) {
                sys_free(cast(void **, &urb));
                return false;
        }

        urb_t **last = &dcd.urbs;
        while (*last) {
                last = &(*last)->next;
        }
        *last = urb;

        return true;
}

//==============================================================================
/**
 * @brief  Function executes requests: the oldest one of each endpoint.
 *
 * @return If data was transferred then true is returned.
 */
//==============================================================================
static bool process_urbs(void)
{
        bool busy = false;
        u32_t used = 0; /* endpoints with older request */

        for (urb_t **it = &dcd.urbs; *it;) {
                urb_t *urb = *it;
                u32_t mask = 1UL << (urb->ep + ((urb->in && (urb->ep > 0)) ? EP_COUNT : 0));

                if (!(used & mask)) {
                        i32_t status = 0;
                        u32_t pos = urb->pos;

                        bool finished = (urb->ep == 0) ? process_control(urb, &status) : process_data(urb, &status);

                        busy = busy || finished || (pos != urb->pos);

                        if (finished) {
                                *it = urb->next;
                                bool ok = send_urb_status(urb, status);
                                sys_free(cast(void **, &urb));

                                if (!ok) {
                                        break; /* connection is closed at next poll */
                                }

                                continue;
                        }

                        used |= mask;
                }

                it = &(*it)->next;
        }

        return busy;
}

//==============================================================================
/**
 * @brief  Function executes control transfer.
 *
 * @param  urb          request
 * @param  status       status of finished request
 *
 * @return If request is finished then true is returned.
 */
//==============================================================================
static bool process_control(urb_t *urb, i32_t *status)
{
        ep_xfer_t *out = &dcd.ep[0][TUSB_DIR_OUT];
        ep_xfer_t *in = &dcd.ep[0][TUSB_DIR_IN];

        if (!urb->active) {
                sys_critical_section_begin();
                out->active = false;
                out->stalled = false;
                in->active = false;
                in->stalled = false;
                sys_critical_section_end();

                urb->active = true;
                dcd_event_setup_received(0, urb->setup, false);
                return false;
        }

        if (in->stalled || out->stalled) {
                *status = LINUX_EPIPE;
                return true;
        }

        u8_t data = urb->in ? TUSB_DIR_IN : TUSB_DIR_OUT;

        /* status stage has direction opposite to data (IN if there is no data) */
        u8_t stage = ((urb->len > 0) && urb->in) ? TUSB_DIR_OUT : TUSB_DIR_IN;

        if (xfer_ready(0, stage) && (dcd.ep[0][stage].total == 0) && ((stage != data) || (urb->len == 0))) {
                xfer_complete(0, stage);
                return true;
        }

        if ((urb->len > 0) && xfer_ready(0, data)) {
                ep_xfer_t *xfer = &dcd.ep[0][data];
                u32_t n = min((u32_t)xfer->total, urb->len - urb->pos);

                if (urb->in) {
                        memcpy(&urb->data[urb->pos], xfer->buf, n);
                } else {
                        memcpy(xfer->buf, &urb->data[urb->pos], n);
                }

                urb->pos += n;
                xfer->done = n;
                xfer_complete(0, data);
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function executes bulk or interrupt transfer.
 *
 * @param  urb          request
 * @param  status       status of finished request
 *
 * @return If request is finished then true is returned.
 */
//==============================================================================
static bool process_data(urb_t *urb, i32_t *status)
{
        u8_t dir = urb->in ? TUSB_DIR_IN : TUSB_DIR_OUT;
        ep_xfer_t *xfer = &dcd.ep[urb->ep][dir];

        if (xfer->stalled) {
                *status = LINUX_EPIPE;
                return true;
        }

        if (!xfer_ready(urb->ep, dir)) {
                return false;
        }

        u32_t n = min((u32_t)(xfer->total - xfer->done), urb->len - urb->pos);

        if (n > 0) {
                if (urb->in) {
                        memcpy(&urb->data[urb->pos], &xfer->buf[xfer->done], n);
                } else {
                        memcpy(&xfer->buf[xfer->done], &urb->data[urb->pos], n);
                }
        }

        urb->pos += n;
        xfer->done += n;

        bool urb_done = urb->pos == urb->len;

        if (urb->in) {
                /* short packet finishes request of the host */
                if (xfer->done == xfer->total) {
                        bool short_packet = (xfer->total == 0) || (xfer->total % xfer->mps);
                        xfer_complete(urb->ep, dir);
                        return short_packet || urb_done;
                }
        } else {
                /* short packet finishes transfer of the device */
                if ((xfer->done == xfer->total) || (urb_done && ((urb->len == 0) || (urb->len % xfer->mps)))) {
                        xfer_complete(urb->ep, dir);
                }
        }

        return urb_done;
}

//==============================================================================
/**
 * @brief  Function checks if USB stack started transfer of endpoint.
 *
 * @param  ep           endpoint number
 * @param  dir          direction
 *
 * @return If transfer is started then true is returned.
 */
//==============================================================================
static bool xfer_ready(u8_t ep, u8_t dir)
{
        return dcd.ep[ep][dir].active;
}

//==============================================================================
/**
 * @brief  Function finishes transfer of endpoint.
 *
 * @param  ep           endpoint number
 * @param  dir          direction
 */
//==============================================================================
static void xfer_complete(u8_t ep, u8_t dir)
{
        ep_xfer_t *xfer = &dcd.ep[ep][dir];
        u16_t done = xfer->done;

        xfer->active = false; /* USB stack starts next transfer after the event */
        dcd_event_xfer_complete(0, tu_edpt_addr(ep, dir), done, XFER_RESULT_SUCCESS, false);
}

//==============================================================================
/**
 * @brief  Function disconnects the host and removes its requests.
 */
//==============================================================================
static void detach(void)
{
        _host_usbip_close();

        while (dcd.urbs) {
                urb_t *urb = dcd.urbs;
                dcd.urbs = urb->next;
                sys_free(cast(void **, &urb));
        }

        if (dcd.attached) {
                dcd.attached = false;
                close_endpoints(0);
                dcd_event_bus_signal(0, DCD_EVENT_UNPLUGGED, false);
        }
}

//==============================================================================
/**
 * @brief  Function cancels transfers of endpoints.
 *
 * @param  first        first endpoint number
 */
//==============================================================================
static void close_endpoints(u8_t first)
{
        sys_critical_section_begin();
        for (int i = first; i < EP_COUNT; i++) {
                for (int dir = 0; dir < 2; dir++) {
                        dcd.ep[i][dir].active = false;
                        dcd.ep[i][dir].stalled = false;
                }
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function receives data from the host.
 *
 * @param  buf          buffer
 * @param  len          number of bytes
 *
 * @return If connection is closed then false is returned.
 */
//==============================================================================
static bool read_all(void *buf, size_t len)
{
        u8_t *dst = buf;

        while (len > 0) {
                int n = _host_usbip_read(dst, len);

                if ((n < 0) || !dcd.run) {
                        return false;
                } else if (n == 0) {
                        sys_sleep_ms(POLL_MS);
                }

                dst += n;
                len -= n;
        }

        return true;
}

//==============================================================================
/**
 * @brief  Function sends data to the host.
 *
 * @param  buf          data
 * @param  len          number of bytes
 *
 * @return If connection is closed then false is returned.
 */
//==============================================================================
static bool write_all(const void *buf, size_t len)
{
        const u8_t *src = buf;

        while (len > 0) {
                int n = _host_usbip_write(src, len);

                if ((n < 0) || !dcd.run) {
                        return false;
                } else if (n == 0) {
                        sys_sleep_ms(POLL_MS);
                }

                src += n;
                len -= n;
        }

        return true;
}

//==============================================================================
/**
 * @brief  Function sends result of request.
 *
 * @param  urb          request
 * @param  status       status
 *
 * @return If connection is closed then false is returned.
 */
//==============================================================================
static bool send_urb_status(const urb_t *urb, i32_t status)
{
        u8_t hdr[URB_HEADER_SIZE];
        memset(hdr, 0, sizeof(hdr));
        put32(&hdr[0], RET_SUBMIT);
        put32(&hdr[4], urb->seqnum);
        put32(&hdr[20], status);
        put32(&hdr[24], urb->pos);

        return write_all(hdr, sizeof(hdr)) && (!urb->in || write_all(urb->data, urb->pos));
}

//==============================================================================
/**
 * @brief  Function creates description of device (struct usbip_usb_device).
 *
 * @param  buf          buffer
 * @param  interfaces   add list of interfaces
 *
 * @return Size of description.
 */
//==============================================================================
static size_t make_device_desc(u8_t *buf, bool interfaces)
{
        const tusb_desc_device_t *dev = cast(const tusb_desc_device_t *, tud_descriptor_device_cb());
        const u8_t *cfg = tud_descriptor_configuration_cb(0);
        u8_t itf_count = cfg[4];

        memset(buf, 0, DEVICE_DESC_SIZE);
        sys_strlcpy(cast(char *, &buf[0]), "/sys/devices/dnx-sim/" BUS_ID, 256);
        sys_strlcpy(cast(char *, &buf[256]), BUS_ID, BUS_ID_SIZE);
        put32(&buf[288], 1); /* bus number */
        put32(&buf[292], 1); /* device number */
        put32(&buf[296], high_speed ? DEV_SPEED_HIGH : DEV_SPEED_FULL);
        put16(&buf[300], dev->idVendor);
        put16(&buf[302], dev->idProduct);
        put16(&buf[304], dev->bcdDevice);
        buf[306] = dev->bDeviceClass;
        buf[307] = dev->bDeviceSubClass;
        buf[308] = dev->bDeviceProtocol;
        buf[309] = 0; /* not configured */
        buf[310] = dev->bNumConfigurations;
        buf[311] = itf_count;

        size_t size = DEVICE_DESC_SIZE;

        if (interfaces) {
                u16_t len = cfg[2] | (cfg[3] << 8);

                for (u16_t i = 0; (i < len) && (cfg[i] > 0); i += cfg[i]) {
                        if (cfg[i + 1] == TUSB_DESC_INTERFACE) {
                                buf[size++] = cfg[i + 5];
                                buf[size++] = cfg[i + 6];
                                buf[size++] = cfg[i + 7];
                                buf[size++] = 0;
                        }
                }
        }

        return size;
}

//==============================================================================
/**
 * @brief  Function writes 16-bit number (big endian).
 *
 * @param  buf          buffer
 * @param  val          value
 */
//==============================================================================
static void put16(u8_t *buf, u16_t val)
{
        buf[0] = val >> 8;
        buf[1] = val;
}

//==============================================================================
/**
 * @brief  Function writes 32-bit number (big endian).
 *
 * @param  buf          buffer
 * @param  val          value
 */
//==============================================================================
static void put32(u8_t *buf, u32_t val)
{
        put16(&buf[0], val >> 16);
        put16(&buf[2], val);
}

//==============================================================================
/**
 * @brief  Function reads 32-bit number (big endian).
 *
 * @param  buf          buffer
 *
 * @return Value.
 */
//==============================================================================
static u32_t get32(const u8_t *buf)
{
        return ((u32_t)buf[0] << 24) | ((u32_t)buf[1] << 16) | ((u32_t)buf[2] << 8) | buf[3];
}

/*==============================================================================
  End of file
==============================================================================*/
