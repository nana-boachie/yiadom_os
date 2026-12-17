#ifndef YIADOM_KSTRING_H
#define YIADOM_KSTRING_H

#include <stddef.h>

/* The compiler may emit calls to memset, memcpy and memmove on its own, so
   these keep their standard names. */
void *memset(void *dest, int value, size_t count);
void *memcpy(void *dest, const void *src, size_t count);
void *memmove(void *dest, const void *src, size_t count);
int memcmp(const void *a, const void *b, size_t count);
size_t strlen(const char *text);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t count);
void strlcopy(char *dest, const char *src, size_t size);
void strlcat(char *dest, const char *src, size_t size); /* appends, always terminated */
char *strchr(const char *text, int c);

#endif
