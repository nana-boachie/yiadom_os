#include "pic.h"
#include "io.h"

enum {
    MASTER_COMMAND = 0x20, MASTER_DATA = 0x21,
    SLAVE_COMMAND = 0xA0, SLAVE_DATA = 0xA1,
    END_OF_INTERRUPT = 0x20, READ_ISR = 0x0B,
};

void pic_init(void)
{
    /* By default IRQs 0-7 land on vectors 8-15, which collide with CPU
       exceptions. Reinitialise both chips to use vectors 32-47. */
    outb(MASTER_COMMAND, 0x11); io_wait();
    outb(SLAVE_COMMAND, 0x11);  io_wait();
    outb(MASTER_DATA, 32);      io_wait(); /* master vector offset */
    outb(SLAVE_DATA, 40);       io_wait(); /* slave vector offset */
    outb(MASTER_DATA, 4);       io_wait(); /* slave is on master IRQ 2 */
    outb(SLAVE_DATA, 2);        io_wait(); /* slave cascade identity */
    outb(MASTER_DATA, 0x01);    io_wait(); /* 8086 mode */
    outb(SLAVE_DATA, 0x01);     io_wait();

    /* Mask everything except the cascade line; drivers unmask their IRQ. */
    outb(MASTER_DATA, 0xFB);
    outb(SLAVE_DATA, 0xFF);
}

void pic_unmask(unsigned irq)
{
    uint16_t port = MASTER_DATA;
    if (irq >= 8) {
        port = SLAVE_DATA;
        irq -= 8;
    }
    outb(port, (uint8_t)(inb(port) & ~(1u << irq)));
}

void pic_send_eoi(unsigned irq)
{
    if (irq >= 8)
        outb(SLAVE_COMMAND, END_OF_INTERRUPT);
    outb(MASTER_COMMAND, END_OF_INTERRUPT);
}

/* IRQ 7 and 15 can fire without a real device behind them. The in-service
   register tells whether the interrupt is genuine. */
int pic_is_spurious(unsigned irq)
{
    if (irq == 7) {
        outb(MASTER_COMMAND, READ_ISR);
        return !(inb(MASTER_COMMAND) & 0x80);
    }
    if (irq == 15) {
        outb(SLAVE_COMMAND, READ_ISR);
        if (!(inb(SLAVE_COMMAND) & 0x80)) {
            outb(MASTER_COMMAND, END_OF_INTERRUPT); /* master saw IRQ 2 */
            return 1;
        }
    }
    return 0;
}
