#ifndef YIADOM_SERIAL_H
#define YIADOM_SERIAL_H

/* COM1 mirrors all console output, which makes headless testing and logging
   possible (QEMU: -serial stdio or -serial file:log.txt). */
void serial_init(void);
void serial_putc(char c);

#endif
