#ifndef YIADOM_PIC_H
#define YIADOM_PIC_H

/* The two 8259 programmable interrupt controllers. */
void pic_init(void);
void pic_unmask(unsigned irq);
void pic_send_eoi(unsigned irq);
int pic_is_spurious(unsigned irq);

#endif
