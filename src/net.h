#ifndef YIADOM_NET_H
#define YIADOM_NET_H

#include <stdint.h>

/* The network stack, written in Rust (src/rust/net.rs and tcp.rs).
   Addresses are in host order: 10.0.2.15 is 0x0A00020F. */

struct net_info {
    uint32_t ip, mask, gateway, dns;
    uint8_t mac[6];
    uint8_t card;       /* a network card was found */
    uint8_t configured; /* DHCP gave us an address */
};

/* Finds an e1000 card and starts the "net" task, which asks DHCP for an
   address. 1 (and the card's address in mac) if there is a card. */
int net_start(uint8_t mac[6]);
void net_info(struct net_info *info);
/* A name, or a dotted address: 0 and *ip set; -1 no such name; -2 no answer. */
int net_resolve(const char *name, uint32_t length, uint32_t *ip);
int net_ping(uint32_t ip, uint32_t sequence, uint32_t timeout_ms); /* ms, or -1 */

/* TCP connections, owned by a program (its pid). */
int tcp_connect(uint32_t owner, uint32_t ip, uint32_t port); /* id 1-8, or -1 refused, -2 timeout, -3 no network, -4 full */
int tcp_send(uint32_t owner, uint32_t id, const void *data, uint32_t length);
int tcp_receive(uint32_t owner, uint32_t id, void *buffer, uint32_t capacity); /* 0 at the end */
void tcp_close(uint32_t owner, uint32_t id);
void tcp_program_ended(uint32_t owner);

#endif
