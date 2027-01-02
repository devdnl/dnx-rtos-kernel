/*=========================================================================*//**
@file    usbh_lld.c

@author  Daniel Zorychta

@brief   USB host driver: hardware layer of the simulator.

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


*//*==========================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "../usbh_lld.h"
#include "tusb.h"
#include "host/hcd.h"
#include "cpu/posix/host/host.h"

/*
 * USB port of the simulator: device is available by USB/IP protocol (simulator
 * option --usbip-attach), e.g. pendrive of Linux:
 *
 *      modprobe usbip-host
 *      usbipd -D
 *      usbip bind -b 1-1
 *      dnx-sim --usbip-attach 127.0.0.1:3240/1-1
 *
 * The device is connected when the server accepts the connection and the port is
 * supplied. The service thread receives responses, requests are sent by the
 * thread of USB stack.
 *
 * Hubs are not supported by USB/IP servers of operating systems. When the device is a hub (test server
 * tools/usbip_device.py), the server handles the whole bus: it receives also SET_ADDRESS requests, bits 8..15
 * of the device ID in requests are the USB address.
 */

/*==============================================================================
  Local macros
==============================================================================*/
#define RHPORT           1 /* port 0: USB device */
#define URB_COUNT        32
#define POLL_MS          1
#define BUSY_MS          5   /* active waiting for the response */
#define CONNECT_MS       100 /* delay between connections */
#define REPLY_TIMEOUT_MS 2000
#define THREAD_STOP_MS   5000
#define USBIP_VERSION    0x0111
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
#define DEVICE_CLASS     306 /* position of bDeviceClass */
#define DEV_SPEED_LOW    1
#define DEV_SPEED_FULL   2
#define DEV_SPEED_HIGH   3
#define DISCARD_SIZE     256
/* status of request: errno value of Linux */
#define LINUX_EPIPE (-32)

/*==============================================================================
  Local object types
==============================================================================*/
/* request sent to the device */
typedef struct {
        u32_t seqnum; /* 0: free */
        u8_t *buf;
        u32_t len;
        u8_t daddr;
        u8_t ep_addr;
        bool canceled; /* data is discarded */
} urb_t;

typedef struct {
        urb_t urb[URB_COUNT];
        kmtx_t *mtx; /* requests and sending of data */
        ksem_t *stopped;
        tid_t thread;
        volatile bool run;
        volatile bool attached;
        u32_t seqnum;
        u32_t devid;
        clock_t tsubmit; /* the last request */
        tusb_speed_t speed;
        bool hub;       /* the server handles addresses of devices */
        u8_t setup[8];  /* control transfer */
        bool data_done; /* data stage is finished */
} hcd_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int service(void *arg);
static bool attach(void);
static bool receive(void);
static bool submit(u8_t daddr, u8_t ep_addr, u8_t *buf, u32_t len, const u8_t *setup);
static bool cancel(u8_t daddr, int ep_addr);
static u32_t get_devid(u8_t daddr);
static bool read_all(void *buf, size_t len, u32_t timeout);
static bool write_all(const void *buf, size_t len);
static void put16(u8_t *buf, u16_t val);
static void put32(u8_t *buf, u32_t val);
static u32_t get32(const u8_t *buf);

/*==============================================================================
  Local objects
==============================================================================*/
static const _thread_attr_t THREAD_ATTR = {
        .stack_size = _STACK_SIZE_1K,
        .priority = _PRIORITY_NORMAL,
        .detached = true,
};

static hcd_t hcd;
static volatile bool power;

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
 * @param  cfg          configuration (not used)
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USBH_LLD__init(const USBH_config_t *cfg, u8_t *rhport)
{
        UNUSED_ARG1(cfg);

        power = false;
        *rhport = RHPORT;

        return _host_usbh_is_available() ? ESUCC : ENODEV;
}

//==============================================================================
/**
 * @brief  Function disables the port.
 */
//==============================================================================
void _USBH_LLD__release(void)
{
        power = false;
}

//==============================================================================
/**
 * @brief  Function enables supply of the device.
 */
//==============================================================================
void _USBH_LLD__power_on(void)
{
        power = true;
}

/*==============================================================================
  Host controller driver of TinyUSB (host/hcd.h)
==============================================================================*/

//==============================================================================
/**
 * @brief  Initialize controller.
 *
 * @param  rhport       port number
 * @param  rh_init      parameters (not used)
 *
 * @return On success true is returned.
 */
//==============================================================================
bool hcd_init(uint8_t rhport, const tusb_rhport_init_t *rh_init)
{
        UNUSED_ARG2(rhport, rh_init);

        memset(&hcd, 0, sizeof(hcd));

        if (sys_mutex_create(KMTX_TYPE_NORMAL, &hcd.mtx) != ESUCC) {
                return false;
        }

        if (sys_semaphore_create(1, 0, &hcd.stopped) == ESUCC) {
                hcd.run = true;

                if (sys_thread_create(service, &THREAD_ATTR, NULL, &hcd.thread) == ESUCC) {
                        return true;
                }

                hcd.run = false;
                sys_semaphore_destroy(hcd.stopped);
                hcd.stopped = NULL;
        }

        sys_mutex_destroy(hcd.mtx);
        hcd.mtx = NULL;

        return false;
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
bool hcd_deinit(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        if (hcd.stopped) {
                hcd.run = false;
                sys_semaphore_wait(hcd.stopped, THREAD_STOP_MS);
                sys_semaphore_destroy(hcd.stopped);
                sys_mutex_destroy(hcd.mtx);
                hcd.stopped = NULL;
                hcd.mtx = NULL;
        }

        return true;
}

//==============================================================================
/**
 * @brief  Interrupt handler (the thread is used instead of interrupts).
 *
 * @param  rhport       port number
 * @param  in_isr       called from interrupt
 */
//==============================================================================
void hcd_int_handler(uint8_t rhport, bool in_isr)
{
        UNUSED_ARG2(rhport, in_isr);
}

//==============================================================================
/**
 * @brief  Enable interrupts (not used).
 *
 * @param  rhport       port number
 */
//==============================================================================
void hcd_int_enable(uint8_t rhport)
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
void hcd_int_disable(uint8_t rhport)
{
        UNUSED_ARG1(rhport);
}

//==============================================================================
/**
 * @brief  Number of frame.
 *
 * @param  rhport       port number
 *
 * @return Number of frame (1 ms).
 */
//==============================================================================
uint32_t hcd_frame_number(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        return sys_get_uptime_ms();
}

//==============================================================================
/**
 * @brief  State of connection.
 *
 * @param  rhport       port number
 *
 * @return If device is connected then true is returned.
 */
//==============================================================================
bool hcd_port_connect_status(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        return hcd.attached;
}

//==============================================================================
/**
 * @brief  Reset the bus (done by USB/IP server at connection).
 *
 * @param  rhport       port number
 */
//==============================================================================
void hcd_port_reset(uint8_t rhport)
{
        UNUSED_ARG1(rhport);
}

//==============================================================================
/**
 * @brief  End of the bus reset.
 *
 * @param  rhport       port number
 */
//==============================================================================
void hcd_port_reset_end(uint8_t rhport)
{
        UNUSED_ARG1(rhport);
}

//==============================================================================
/**
 * @brief  Speed of device.
 *
 * @param  rhport       port number
 *
 * @return Speed.
 */
//==============================================================================
tusb_speed_t hcd_port_speed_get(uint8_t rhport)
{
        UNUSED_ARG1(rhport);

        return hcd.speed;
}

//==============================================================================
/**
 * @brief  Cancel all transfers of device.
 *
 * @param  rhport       port number
 * @param  dev_addr     address of device
 */
//==============================================================================
void hcd_device_close(uint8_t rhport, uint8_t dev_addr)
{
        UNUSED_ARG1(rhport);

        cancel(dev_addr, -1);
}

//==============================================================================
/**
 * @brief  Open endpoint.
 *
 * @param  rhport       port number
 * @param  daddr        address of device
 * @param  ep_desc      descriptor of endpoint
 *
 * @return On success true is returned.
 */
//==============================================================================
bool hcd_edpt_open(uint8_t rhport, uint8_t daddr, tusb_desc_endpoint_t const *ep_desc)
{
        UNUSED_ARG3(rhport, daddr, ep_desc);

        return true;
}

//==============================================================================
/**
 * @brief  Close endpoint.
 *
 * @param  rhport       port number
 * @param  daddr        address of device
 * @param  ep_addr      endpoint
 *
 * @return On success true is returned.
 */
//==============================================================================
bool hcd_edpt_close(uint8_t rhport, uint8_t daddr, uint8_t ep_addr)
{
        UNUSED_ARG1(rhport);

        cancel(daddr, ep_addr);

        return true;
}

//==============================================================================
/**
 * @brief  Start control transfer. USB/IP request contains all stages, it is sent
 *         with data stage or with status stage (transfer without data).
 *
 * @param  rhport       port number
 * @param  daddr        address of device
 * @param  setup_packet setup packet
 *
 * @return On success true is returned.
 */
//==============================================================================
bool hcd_setup_send(uint8_t rhport, uint8_t daddr, uint8_t const setup_packet[8])
{
        UNUSED_ARG1(rhport);

        memcpy(hcd.setup, setup_packet, sizeof(hcd.setup));
        hcd.data_done = false;
        hcd_event_xfer_complete(daddr, 0, sizeof(hcd.setup), XFER_RESULT_SUCCESS, false);

        return true;
}

//==============================================================================
/**
 * @brief  Start transfer.
 *
 * @param  rhport       port number
 * @param  daddr        address of device
 * @param  ep_addr      endpoint
 * @param  buffer       buffer
 * @param  buflen       size of transfer
 *
 * @return On success true is returned.
 */
//==============================================================================
bool hcd_edpt_xfer(uint8_t rhport, uint8_t daddr, uint8_t ep_addr, uint8_t *buffer, uint16_t buflen)
{
        UNUSED_ARG1(rhport);

        if (tu_edpt_number(ep_addr) != 0) {
                return submit(daddr, ep_addr, buffer, buflen, NULL);
        }

        const tusb_control_request_t *request = cast(const tusb_control_request_t *, hcd.setup);

        const bool data = (request->wLength > 0) && !hcd.data_done;
        const bool set_address = !hcd.hub && (request->bmRequestType == 0) &&
                (request->bRequest == TUSB_REQ_SET_ADDRESS);

        if (!data && ((request->wLength > 0) || set_address)) {
                /* status stage: done with data; address is set by USB/IP server */
                hcd_event_xfer_complete(daddr, ep_addr, 0, XFER_RESULT_SUCCESS, false);
                return true;
        }

        hcd.data_done = true;

        return submit(daddr, ep_addr, buffer, buflen, hcd.setup);
}

//==============================================================================
/**
 * @brief  Cancel transfer.
 *
 * @param  rhport       port number
 * @param  dev_addr     address of device
 * @param  ep_addr      endpoint
 *
 * @return If transfer was canceled then true is returned.
 */
//==============================================================================
bool hcd_edpt_abort_xfer(uint8_t rhport, uint8_t dev_addr, uint8_t ep_addr)
{
        UNUSED_ARG1(rhport);

        return cancel(dev_addr, ep_addr);
}

//==============================================================================
/**
 * @brief  Clear state of stalled endpoint (kept by USB/IP server).
 *
 * @param  rhport       port number
 * @param  dev_addr     address of device
 * @param  ep_addr      endpoint
 *
 * @return Always true.
 */
//==============================================================================
bool hcd_edpt_clear_stall(uint8_t rhport, uint8_t dev_addr, uint8_t ep_addr)
{
        UNUSED_ARG3(rhport, dev_addr, ep_addr);

        return true;
}

/*==============================================================================
  USB/IP client
==============================================================================*/

//==============================================================================
/**
 * @brief  Thread of the bus: connects device and receives responses.
 *
 * @param  arg          not used
 *
 * @return Exit status.
 */
//==============================================================================
static int service(void *arg)
{
        UNUSED_ARG1(arg);

        while (hcd.run) {
                if (!hcd.attached) {
                        if (power && _host_usbh_connect()) {
                                if (attach()) {
                                        hcd.attached = true;
                                        hcd_event_device_attach(RHPORT, false);
                                        continue;
                                }

                                _host_usbh_close();
                        }

                        sys_sleep_ms(CONNECT_MS);

                } else if (_host_usbh_available() >= URB_HEADER_SIZE) {
                        if (!receive()) {
                                _host_usbh_close(); /* reported below */
                        }

                } else if (!_host_usbh_is_connected()) {
                        _host_usbh_close();
                        hcd.attached = false;
                        hcd_event_device_remove(RHPORT, false);

                } else if (!sys_is_time_expired(hcd.tsubmit, BUSY_MS)) {
                        sys_thread_yield();

                } else {
                        sys_sleep_ms(POLL_MS);
                }
        }

        hcd.attached = false;
        _host_usbh_close();
        sys_semaphore_signal(hcd.stopped);

        return 0;
}

//==============================================================================
/**
 * @brief  Function attaches device of connected server.
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool attach(void)
{
        u8_t buf[OP_HEADER_SIZE + DEVICE_DESC_SIZE];
        memset(buf, 0, sizeof(buf));

        put16(&buf[0], USBIP_VERSION);
        put16(&buf[2], OP_REQ_IMPORT);
        sys_strlcpy(cast(char *, &buf[OP_HEADER_SIZE]), _host_usbh_get_busid(), BUS_ID_SIZE);

        if (!write_all(buf, OP_HEADER_SIZE + BUS_ID_SIZE) || !read_all(buf, OP_HEADER_SIZE, REPLY_TIMEOUT_MS) ||
                ((get32(&buf[0]) & 0xFFFF) != OP_REP_IMPORT) || (get32(&buf[4]) != 0)) {
                return false;
        }

        u8_t *desc = &buf[OP_HEADER_SIZE];

        if (!read_all(desc, DEVICE_DESC_SIZE, REPLY_TIMEOUT_MS)) {
                return false;
        }

        hcd.devid = (get32(&desc[288]) << 16) | get32(&desc[292]);

        switch (get32(&desc[296])) {
        case DEV_SPEED_LOW:
                hcd.speed = TUSB_SPEED_LOW;
                break;

        case DEV_SPEED_FULL:
                hcd.speed = TUSB_SPEED_FULL;
                break;

        default:
                hcd.speed = TUSB_SPEED_HIGH;
                break;
        }

        hcd.hub = desc[DEVICE_CLASS] == TUSB_CLASS_HUB;

        memset(hcd.urb, 0, sizeof(hcd.urb));

        return true;
}

//==============================================================================
/**
 * @brief  Function receives response and finishes transfer.
 *
 * @return If connection should be closed then false is returned.
 */
//==============================================================================
static bool receive(void)
{
        u8_t hdr[URB_HEADER_SIZE];

        if (!read_all(hdr, sizeof(hdr), REPLY_TIMEOUT_MS)) {
                return false;
        }

        const u32_t cmd = get32(&hdr[0]);
        const u32_t seqnum = get32(&hdr[4]);

        if (cmd == RET_UNLINK) {
                return true; /* canceled request is forgotten, see cancel() */
        } else if (cmd != RET_SUBMIT) {
                return false;
        }

        const i32_t status = get32(&hdr[20]);
        u32_t len = get32(&hdr[24]);

        bool ok = true;
        bool finished = false;
        urb_t urb;
        memset(&urb, 0, sizeof(urb));

        /* data is received with mutex: canceled transfer does not write to the buffer */
        sys_mutex_lock(hcd.mtx, _WAIT_FOREVER_MS);

        for (size_t i = 0; i < URB_COUNT; i++) {
                if (hcd.urb[i].seqnum == seqnum) {
                        urb = hcd.urb[i];
                        hcd.urb[i].seqnum = 0;
                        finished = !urb.canceled;
                        break;
                }
        }

        if (tu_edpt_dir(urb.ep_addr) == TUSB_DIR_IN) {
                u32_t size = finished ? min(len, urb.len) : 0;

                ok = read_all(urb.buf, size, REPLY_TIMEOUT_MS);

                for (u32_t left = len - size; ok && (left > 0);) {
                        u8_t tmp[DISCARD_SIZE];
                        u32_t n = min(left, (u32_t)sizeof(tmp));
                        ok = read_all(tmp, n, REPLY_TIMEOUT_MS);
                        left -= n;
                }

                len = size;
        }

        sys_mutex_unlock(hcd.mtx);

        if (ok && finished) {
                xfer_result_t result = (status == 0) ? XFER_RESULT_SUCCESS
                        : (status == LINUX_EPIPE)    ? XFER_RESULT_STALLED
                                                     : XFER_RESULT_FAILED;

                hcd_event_xfer_complete(urb.daddr, urb.ep_addr, len, result, false);
        }

        return ok;
}

//==============================================================================
/**
 * @brief  Function sends request to the device.
 *
 * @param  daddr        address of device
 * @param  ep_addr      endpoint
 * @param  buf          data
 * @param  len          size of data
 * @param  setup        setup packet of control transfer (NULL: other)
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool submit(u8_t daddr, u8_t ep_addr, u8_t *buf, u32_t len, const u8_t *setup)
{
        const bool in = tu_edpt_dir(ep_addr) == TUSB_DIR_IN;
        bool ok = false;

        u8_t hdr[URB_HEADER_SIZE];
        memset(hdr, 0, sizeof(hdr));

        sys_mutex_lock(hcd.mtx, _WAIT_FOREVER_MS);

        for (size_t i = 0; hcd.attached && (i < URB_COUNT); i++) {
                urb_t *urb = &hcd.urb[i];

                if (urb->seqnum == 0) {
                        hcd.seqnum++;

                        urb->seqnum = hcd.seqnum;
                        urb->buf = buf;
                        urb->len = len;
                        urb->daddr = daddr;
                        urb->ep_addr = ep_addr;
                        urb->canceled = false;

                        put32(&hdr[0], CMD_SUBMIT);
                        put32(&hdr[4], hcd.seqnum);
                        put32(&hdr[8], get_devid(daddr));
                        put32(&hdr[12], in);
                        put32(&hdr[16], tu_edpt_number(ep_addr));
                        put32(&hdr[24], len);

                        if (setup) {
                                memcpy(&hdr[40], setup, 8);
                        }

                        hcd.tsubmit = sys_get_uptime_ms();
                        ok = write_all(hdr, sizeof(hdr)) && (in || write_all(buf, len));

                        if (!ok) {
                                urb->seqnum = 0;
                        }
                        break;
                }
        }

        sys_mutex_unlock(hcd.mtx);

        return ok;
}

//==============================================================================
/**
 * @brief  Function cancels transfers.
 *
 * @param  daddr        address of device
 * @param  ep_addr      endpoint, -1: all
 *
 * @return If transfer was canceled then true is returned.
 */
//==============================================================================
static bool cancel(u8_t daddr, int ep_addr)
{
        bool canceled = false;

        if (!hcd.mtx) {
                return false;
        }

        sys_mutex_lock(hcd.mtx, _WAIT_FOREVER_MS);

        for (size_t i = 0; i < URB_COUNT; i++) {
                urb_t *urb = &hcd.urb[i];

                if ((urb->seqnum != 0) && !urb->canceled && (urb->daddr == daddr) &&
                        ((ep_addr < 0) || (urb->ep_addr == ep_addr))) {

                        u8_t hdr[URB_HEADER_SIZE];
                        memset(hdr, 0, sizeof(hdr));
                        hcd.seqnum++;
                        put32(&hdr[0], CMD_UNLINK);
                        put32(&hdr[4], hcd.seqnum);
                        put32(&hdr[8], get_devid(daddr));
                        put32(&hdr[20], urb->seqnum);

                        if (hcd.attached) {
                                write_all(hdr, sizeof(hdr));
                        }

                        /* response can be already sent: it is received and discarded */
                        urb->canceled = true;
                        canceled = true;
                }
        }

        sys_mutex_unlock(hcd.mtx);

        return canceled;
}

//==============================================================================
/**
 * @brief  Function returns device ID of request.
 *
 * @param  daddr        address of device
 *
 * @return Device ID, bus with hub: with address of device.
 */
//==============================================================================
static u32_t get_devid(u8_t daddr)
{
        return hcd.devid | (hcd.hub ? (daddr << 8) : 0);
}

//==============================================================================
/**
 * @brief  Function receives data.
 *
 * @param  buf          buffer
 * @param  len          number of bytes
 * @param  timeout      time limit [ms]
 *
 * @return If connection is closed then false is returned.
 */
//==============================================================================
static bool read_all(void *buf, size_t len, u32_t timeout)
{
        u8_t *dst = buf;
        clock_t tref = sys_get_uptime_ms();

        while (len > 0) {
                int n = _host_usbh_read(dst, len);

                if ((n < 0) || !hcd.run || ((n == 0) && sys_is_time_expired(tref, timeout))) {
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
 * @brief  Function sends data.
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
                int n = _host_usbh_write(src, len);

                if ((n < 0) || !hcd.run) {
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
 * @brief  Function writes 16-bit big-endian number.
 *
 * @param  buf          buffer
 * @param  val          number
 */
//==============================================================================
static void put16(u8_t *buf, u16_t val)
{
        buf[0] = val >> 8;
        buf[1] = val;
}

//==============================================================================
/**
 * @brief  Function writes 32-bit big-endian number.
 *
 * @param  buf          buffer
 * @param  val          number
 */
//==============================================================================
static void put32(u8_t *buf, u32_t val)
{
        put16(&buf[0], val >> 16);
        put16(&buf[2], val);
}

//==============================================================================
/**
 * @brief  Function reads 32-bit big-endian number.
 *
 * @param  buf          buffer
 *
 * @return Number.
 */
//==============================================================================
static u32_t get32(const u8_t *buf)
{
        return (cast(u32_t, buf[0]) << 24) | (cast(u32_t, buf[1]) << 16) | (cast(u32_t, buf[2]) << 8) | buf[3];
}

/*==============================================================================
  End of file
==============================================================================*/
