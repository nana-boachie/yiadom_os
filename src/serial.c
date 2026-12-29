#include "serial.h"
#include "io.h"

enum { COM1 = 0x3F8 };

void serial_init(void)
{
    outb(COM1 + 1, 0x00); /* no serial interrupts */
    outb(COM1 + 3, 0x80); /* expose the baud rate divisor */
    outb(COM1 + 0, 0x03); /* 115200 / 3 = 38400 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); /* 8 data bits, no parity, 1 stop bit */
    outb(COM1 + 2, 0xC7); /* enable and clear the FIFOs */
    outb(COM1 + 4, 0x0B);
}

static void raw(char c)
{
    while (!(inb(COM1 + 5) & 0x20)) {
    }
    outb(COM1, (uint8_t)c);
}

void serial_putc(char c)
{
    if (c == '\n')
        raw('\r');
    if (c == '\b') {
        raw('\b');
        raw(' ');
    }
    raw(c);
}
