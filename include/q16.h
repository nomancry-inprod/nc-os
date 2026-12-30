#ifndef NCOS_Q16_H
#define NCOS_Q16_H

#include <stdint.h>

/* Pure Integer Q16.16 Fixed-Point Arithmetic (Zero FPU/SSE, Zero Signed Overflow UB) */
typedef int32_t q16_t;

#define Q16_SHIFT 16
#define Q16_ONE   ((q16_t)(1 << Q16_SHIFT))
#define Q16_HALF  ((q16_t)(1 << (Q16_SHIFT - 1)))
#define Q16_MAX   ((q16_t)0x7FFFFFFF)
#define Q16_MIN   ((q16_t)(-0x7FFFFFFF - 1))

static inline q16_t q16_from_int(int32_t x) {
    int64_t v = (int64_t)x * (int64_t)Q16_ONE;
    if (v > (int64_t)Q16_MAX) {
        return Q16_MAX;
    }
    if (v < (int64_t)Q16_MIN) {
        return Q16_MIN;
    }
    return (q16_t)v;
}

static inline q16_t q16_add(q16_t a, q16_t b) {
    int64_t s = (int64_t)a + (int64_t)b;
    if (s > (int64_t)Q16_MAX) {
        return Q16_MAX;
    }
    if (s < (int64_t)Q16_MIN) {
        return Q16_MIN;
    }
    return (q16_t)s;
}

static inline q16_t q16_sub(q16_t a, q16_t b) {
    int64_t d = (int64_t)a - (int64_t)b;
    if (d > (int64_t)Q16_MAX) {
        return Q16_MAX;
    }
    if (d < (int64_t)Q16_MIN) {
        return Q16_MIN;
    }
    return (q16_t)d;
}

static inline q16_t q16_mul(q16_t a, q16_t b) {
    int64_t p = ((int64_t)a * (int64_t)b) / (int64_t)Q16_ONE;
    if (p > (int64_t)Q16_MAX) {
        return Q16_MAX;
    }
    if (p < (int64_t)Q16_MIN) {
        return Q16_MIN;
    }
    return (q16_t)p;
}

static inline q16_t q16_div(q16_t a, q16_t b) {
    int64_t q;
    if (b == 0) {
        return (a >= 0) ? Q16_MAX : Q16_MIN;
    }
    q = ((int64_t)a * (int64_t)Q16_ONE) / (int64_t)b;
    if (q > (int64_t)Q16_MAX) {
        return Q16_MAX;
    }
    if (q < (int64_t)Q16_MIN) {
        return Q16_MIN;
    }
    return (q16_t)q;
}

static inline q16_t q16_relu(q16_t x) {
    return (x > 0) ? x : 0;
}

static inline q16_t q16_clamp(q16_t x, q16_t lo, q16_t hi) {
    if (x < lo) {
        return lo;
    }
    if (x > hi) {
        return hi;
    }
    return x;
}

#endif /* NCOS_Q16_H */
