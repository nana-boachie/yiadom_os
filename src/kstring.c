#include "kstring.h"
#include <stdint.h>

void *memset(void *dest, int value, size_t count)
{
    uint8_t *d = dest;
    for (size_t i = 0; i < count; ++i)
        d[i] = (uint8_t)value;
    return dest;
}

void *memcpy(void *dest, const void *src, size_t count)
{
    uint8_t *d = dest;
    const uint8_t *s = src;
    for (size_t i = 0; i < count; ++i)
        d[i] = s[i];
    return dest;
}

void *memmove(void *dest, const void *src, size_t count)
{
    uint8_t *d = dest;
    const uint8_t *s = src;
    if (d < s) {
        for (size_t i = 0; i < count; ++i)
            d[i] = s[i];
    } else {
        for (size_t i = count; i > 0; --i)
            d[i - 1] = s[i - 1];
    }
    return dest;
}

int memcmp(const void *a, const void *b, size_t count)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < count; ++i)
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    return 0;
}

/* Rust compares byte slices with bcmp: only "equal or not" matters. */
int bcmp(const void *a, const void *b, size_t count)
{
    return memcmp(a, b, count);
}

size_t strlen(const char *text)
{
    size_t n = 0;
    while (text[n])
        ++n;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return (uint8_t)*a - (uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (a[i] != b[i] || !a[i])
            return (uint8_t)a[i] - (uint8_t)b[i];
    }
    return 0;
}

void strlcopy(char *dest, const char *src, size_t size)
{
    if (!size)
        return;
    size_t i = 0;
    for (; i + 1 < size && src[i]; ++i)
        dest[i] = src[i];
    dest[i] = 0;
}

void strlcat(char *dest, const char *src, size_t size)
{
    size_t length = strlen(dest);
    if (length < size)
        strlcopy(dest + length, src, size - length);
}

char *strchr(const char *text, int c)
{
    for (;; ++text) {
        if (*text == (char)c)
            return (char *)text;
        if (!*text)
            return 0;
    }
}
