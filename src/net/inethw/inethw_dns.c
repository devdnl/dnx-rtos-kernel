/*==============================================================================
File     inethw_dns.c

Author   Daniel Zorychta

Brief    DNS client of TCP/IP stack based on hardware sockets.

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
#include "inethw.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DNS_PORT       53
#define DNS_BUF_SIZE   512
#define DNS_HDR_SIZE   12
#define DNS_TIMEOUT_MS 1000
#define DNS_TRIES      4

#define DNS_FLAG_RESPONSE 0x8000
#define DNS_FLAG_RD       0x0100
#define DNS_RCODE_MASK    0x000F
#define DNS_RCODE_NXNAME  3
#define DNS_TYPE_A        1
#define DNS_CLASS_IN      1

/*==============================================================================
  Function definitions
==============================================================================*/
#if __NETWORK_INETHW_DNS__ > 0
//==============================================================================
/**
 * @brief  Function creates query.
 * @param  buf          buffer (DNS_BUF_SIZE)
 * @param  id           query ID
 * @param  name         host name
 * @return Size of query, 0 if name is invalid.
 */
//==============================================================================
static size_t create_query(u8_t *buf, u16_t id, const char *name)
{
        memset(buf, 0, DNS_HDR_SIZE);
        _inethw_put16(buf, id);
        _inethw_put16(buf + 2, DNS_FLAG_RD);
        _inethw_put16(buf + 4, 1);

        size_t n = DNS_HDR_SIZE;

        while (*name) {
                const char *dot = strchr(name, '.');
                size_t len = dot ? cast(size_t, dot - name) : strlen(name);

                if ((len == 0) or (len > 63) or (n + len + 6 > DNS_HDR_SIZE + 255)) {
                        return 0;
                }

                buf[n++] = len;
                memcpy(buf + n, name, len);
                n += len;
                name += len + (dot ? 1 : 0);
        }

        if (n == DNS_HDR_SIZE) {
                return 0;
        }

        buf[n++] = 0;
        _inethw_put16(buf + n, DNS_TYPE_A);
        _inethw_put16(buf + n + 2, DNS_CLASS_IN);

        return n + 4;
}

//==============================================================================
/**
 * @brief  Function skips name in message.
 * @param  buf          message
 * @param  len          size of message
 * @param  pos          position of name
 * @return Position after name (greater than len: invalid message).
 */
//==============================================================================
static size_t skip_name(const u8_t *buf, size_t len, size_t pos)
{
        while (pos < len) {
                if ((buf[pos] & 0xC0) == 0xC0) {
                        return pos + 2; // pointer
                }

                if (buf[pos] == 0) {
                        return pos + 1;
                }

                pos += buf[pos] + 1;
        }

        return len + 1;
}

//==============================================================================
/**
 * @brief  Function reads address from response.
 * @param  buf          response
 * @param  len          size of response
 * @param  id           query ID
 * @param  address      address
 * @return ESUCC: address found, ENXIO: name does not exist or it does not have
 *         address, EAGAIN: it is not response to the query or server failed.
 */
//==============================================================================
static int parse_response(const u8_t *buf, size_t len, u16_t id, u32_t *address)
{
        if ((len < DNS_HDR_SIZE) or (_inethw_get16(buf) != id)) {
                return EAGAIN;
        }

        u16_t flags = _inethw_get16(buf + 2);
        if (not(flags & DNS_FLAG_RESPONSE)) {
                return EAGAIN;
        }

        if (flags & DNS_RCODE_MASK) {
                return ((flags & DNS_RCODE_MASK) == DNS_RCODE_NXNAME) ? ENXIO : EAGAIN;
        }

        u16_t questions = _inethw_get16(buf + 4);
        u16_t answers = _inethw_get16(buf + 6);
        size_t pos = DNS_HDR_SIZE;

        while ((questions-- > 0) and (pos < len)) {
                pos = skip_name(buf, len, pos) + 4;
        }

        while (answers-- > 0) {
                pos = skip_name(buf, len, pos);
                if (pos + 10 > len) {
                        break;
                }

                u16_t type = _inethw_get16(buf + pos);
                u16_t class = _inethw_get16(buf + pos + 2);
                u16_t size = _inethw_get16(buf + pos + 8);
                pos += 10;

                if ((type == DNS_TYPE_A) and (class == DNS_CLASS_IN) and (size == 4) and (pos + 4 <= len)) {
                        *address = _inethw_get32(buf + pos);
                        return ESUCC;
                }

                pos += size; // e.g. CNAME, its address is the next record
        }

        return ENXIO;
}

//==============================================================================
/**
 * @brief  Function sends query to server and waits for response.
 * @param  inet         interface
 * @param  sock         socket
 * @param  buf          buffer (DNS_BUF_SIZE)
 * @param  server       server address
 * @param  name         host name
 * @param  address      address
 * @return ESUCC: address found, ENXIO: name does not exist, EAGAIN: no response,
 *         otherwise other error.
 */
//==============================================================================
static int query(inethw_t *inet, INET_socket_t *sock, u8_t *buf, u32_t server, const char *name, u32_t *address)
{
        NETM_INET_sockaddr_t addr = {.addr = server, .port = DNS_PORT};
        u16_t id = _inethw_rand(inet) >> 8;

        size_t n = create_query(buf, id, name);
        if (n == 0) {
                return EINVAL;
        }

        int err = INET_socket_sendto(inet, sock, buf, n, NETM_FLAGS__NONE, &addr, sizeof(addr), &n);

        clock_t tref = sys_get_uptime_ms();

        while (!err) {
                clock_t elapsed = sys_get_uptime_ms() - tref;
                if (elapsed >= DNS_TIMEOUT_MS) {
                        return EAGAIN;
                }

                INET_socket_set_recv_timeout(inet, sock, DNS_TIMEOUT_MS - elapsed);

                NETM_INET_sockaddr_t from;
                err = INET_socket_recvfrom(inet, sock, buf, DNS_BUF_SIZE, NETM_FLAGS__NONE, &from, sizeof(from), &n);
                if (!err and (from.addr == server) and (from.port == DNS_PORT)) {
                        err = parse_response(buf, n, id, address);
                        if (err != EAGAIN) {
                                return err;
                        }
                        err = ESUCC;
                }
        }

        return (err == ETIME) ? EAGAIN : err;
}
#endif

//==============================================================================
/**
 * @brief  Function resolves host name.
 * @param  inet         interface
 * @param  name         host name
 * @param  address      address
 * @return One of @ref errno value: ENXIO if name is unknown, ETIME if there is
 *         no response, ENOTSUP if there is no DNS server or client is disabled.
 */
//==============================================================================
int _inethw_dns_resolve(inethw_t *inet, const char *name, u32_t *address)
{
#if __NETWORK_INETHW_DNS__ > 0
        struct dns_io {
                INET_socket_t sock;
                u8_t buf[DNS_BUF_SIZE];
        } *io = NULL;

        u32_t dns[INETHW_DNS_SERVERS];
        memcpy(dns, inet->dns, sizeof(dns));

        if (dns[0] == 0) {
                return ENOTSUP;
        }

        int err = _inethw_zalloc(sizeof(*io), cast(void **, &io));
        if (err) {
                return err;
        }

        err = INET_socket_create(inet, NETM_SOCKET_TYPE__DATAGRAM, 0, &io->sock);
        if (!err) {
                io->sock.reserved = true;
                err = EAGAIN;

                for (size_t i = 0; (err == EAGAIN) and (i < DNS_TRIES); i++) {
                        u32_t server = dns[i % INETHW_DNS_SERVERS];
                        err = query(inet, &io->sock, io->buf, server ? server : dns[0], name, address);
                }

                INET_socket_destroy(inet, &io->sock);
        }

        _inethw_free(cast(void **, &io));

        return (err == EAGAIN) ? ETIME : err;
#else
        UNUSED_ARG3(inet, name, address);
        return ENOTSUP;
#endif
}

/*==============================================================================
  End of file
==============================================================================*/
