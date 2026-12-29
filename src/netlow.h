#ifndef YIADOM_NETLOW_H
#define YIADOM_NETLOW_H

#include <stdint.h>

/* What net.c and tcp.c share. Call all of it with interrupts off. */
enum { NET_HEADERS = 34, NET_MTU = 1500, PROTOCOL_TCP = 6 }; /* Ethernet + IPv4 headers */

uint16_t get16(const uint8_t *p); /* network byte order: big-endian */
uint32_t get32(const uint8_t *p);
void put16(uint8_t *p, uint32_t value);
void put32(uint8_t *p, uint32_t value);

/* The Internet checksum. `sum` carries on from a pseudo-header, if any. */
uint16_t net_checksum(const uint8_t *data, uint32_t length, uint32_t sum);
uint32_t net_pseudo_sum(uint32_t src, uint32_t dst, uint32_t protocol, uint32_t length);

/* Starts an IPv4 packet: returns where its `length` payload bytes go, to be
   filled in before net_ip_send. 0 if it can't be sent yet, because the next
   hop's hardware address isn't known: an ARP request has gone out, and the
   caller should try again a little later. */
uint8_t *net_ip_begin(uint32_t dst, uint8_t protocol, uint32_t length);
void net_ip_send(void);
uint32_t net_our_ip(void); /* 0 until DHCP gives us one */

void tcp_segment(uint32_t src, const uint8_t *segment, uint32_t length); /* one arrived */
void tcp_timers(void); /* every 10 ms */

#endif
