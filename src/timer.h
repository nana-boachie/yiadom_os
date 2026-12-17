#ifndef YIADOM_TIMER_H
#define YIADOM_TIMER_H

#include <stdint.h>

enum { TIMER_HZ = 100 };

void timer_init(void);
uint32_t timer_ticks(void);
uint32_t timer_milliseconds(void);

#endif
