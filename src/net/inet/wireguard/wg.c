/*==============================================================================
File     wg.c

Author   Daniel Zorychta

Brief    WireGuard network interface.

         All cryptography, peer state and timers are handled by one thread of
         the interface. lwIP callbacks only put packets to its queue, so threads
         of programs and of other interfaces do not need bigger stacks and the
         TCPIP core lock is not held during calculations.

         Based on wireguardif.c of wireguard-lwip:
         Copyright (c) 2021 Daniel Hope (www.floorsense.nz), BSD-3-Clause,
         license text: wireguard.c.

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

/*==============================================================================
  Include files
==============================================================================*/
#include "kernel/sysfunc.h"
#include "lib/string.h"
#include "config.h"
#include "wg.h"
#include "wireguard.h"
#include "crypto.h"
#include "lwip/ip.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"
#include "lwip/udp.h"

/*==============================================================================
  Local macros
==============================================================================*/
#undef sys_mutex_lock
#undef sys_mutex_unlock

#define core_lock()   lwip_sys_mutex_lock(&lock_tcpip_core)
#define core_unlock() lwip_sys_mutex_unlock(&lock_tcpip_core)

#define QUEUE_LENGTH __WIREGUARD_QUEUE_LENGTH__

#define WG_MTU         1420
#define DATA_HDR_LEN   sizeof(struct message_transport_data)
#define MAX_PACKET_LEN (WG_MTU + 16 + DATA_HDR_LEN + WIREGUARD_AUTHTAG_LEN)

#define TIMER_PERIOD_MS 400

/* 6.5 Passive Keepalive: sent when nothing was sent for this time after received data */
#define PASSIVE_KEEPALIVE_MS (KEEPALIVE_TIMEOUT * 1000)

#if __ENABLE_URANDOM__ != _YES_
#error "WireGuard needs the URANDOM driver (__ENABLE_URANDOM__)"
#endif

#if LWIP_SINGLE_NETIF
#error "WireGuard needs many network interfaces (__NETWORK_LWIP_SINGLE_NETIF__ = 0)"
#endif

/*==============================================================================
  Local object types
==============================================================================*/
enum item_type {
        ITEM_RX,        /* datagram from the UDP port */
        ITEM_TX,        /* IP packet to encrypt */
        ITEM_CONFIGURE, /* wg_t::cfg */
        ITEM_STATUS,    /* wg_t::status */
        ITEM_STOP
};

typedef struct {
        enum item_type type;
        struct pbuf *p;
        ip_addr_t addr; /* source address (RX), address in tunnel (TX) */
        u16_t port;
} item_t;

typedef struct {
        u32_t rx_bytes;
        u32_t tx_bytes;
        u32_t handshake_ms; /* time of last confirmed handshake */
        u32_t data_rx_ms;   /* time of the first data without answer */
        bool handshake_done;
        bool answer_pending; /* data received, nothing sent since then */
} peer_info_t;

struct wg {
        inet_t *inet;
        kqueue_t *queue;
        ksem_t *done; /* request of the interface thread is finished */
        struct udp_pcb *pcb;
        u16_t port;
        u8_t rx_waiting; /* packets in queue */
        u8_t tx_waiting;
        int result; /* result of request */
        const NETM_INET_wg_config_t *cfg;
        NETM_INET_wg_status_t *status;
        size_t status_peers;
        peer_info_t info[WIREGUARD_MAX_PEERS];
        struct wireguard_device dev;
};

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int wg_thread(void *arg);
static err_t wg_output(struct netif *netif, struct pbuf *q, const ip4_addr_t *ipaddr);

/*==============================================================================
  Local objects
==============================================================================*/
static const _thread_attr_t THREAD_ATTR = {
        .priority = _PRIORITY_NORMAL,
        .stack_size = __WIREGUARD_THREAD_STACKSIZE__,
        .detached = true,
};

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function converts INET address to lwIP address.
 *
 * @param  addr         INET address
 *
 * @return lwIP address.
 */
//==============================================================================
static ip_addr_t to_lwip(NETM_INET_IPv4_t addr)
{
        ip_addr_t ip;
        ip_addr_set_ip4_u32_val(ip, lwip_htonl(addr));
        return ip;
}

//==============================================================================
/**
 * @brief  Function puts packet to the queue. RX and TX packets have separate
 *         limits, so received packets cannot block sending.
 *
 * @param  wg           interface
 * @param  item         packet
 * @param  waiting      counter of waiting packets
 *
 * @return True on success, false if queue is full (packet is not released).
 */
//==============================================================================
static bool enqueue(struct wg *wg, const item_t *item, u8_t *waiting)
{
        bool ok = false;

        sys_critical_section_begin();
        if (*waiting < QUEUE_LENGTH) {
                (*waiting)++;
                ok = true;
        }
        sys_critical_section_end();

        if (ok and (sys_queue_send(wg->queue, item, 0) != ESUCC)) {
                sys_critical_section_begin();
                (*waiting)--;
                sys_critical_section_end();
                ok = false;
        }

        return ok;
}

//==============================================================================
/**
 * @brief  Function removes packet from the counter of waiting packets.
 *
 * @param  waiting      counter
 */
//==============================================================================
static void dequeued(u8_t *waiting)
{
        sys_critical_section_begin();
        (*waiting)--;
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function called by lwIP when datagram is received (core is locked).
 *
 * @param  arg          interface
 * @param  pcb          UDP PCB
 * @param  p            datagram
 * @param  addr         source address
 * @param  port         source port
 */
//==============================================================================
static void udp_receive(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
        UNUSED_ARG1(pcb);

        struct wg *wg = arg;

        // packets of the tunnel must not be transported by the same tunnel
        bool ok = (ip_current_input_netif() != &wg->inet->netif) and (p->tot_len <= MAX_PACKET_LEN);

        // type of message is checked here, so other packets do not use the queue
        if (ok) {
                u8_t type[4];
                ok = (pbuf_copy_partial(p, type, sizeof(type), 0) == sizeof(type)) and
                        (type[0] >= MESSAGE_HANDSHAKE_INITIATION) and (type[0] <= MESSAGE_TRANSPORT_DATA) and
                        (type[1] == 0) and (type[2] == 0) and (type[3] == 0);
        }

        if (ok) {
                item_t item = {.type = ITEM_RX, .p = p, .addr = *addr, .port = port};
                ok = enqueue(wg, &item, &wg->rx_waiting);
        }

        if (not ok) {
                pbuf_free(p);
        }
}

//==============================================================================
/**
 * @brief  Function called by lwIP to send IP packet (core is locked).
 *
 * The packet is copied to the buffer with space for headers and authentication
 * tag. Encryption is done in place by the interface thread.
 *
 * @param  netif        lwIP interface
 * @param  q            packet
 * @param  ipaddr       address in the tunnel
 *
 * @return lwIP error.
 */
//==============================================================================
static err_t wg_output(struct netif *netif, struct pbuf *q, const ip4_addr_t *ipaddr)
{
        inet_t *inet = netif->state;
        struct wg *wg = inet->wg;

        if (not wg) {
                return ERR_IF;
        }

        // only packets of this system are sent, packets of other hosts are not forwarded to the tunnel
        const struct ip_hdr *hdr = q->payload;
        if ((q->len < IP_HLEN) or (q->tot_len > WG_MTU) or
                (ip4_addr_get_u32(&hdr->src) != ip4_addr_get_u32(netif_ip4_addr(netif)))) {
                return ERR_RTE;
        }

        // when queue is full TCP sends data again later
        if (wg->tx_waiting >= QUEUE_LENGTH) {
                return ERR_MEM;
        }

        u16_t padded = LWIP_MIN((q->tot_len + 15) & ~15, WG_MTU);
        struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, DATA_HDR_LEN + padded + WIREGUARD_AUTHTAG_LEN, PBUF_RAM);
        if (not p) {
                return ERR_MEM;
        }

        u8_t *data = cast(u8_t *, p->payload) + DATA_HDR_LEN;
        pbuf_copy_partial(q, data, q->tot_len, 0);
        memset(data + q->tot_len, 0, padded - q->tot_len);

        item_t item = {.type = ITEM_TX, .p = p, .port = 0};
        ip_addr_copy_from_ip4(item.addr, *ipaddr);

        if (not enqueue(wg, &item, &wg->tx_waiting)) {
                pbuf_free(p);
                return ERR_MEM;
        }

        return ERR_OK;
}

//==============================================================================
/**
 * @brief  Function initializes lwIP interface.
 *
 * @param  netif        lwIP interface
 *
 * @return ERR_OK.
 */
//==============================================================================
err_t _wg_netif_init(struct netif *netif)
{
        netif->name[0] = 'W';
        netif->name[1] = 'G';
        netif->output = wg_output;
        netif->linkoutput = NULL;
        netif->mtu = WG_MTU;
        netif->hwaddr_len = 0;
        netif->flags = 0;
        return ERR_OK;
}

//==============================================================================
/**
 * @brief  Function sends datagram to peer.
 *
 * @param  wg           interface
 * @param  p            datagram (released by function)
 * @param  addr         destination address
 * @param  port         destination port
 */
//==============================================================================
static void send_datagram(struct wg *wg, struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
        core_lock();
        if (wg->pcb) {
                udp_sendto(wg->pcb, p, addr, port);
        }
        core_unlock();

        pbuf_free(p);
}

//==============================================================================
/**
 * @brief  Function sends handshake message.
 *
 * @param  wg           interface
 * @param  msg          message
 * @param  len          message length
 * @param  addr         destination address
 * @param  port         destination port
 */
//==============================================================================
static void send_message(struct wg *wg, const void *msg, size_t len, const ip_addr_t *addr, u16_t port)
{
        struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, len, PBUF_RAM);
        if (p) {
                memcpy(p->payload, msg, len);
                send_datagram(wg, p, addr, port);
        }
}

//==============================================================================
/**
 * @brief  Function encrypts and sends transport data message.
 *
 * @param  wg           interface
 * @param  idx          peer index
 * @param  p            buffer: header, data (padded), authentication tag (released by function)
 */
//==============================================================================
static void send_data(struct wg *wg, size_t idx, struct pbuf *p)
{
        struct wireguard_peer *peer = &wg->dev.peers[idx];

        // key created as responder can be used after the first packet of initiator
        struct wireguard_keypair *key = &peer->curr_keypair;
        if (not key->valid or (not key->initiator and (key->last_rx == 0))) {
                key = &peer->prev_keypair;
        }

        if (not key->valid or (not key->initiator and (key->last_rx == 0)) or
                wireguard_expired(key->keypair_millis, REJECT_AFTER_TIME) or
                (key->sending_counter >= REJECT_AFTER_MESSAGES)) {
                pbuf_free(p);
                return;
        }

        struct message_transport_data *hdr = p->payload;
        size_t len = p->len - DATA_HDR_LEN - WIREGUARD_AUTHTAG_LEN;

        memset(hdr, 0, DATA_HDR_LEN);
        hdr->type = MESSAGE_TRANSPORT_DATA;
        hdr->receiver = key->remote_index;
        U64TO8_LITTLE(hdr->counter, key->sending_counter);

        wireguard_encrypt_packet(hdr->enc_packet, hdr->enc_packet, len, key);

        u32_t now = wireguard_sys_now();
        key->last_tx = now;
        peer->last_tx = now;

        peer_info_t *info = &wg->info[idx];
        info->tx_bytes += p->tot_len;
        info->answer_pending = false;

        if (len) {
                wg->inet->tx_packets++;
                wg->inet->tx_bytes += len;
        }

        send_datagram(wg, p, &peer->ip, peer->port);
}

//==============================================================================
/**
 * @brief  Function sends empty data message.
 *
 * @param  wg           interface
 * @param  idx          peer index
 */
//==============================================================================
static void send_keepalive(struct wg *wg, size_t idx)
{
        struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, DATA_HDR_LEN + WIREGUARD_AUTHTAG_LEN, PBUF_RAM);
        if (p) {
                send_data(wg, idx, p);
        }
}

//==============================================================================
/**
 * @brief  Function handles IP packet that should be sent by the tunnel.
 *
 * @param  wg           interface
 * @param  item         queue item
 */
//==============================================================================
static void handle_tx(struct wg *wg, item_t *item)
{
        for (size_t i = 0; i < WIREGUARD_MAX_PEERS; i++) {
                struct wireguard_peer *peer = &wg->dev.peers[i];
                struct wireguard_allowed_ip *allowed = &peer->allowed_source_ips[0];

                if (peer->valid and ip_addr_net_eq(&item->addr, &allowed->ip, &allowed->mask)) {
                        send_data(wg, i, item->p);
                        return;
                }
        }

        pbuf_free(item->p);
}

//==============================================================================
/**
 * @brief  Function checks authentication codes of handshake initiation. Under
 *         load the initiator must prove its address by cookie (5.3 Denial of
 *         Service Mitigation & Cookies).
 *
 * @param  wg           interface
 * @param  msg          message
 * @param  item         queue item
 *
 * @return True if message can be processed.
 */
//==============================================================================
static bool check_initiation(struct wg *wg, struct message_handshake_initiation *msg, const item_t *item)
{
        const u8_t *data = cast(const u8_t *, msg);

        if (not wireguard_check_mac1(&wg->dev, data, sizeof(*msg) - (2 * WIREGUARD_COOKIE_LEN), msg->mac1)) {
                return false;
        }

        if (not wireguard_is_under_load()) {
                return true;
        }

        u8_t source[6];
        u32_t ip = ip4_addr_get_u32(ip_2_ip4(&item->addr));
        memcpy(source, &ip, 4);
        U16TO8_BIG(source + 4, item->port);

        if (wireguard_check_mac2(&wg->dev, data, sizeof(*msg) - WIREGUARD_COOKIE_LEN, source, sizeof(source),
                    msg->mac2)) {
                return true;
        }

        struct message_cookie_reply reply;
        u32_t errors = _wg_platform_random_errors();
        wireguard_create_cookie_reply(&wg->dev, &reply, msg->mac1, msg->sender, source, sizeof(source));
        if (errors == _wg_platform_random_errors()) {
                send_message(wg, &reply, sizeof(reply), &item->addr, item->port);
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function handles handshake initiation.
 *
 * @param  wg           interface
 * @param  msg          message
 * @param  item         queue item
 */
//==============================================================================
static void handle_initiation(struct wg *wg, struct message_handshake_initiation *msg, const item_t *item)
{
        if (not check_initiation(wg, msg, item)) {
                return;
        }

        struct wireguard_peer *peer = wireguard_process_initiation_message(&wg->dev, msg);
        if (not peer) {
                return;
        }

        struct message_handshake_response response;
        u32_t errors = _wg_platform_random_errors();
        bool ok = wireguard_create_handshake_response(&wg->dev, peer, &response);

        if (errors != _wg_platform_random_errors()) {
                printk("WG: no random data, handshake rejected");
                ok = false;
        }

        if (ok) {
                peer->ip = item->addr;
                peer->port = item->port;
                wireguard_start_session(peer, false);
                send_message(wg, &response, sizeof(response), &item->addr, item->port);
        } else {
                crypto_zero(&peer->handshake, sizeof(peer->handshake));
        }

        crypto_zero(&response, sizeof(response));
}

//==============================================================================
/**
 * @brief  Function checks decrypted IP packet and passes it to lwIP.
 *
 * @param  wg           interface
 * @param  peer         peer
 * @param  p            IP packet (padded, released by function)
 */
//==============================================================================
static void input_packet(struct wg *wg, struct wireguard_peer *peer, struct pbuf *p)
{
        struct netif *netif = &wg->inet->netif;
        struct wireguard_allowed_ip *allowed = &peer->allowed_source_ips[0];

        if (p->len >= IP_HLEN) {
                // header is aligned: lwIP and CPU can need it
                u8_t *aligned = cast(u8_t *, cast(uintptr_t, p->payload) & ~cast(uintptr_t, 3));
                if (aligned != p->payload) {
                        memmove(aligned, p->payload, p->len);
                        p->payload = aligned;
                }

                const struct ip_hdr *hdr = p->payload;
                u16_t len = lwip_ntohs(IPH_LEN(hdr));

                ip_addr_t src;
                ip_addr_t dest;
                ip_addr_copy_from_ip4(src, hdr->src);
                ip_addr_copy_from_ip4(dest, hdr->dest);

                // only packets to this system are accepted (peers have no access to other networks)
                if ((IPH_V(hdr) == 4) and (len >= IP_HLEN) and (len <= p->len) and
                        ip_addr_net_eq(&src, &allowed->ip, &allowed->mask) and
                        ip_addr_eq(&dest, netif_ip_addr4(netif))) {

                        pbuf_realloc(p, len);

                        wg->inet->rx_packets++;
                        wg->inet->rx_bytes += len;

                        if (netif->input(p, netif) == ERR_OK) {
                                return;
                        }
                }
        }

        pbuf_free(p);
}

//==============================================================================
/**
 * @brief  Function handles transport data message.
 *
 * @param  wg           interface
 * @param  item         queue item (buffer is released by function)
 */
//==============================================================================
static void handle_data(struct wg *wg, item_t *item)
{
        struct pbuf *p = item->p;
        struct message_transport_data *msg = p->payload;
        u16_t datagram_len = p->len;

        struct wireguard_peer *peer = peer_lookup_by_receiver(&wg->dev, msg->receiver);
        if (peer) {
                size_t idx = wireguard_peer_index(&wg->dev, peer);
                peer_info_t *info = &wg->info[idx];
                struct wireguard_keypair *key = get_peer_keypair_for_idx(peer, msg->receiver);
                u64_t counter = U8TO64_LITTLE(msg->counter);
                size_t len = datagram_len - DATA_HDR_LEN;

                // counter is checked after authentication of packet (5.4.6)
                if (key and key->receiving_valid and not wireguard_expired(key->keypair_millis, REJECT_AFTER_TIME) and
                        (counter < REJECT_AFTER_MESSAGES) and
                        wireguard_decrypt_packet(msg->enc_packet, msg->enc_packet, len, counter, key) and
                        wireguard_check_replay(key, counter)) {

                        // peer can change its address (roaming)
                        peer->ip = item->addr;
                        peer->port = item->port;

                        u32_t now = wireguard_sys_now();
                        key->last_rx = now ? now : 1;
                        peer->last_rx = now;
                        info->rx_bytes += datagram_len;

                        if (key == &peer->next_keypair) {
                                info->handshake_ms = now;
                                info->handshake_done = true;
                        }
                        keypair_update(peer, key);

                        len -= WIREGUARD_AUTHTAG_LEN;
                        if (len) {
                                if (not info->answer_pending) {
                                        info->answer_pending = true;
                                        info->data_rx_ms = now;
                                }

                                pbuf_remove_header(p, DATA_HDR_LEN);
                                pbuf_realloc(p, len);
                                input_packet(wg, peer, p);
                                return;
                        }
                }
        }

        pbuf_free(p);
}

//==============================================================================
/**
 * @brief  Function handles received datagram.
 *
 * @param  wg           interface
 * @param  item         queue item
 */
//==============================================================================
static void handle_rx(struct wg *wg, item_t *item)
{
        // message must be in one buffer
        if (item->p->next) {
                struct pbuf *p = pbuf_clone(PBUF_TRANSPORT, PBUF_RAM, item->p);
                pbuf_free(item->p);
                item->p = p;
                if (not p) {
                        return;
                }
        }

        // handshake is never started by this side, so its responses are not expected
        switch (wireguard_get_message_type(item->p->payload, item->p->len)) {
        case MESSAGE_HANDSHAKE_INITIATION:
                handle_initiation(wg, item->p->payload, item);
                break;

        case MESSAGE_TRANSPORT_DATA:
                handle_data(wg, item);
                return;

        default:
                break;
        }

        pbuf_free(item->p);
}

//==============================================================================
/**
 * @brief  Function destroys expired key.
 *
 * @param  key          key
 */
//==============================================================================
static void destroy_expired(struct wireguard_keypair *key)
{
        if (key->valid and
                (wireguard_expired(key->keypair_millis, REJECT_AFTER_TIME) or
                        (key->sending_counter >= REJECT_AFTER_MESSAGES))) {
                keypair_destroy(key);
        }
}

//==============================================================================
/**
 * @brief  Function handles timers of peers.
 *
 * @param  wg           interface
 */
//==============================================================================
static void handle_timers(struct wg *wg)
{
        for (size_t i = 0; i < WIREGUARD_MAX_PEERS; i++) {
                struct wireguard_peer *peer = &wg->dev.peers[i];
                peer_info_t *info = &wg->info[i];

                if (not peer->valid) {
                        continue;
                }

                destroy_expired(&peer->curr_keypair);
                destroy_expired(&peer->prev_keypair);
                destroy_expired(&peer->next_keypair);

                if (info->answer_pending and ((wireguard_sys_now() - info->data_rx_ms) >= PASSIVE_KEEPALIVE_MS)) {
                        info->answer_pending = false;
                        send_keepalive(wg, i);
                }
        }
}

//==============================================================================
/**
 * @brief  Function checks configuration.
 *
 * @param  cfg          configuration
 *
 * @return One of @ref errno value.
 */
//==============================================================================
static int check_config(const NETM_INET_wg_config_t *cfg)
{
        static const u8_t ZERO[WIREGUARD_PRIVATE_KEY_LEN];

        if ((cfg->listen_port == 0) or (cfg->address == 0) or (cfg->peers_count and not cfg->peers) or
                (memcmp(cfg->private_key, ZERO, sizeof(ZERO)) == 0)) {
                return EINVAL;
        }

        if (cfg->peers_count > WIREGUARD_MAX_PEERS) {
                printk("WG: too many peers (%u, limit %u)", cast(uint, cfg->peers_count), WIREGUARD_MAX_PEERS);
                return ENOSPC;
        }

        for (size_t i = 0; i < cfg->peers_count; i++) {
                const NETM_INET_wg_peer_t *a = &cfg->peers[i];

                if (a->address == 0) {
                        return EINVAL;
                }

                // keys and networks must be unique
                for (size_t j = i + 1; j < cfg->peers_count; j++) {
                        const NETM_INET_wg_peer_t *b = &cfg->peers[j];
                        NETM_INET_IPv4_t mask = a->mask & b->mask;

                        if (((a->address & mask) == (b->address & mask)) or
                                (memcmp(a->public_key, b->public_key, sizeof(a->public_key)) == 0)) {
                                return EADDRINUSE;
                        }
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function opens UDP port.
 *
 * @param  wg           interface
 * @param  port         port
 *
 * @return One of @ref errno value.
 */
//==============================================================================
static int open_port(struct wg *wg, u16_t port)
{
        if (wg->pcb and (wg->port == port)) {
                return ESUCC;
        }

        int err = ENOMEM;

        core_lock();
        struct udp_pcb *pcb = udp_new();
        if (pcb) {
                if (udp_bind(pcb, IP_ANY_TYPE, port) == ERR_OK) {
                        udp_recv(pcb, udp_receive, wg);
                        if (wg->pcb) {
                                udp_remove(wg->pcb);
                        }
                        wg->pcb = pcb;
                        wg->port = port;
                        err = ESUCC;
                } else {
                        udp_remove(pcb);
                        err = EADDRINUSE;
                }
        }
        core_unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Function applies configuration. Sessions of peers that are not
 *         changed are kept.
 *
 * @param  wg           interface
 * @param  cfg          configuration (checked)
 *
 * @return One of @ref errno value.
 */
//==============================================================================
static int configure(struct wg *wg, const NETM_INET_wg_config_t *cfg)
{
        struct wireguard_device *dev = &wg->dev;

        int err = open_port(wg, cfg->listen_port);
        if (err) {
                return err;
        }

        // private key: stored key is clamped, so public keys are compared
        u8_t key[WIREGUARD_PRIVATE_KEY_LEN];
        memcpy(key, cfg->private_key, sizeof(key));
        key[0] &= 248;
        key[31] = (key[31] & 127) | 64;

        if (not dev->valid or not crypto_equal(key, dev->private_key, sizeof(key))) {
                crypto_zero(dev, sizeof(*dev));
                memset(wg->info, 0, sizeof(wg->info));

                u32_t errors = _wg_platform_random_errors();
                if (not wireguard_device_init(dev, key)) {
                        err = EINVAL;
                } else if (errors != _wg_platform_random_errors()) {
                        printk("WG: /dev/urandom is not available");
                        crypto_zero(dev, sizeof(*dev));
                        err = EIO;
                }
        }
        crypto_zero(key, sizeof(key));

        if (err) {
                return err;
        }

        // removed and changed peers
        for (size_t i = 0; i < WIREGUARD_MAX_PEERS; i++) {
                struct wireguard_peer *peer = &dev->peers[i];
                bool exists = false;

                for (size_t j = 0; peer->valid and (j < cfg->peers_count); j++) {
                        const NETM_INET_wg_peer_t *p = &cfg->peers[j];
                        exists |= (memcmp(p->public_key, peer->public_key, sizeof(p->public_key)) == 0) and
                                crypto_equal(p->preshared_key, peer->preshared_key, sizeof(p->preshared_key));
                }

                if (not exists) {
                        crypto_zero(peer, sizeof(*peer));
                        memset(&wg->info[i], 0, sizeof(wg->info[i]));
                }
        }

        // new peers and addresses
        for (size_t j = 0; j < cfg->peers_count; j++) {
                const NETM_INET_wg_peer_t *p = &cfg->peers[j];

                struct wireguard_peer *peer = peer_lookup_by_pubkey(dev, const_cast(p->public_key));
                if (not peer) {
                        peer = peer_alloc(dev);
                        if (not peer or not wireguard_peer_init(dev, peer, p->public_key, p->preshared_key)) {
                                printk("WG: invalid public key of peer %u", cast(uint, j));
                                err = EINVAL;
                                continue;
                        }
                }

                struct wireguard_allowed_ip *allowed = &peer->allowed_source_ips[0];
                allowed->ip = to_lwip(p->address);
                allowed->mask = to_lwip(p->mask);
                allowed->valid = true;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function reads status of interface (without private and preshared
 *         keys).
 *
 * @param  wg           interface
 * @param  status       status
 * @param  peers        number of peers in status buffer
 */
//==============================================================================
static void get_status(struct wg *wg, NETM_INET_wg_status_t *status, size_t peers)
{
        memcpy(status->public_key, wg->dev.public_key, sizeof(status->public_key));
        status->listen_port = wg->port;
        status->peers_count = 0;

        u32_t now = wireguard_sys_now();

        for (size_t i = 0; i < WIREGUARD_MAX_PEERS; i++) {
                const struct wireguard_peer *peer = &wg->dev.peers[i];
                const peer_info_t *info = &wg->info[i];

                if (not peer->valid) {
                        continue;
                }

                if (status->peers_count < peers) {
                        NETM_INET_wg_peer_status_t *p = &status->peers[status->peers_count];
                        memcpy(p->public_key, peer->public_key, sizeof(p->public_key));
                        p->address = lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(&peer->allowed_source_ips[0].ip)));
                        p->mask = lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(&peer->allowed_source_ips[0].mask)));
                        p->endpoint.addr = lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(&peer->ip)));
                        p->endpoint.port = peer->port;
                        p->rx_bytes = info->rx_bytes;
                        p->tx_bytes = info->tx_bytes;
                        p->handshake_age = info->handshake_done ? ((now - info->handshake_ms) / 1000)
                                                                : NETM_INET_WG_NO_HANDSHAKE;
                }

                status->peers_count++;
        }
}

//==============================================================================
/**
 * @brief  Interface thread.
 *
 * @param  arg          interface
 *
 * @return Always 0.
 */
//==============================================================================
static int wg_thread(void *arg)
{
        struct wg *wg = arg;
        clock_t timer = sys_get_uptime_ms();
        bool run = true;

        while (run) {
                item_t item;
                if (sys_queue_receive(wg->queue, &item, TIMER_PERIOD_MS) == ESUCC) {
                        switch (item.type) {
                        case ITEM_RX:
                                _wg_platform_set_under_load(wg->rx_waiting > ((QUEUE_LENGTH + 1) / 2));
                                handle_rx(wg, &item);
                                dequeued(&wg->rx_waiting);
                                break;

                        case ITEM_TX:
                                handle_tx(wg, &item);
                                dequeued(&wg->tx_waiting);
                                break;

                        case ITEM_CONFIGURE:
                                wg->result = configure(wg, wg->cfg);
                                sys_semaphore_signal(wg->done);
                                break;

                        case ITEM_STATUS:
                                get_status(wg, wg->status, wg->status_peers);
                                sys_semaphore_signal(wg->done);
                                break;

                        case ITEM_STOP:
                                run = false;
                                break;
                        }
                }

                if (run and sys_is_time_expired(timer, TIMER_PERIOD_MS)) {
                        timer = sys_get_uptime_ms();
                        handle_timers(wg);
                }
        }

        sys_semaphore_signal(wg->done);

        return 0;
}

//==============================================================================
/**
 * @brief  Function sends request to the interface thread and waits until it is
 *         finished. Must be called with locked access to the interface.
 *
 * Request uses memory of caller, so function waits also when the process is
 * killed (semaphore returns error immediately).
 *
 * @param  wg           interface
 * @param  type         request
 */
//==============================================================================
static void request(struct wg *wg, enum item_type type)
{
        item_t item = {.type = type};

        while (sys_queue_send(wg->queue, &item, 100) != ESUCC) {
                sys_sleep_ms(1);
        }

        while (sys_semaphore_wait(wg->done, 100) != ESUCC) {
                sys_sleep_ms(1);
        }
}

//==============================================================================
/**
 * @brief  Function releases memory and objects of interface.
 *
 * @param  wg           interface (thread is finished)
 */
//==============================================================================
static void release(struct wg *wg)
{
        if (wg->queue) {
                item_t item;
                while (sys_queue_receive(wg->queue, &item, 0) == ESUCC) {
                        if (item.p) {
                                pbuf_free(item.p);
                        }
                }
                sys_queue_destroy(wg->queue);
        }

        if (wg->done) {
                sys_semaphore_destroy(wg->done);
        }

        crypto_zero(wg, sizeof(*wg));
        _kfree(_MM_NET, cast(void **, &wg));
}

//==============================================================================
/**
 * @brief  Function creates interface thread and objects.
 *
 * @param  inet         interface container
 *
 * @return One of @ref errno value.
 */
//==============================================================================
static int start(inet_t *inet)
{
        struct wg *wg;
        int err = _kzalloc(_MM_NET, sizeof(*wg), 0, NULL, 0, 0, cast(void **, &wg));
        if (err) {
                return err;
        }

        wg->inet = inet;
        wireguard_init();

        // RX and TX packets have separate limits, two more items: request and stop
        err = sys_queue_create((2 * QUEUE_LENGTH) + 2, sizeof(item_t), &wg->queue);
        if (!err) {
                err = sys_semaphore_create(1, 0, &wg->done);
        }

        if (!err) {
                tid_t tid;
                err = sys_thread_create(wg_thread, &THREAD_ATTR, wg, &tid);
        }

        if (err) {
                release(wg);
                return err;
        }

        core_lock();
        inet->wg = wg;
        core_unlock();

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function configures WireGuard. The interface can be already
 *         configured, sessions of not changed peers are kept.
 *
 * @param  inet         interface container (access locked)
 * @param  cfg          configuration
 *
 * @return One of @ref errno value.
 */
//==============================================================================
int _wg_configure(inet_t *inet, const NETM_INET_wg_config_t *cfg)
{
        int err = check_config(cfg);
        if (err) {
                return err;
        }

        bool new = (inet->wg == NULL);
        if (new) {
                err = start(inet);
                if (err) {
                        return err;
                }
        }

        inet->wg->cfg = cfg;
        request(inet->wg, ITEM_CONFIGURE);
        inet->wg->cfg = NULL;
        err = inet->wg->result;

        if (err and new) {
                _wg_stop(inet);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function stops WireGuard and removes all keys from memory.
 *
 * @param  inet         interface container (access locked)
 */
//==============================================================================
void _wg_stop(inet_t *inet)
{
        struct wg *wg = inet->wg;
        if (not wg) {
                return;
        }

        // no new packets
        core_lock();
        inet->wg = NULL;
        if (wg->pcb) {
                udp_remove(wg->pcb);
                wg->pcb = NULL;
        }
        core_unlock();

        request(wg, ITEM_STOP);
        release(wg);
}

//==============================================================================
/**
 * @brief  Function returns status of WireGuard.
 *
 * @param  inet         interface container (access locked)
 * @param  status       status
 * @param  peers        number of peers in status buffer
 *
 * @return One of @ref errno value.
 */
//==============================================================================
int _wg_get_status(inet_t *inet, NETM_INET_wg_status_t *status, size_t peers)
{
        struct wg *wg = inet->wg;
        if (not wg) {
                return ENONET;
        }

        wg->status = status;
        wg->status_peers = peers;
        request(wg, ITEM_STATUS);
        wg->status = NULL;

        return ESUCC;
}

/*==============================================================================
  End of file
==============================================================================*/
