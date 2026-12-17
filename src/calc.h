#ifndef YIADOM_CALC_H
#define YIADOM_CALC_H

#include <stdint.h>

/* Evaluates integer arithmetic: + - * / % ( ), unary minus, decimal and
   0x hex numbers. Returns 0 on success, or sets *error and returns -1. */
int calc_evaluate(const char *expression, int32_t *result, const char **error);

#endif
