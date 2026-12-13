/* Freestanding libc subset. Implemented with rep-string ops so the compiler
 * cannot turn the loops back into calls to themselves. */
#include "kernel.h"

void *memcpy(void *d, const void *s, size_t n)
{
    void *r = d;
    size_t q = n >> 3, rem = n & 7;
    __asm__ volatile("rep movsq" : "+D"(d), "+S"(s), "+c"(q) : : "memory");
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(rem) : : "memory");
    return r;
}

void *memset(void *d, int c, size_t n)
{
    void *r = d;
    uint64_t pat = (uint8_t)c * 0x0101010101010101ULL;
    size_t q = n >> 3, rem = n & 7;
    __asm__ volatile("rep stosq" : "+D"(d), "+c"(q) : "a"(pat) : "memory");
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(rem) : "a"(pat) : "memory");
    return r;
}

void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;
    if (dp == sp || n == 0) return d;
    if (dp < sp || dp >= sp + n) return memcpy(d, s, n);
    for (size_t i = n; i > 0; i--) dp[i - 1] = sp[i - 1];
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

size_t strnlen(const char *s, size_t max) { size_t n = 0; while (n < max && s[n]) n++; return n; }

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}

size_t kstrlcpy(char *dst, const char *src, size_t n)
{
    size_t l = strlen(src);
    if (n) {
        size_t c = l >= n ? n - 1 : l;
        memcpy(dst, src, c);
        dst[c] = 0;
    }
    return l;
}

/* Decimal or 0x-prefixed hex. Rejects empty strings, junk and overflow. */
bool parse_u64(const char *s, uint64_t *out)
{
    if (!s || !*s) return false;
    unsigned base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; if (!*s) return false; }
    uint64_t v = 0;
    for (; *s; s++) {
        unsigned d;
        if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
        else if (base == 16 && *s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
        else if (base == 16 && *s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
        else return false;
        if (v > (~0ULL - d) / base) return false;
        v = v * base + d;
    }
    *out = v;
    return true;
}
