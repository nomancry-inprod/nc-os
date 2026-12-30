#include "ncos.h"

size_t kstrlen(const char *s) {
    size_t n = 0;
    if (!s) {
        return 0;
    }
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

int kstrcmp(const char *a, const char *b) {
    size_t i = 0;
    if (!a || !b) {
        return (a == b) ? 0 : (a ? 1 : -1);
    }
    while (a[i] != '\0' && a[i] == b[i]) {
        i++;
    }
    return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
}

int kstrncmp(const char *a, const char *b, size_t n) {
    size_t i;
    if (n == 0) {
        return 0;
    }
    if (!a || !b) {
        return (a == b) ? 0 : (a ? 1 : -1);
    }
    for (i = 0; i < n; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
    }
    return 0;
}

char *kstrncpy(char *dst, const char *src, size_t n) {
    size_t i;
    if (!dst || !src || n == 0) {
        return dst;
    }
    for (i = 0; i + 1 < n && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
    return dst;
}

void *kmemset(void *dst, int val, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    size_t i;
    for (i = 0; i < n; i++) {
        p[i] = (uint8_t)val;
    }
    return dst;
}

void *kmemcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    for (i = 0; i < n; i++) {
        d[i] = s[i];
    }
    return dst;
}

int kmemcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    size_t i;
    for (i = 0; i < n; i++) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

char ktolower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

bool kparse_u64(const char *s, uint64_t *out) {
    uint64_t acc = 0;
    size_t i = 0;
    if (!s || !out || s[0] == '\0') {
        return false;
    }
    while (s[i] != '\0') {
        uint64_t digit;
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        digit = (uint64_t)(s[i] - '0');
        if (acc > (UINT64_MAX - digit) / 10U) {
            return false;
        }
        acc = acc * 10U + digit;
        i++;
    }
    *out = acc;
    return true;
}

void ku64_to_str(uint64_t val, char *buf, size_t buf_sz) {
    char tmp[24];
    size_t len = 0;
    size_t i;
    if (!buf || buf_sz == 0) {
        return;
    }
    if (val == 0) {
        if (buf_sz >= 2) {
            buf[0] = '0';
            buf[1] = '\0';
        } else {
            buf[0] = '\0';
        }
        return;
    }
    while (val > 0 && len < sizeof(tmp)) {
        tmp[len++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    if (len + 1 > buf_sz) {
        len = buf_sz - 1;
    }
    for (i = 0; i < len; i++) {
        buf[i] = tmp[len - 1U - i];
    }
    buf[len] = '\0';
}

void ki64_to_str(int64_t val, char *buf, size_t buf_sz) {
    uint64_t mag;
    if (!buf || buf_sz == 0) {
        return;
    }
    if (val < 0) {
        if (buf_sz < 2) {
            buf[0] = '\0';
            return;
        }
        buf[0] = '-';
        mag = (uint64_t)(-(val + 1)) + 1U;
        ku64_to_str(mag, buf + 1, buf_sz - 1);
    } else {
        ku64_to_str((uint64_t)val, buf, buf_sz);
    }
}

void khex_to_str(uint64_t val, char *buf, size_t buf_sz) {
    static const char hex[] = "0123456789ABCDEF";
    char tmp[16];
    size_t len = 0;
    size_t i;
    if (!buf || buf_sz < 3) {
        if (buf && buf_sz > 0) {
            buf[0] = '\0';
        }
        return;
    }
    buf[0] = '0';
    buf[1] = 'x';
    if (val == 0) {
        if (buf_sz >= 4) {
            buf[2] = '0';
            buf[3] = '\0';
        } else {
            buf[2] = '\0';
        }
        return;
    }
    while (val > 0 && len < sizeof(tmp)) {
        tmp[len++] = hex[val & 0xFU];
        val >>= 4;
    }
    if (len + 3 > buf_sz) {
        len = buf_sz - 3;
    }
    for (i = 0; i < len; i++) {
        buf[2 + i] = tmp[len - 1U - i];
    }
    buf[2 + len] = '\0';
}

uint32_t kcrc32(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFU;
    size_t i;
    int bit;
    if (!p) {
        return 0U;
    }
    for (i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}
