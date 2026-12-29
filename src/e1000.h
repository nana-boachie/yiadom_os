#ifndef YIADOM_E1000_H
#define YIADOM_E1000_H

#include <stdint.h>

/* The Intel 8254x ("e1000") network card. Everything here must run with
   interrupts off, as net.c does. */
int e1000_start(uint8_t mac[6]); /* 0 if there is no card */

/* The next packet received, or 0. Call e1000_received when done with it. */
const uint8_t *e1000_receive(uint32_t *length);
void e1000_received(void);

/* The 2 KiB buffer to build the next packet in (0 if the card is still busy
   sending all of them), then send its first `length` bytes. */
uint8_t *e1000_send_buffer(void);
void e1000_send(uint32_t length);

#endif
