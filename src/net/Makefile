# Makefile for GNU make
ifeq ($(_ENABLE_NETWORK_), _YES_)
   CSRC_CORE += net/netm.c
   
   ifeq ($(__ENABLE_UDS_STACK__), _YES_)
      CSRC_CORE   += net/uds/uds.c
      HDRLOC_CORE += net/uds
   endif
   
   ifeq ($(__ENABLE_TCPIP_STACK__), _YES_)
   # network device with own TCP/IP stack is used instead of lwIP
   ifeq ($(__ENABLE_TCPIP_HW_SOCKETS__), _YES_)
      CSRC_CORE   += net/inethw/inethw.c
      CSRC_CORE   += net/inethw/inethw_dhcp.c
      CSRC_CORE   += net/inethw/inethw_dns.c
      HDRLOC_CORE += net/inethw
   else
      CSRC_CORE   += net/inet/lwip/core/init.c
      CSRC_CORE   += net/inet/lwip/core/def.c
      CSRC_CORE   += net/inet/lwip/core/dns.c
      CSRC_CORE   += net/inet/lwip/core/inet_chksum.c
      CSRC_CORE   += net/inet/lwip/core/ip.c
      CSRC_CORE   += net/inet/lwip/core/mem.c
      CSRC_CORE   += net/inet/lwip/core/memp.c
      CSRC_CORE   += net/inet/lwip/core/netif.c
      CSRC_CORE   += net/inet/lwip/core/pbuf.c
      CSRC_CORE   += net/inet/lwip/core/raw.c
      CSRC_CORE   += net/inet/lwip/core/stats.c
      CSRC_CORE   += net/inet/lwip/core/sys.c
      CSRC_CORE   += net/inet/lwip/core/altcp.c
      CSRC_CORE   += net/inet/lwip/core/altcp_alloc.c
      CSRC_CORE   += net/inet/lwip/core/altcp_tcp.c
      CSRC_CORE   += net/inet/lwip/core/tcp.c
      CSRC_CORE   += net/inet/lwip/core/tcp_in.c
      CSRC_CORE   += net/inet/lwip/core/tcp_out.c
      CSRC_CORE   += net/inet/lwip/core/timeouts.c
      CSRC_CORE   += net/inet/lwip/core/udp.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/acd.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/autoip.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/dhcp.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/etharp.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/icmp.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/igmp.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/ip4_frag.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/ip4.c
      CSRC_CORE   += net/inet/lwip/core/ipv4/ip4_addr.c
      CSRC_CORE   += net/inet/lwip/api/api_lib.c
      CSRC_CORE   += net/inet/lwip/api/api_msg.c
      CSRC_CORE   += net/inet/lwip/api/err.c
      CSRC_CORE   += net/inet/lwip/api/if_api.c
      CSRC_CORE   += net/inet/lwip/api/netbuf.c
      CSRC_CORE   += net/inet/lwip/api/netdb.c
      CSRC_CORE   += net/inet/lwip/api/netifapi.c
      CSRC_CORE   += net/inet/lwip/api/sockets.c
      CSRC_CORE   += net/inet/lwip/api/tcpip.c
      CSRC_CORE   += net/inet/lwip/netif/ethernet.c
      CSRC_CORE   += net/inet/arch/inet_drv.c
      CSRC_CORE   += net/inet/arch/inet.c
      CSRC_CORE   += net/inet/arch/sys_arch.c
      
      HDRLOC_CORE += net/inet/lwip/include/ipv4
      HDRLOC_CORE += net/inet/lwip/include
      HDRLOC_CORE += net/inet/lwip/
      HDRLOC_CORE += net/inet/arch
      HDRLOC_CORE += net/inet

      ifeq ($(__ENABLE_WIREGUARD__), _YES_)
         CSRC_CORE   += lib/wgcrypto/crypto.c
         CSRC_CORE   += lib/wgcrypto/crypto/refc/blake2s.c
         CSRC_CORE   += lib/wgcrypto/crypto/refc/chacha20.c
         CSRC_CORE   += lib/wgcrypto/crypto/refc/chacha20poly1305.c
         CSRC_CORE   += lib/wgcrypto/crypto/refc/poly1305-donna.c
         CSRC_CORE   += lib/wgcrypto/crypto/refc/x25519.c
         CSRC_CORE   += net/inet/wireguard/wireguard.c
         CSRC_CORE   += net/inet/wireguard/wg.c
         CSRC_CORE   += net/inet/wireguard/wg_platform.c
         HDRLOC_CORE += lib/wgcrypto
         HDRLOC_CORE += net/inet/wireguard
      endif
   endif
   endif

   ifeq ($(__ENABLE_SIPC_STACK__), _YES_)
      CSRC_CORE   += net/sipc/sipc.c
      CSRC_CORE   += net/sipc/sipcbuf.c
      HDRLOC_CORE += net/sipc
   endif
   
   ifeq ($(__ENABLE_CANNET_STACK__), _YES_)
      CSRC_CORE   += net/cannet/cannet.c
      CSRC_CORE   += net/cannet/cannetbuf.c
      HDRLOC_CORE += net/cannet
   endif
endif
