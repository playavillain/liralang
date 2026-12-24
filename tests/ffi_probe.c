/* A tiny library for the FFI tests: every function reveals whether its
 * arguments arrived in the right registers and stack slots. */
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

/* Each argument gets its own decimal weight, so any swap changes the sum. */
EXPORT int64_t probe_ints(int32_t a, int32_t b, int32_t c, int32_t d,
                          int32_t e, int32_t f, int32_t g, int32_t h,
                          int32_t i) {
    return (int64_t)a * 100000000 + (int64_t)b * 10000000 + c * 1000000 +
           d * 100000 + e * 10000 + f * 1000 + g * 100 + h * 10 + i;
}

EXPORT double probe_doubles(double a, double b, double c, double d, double e,
                            double f, double g, double h, double i,
                            double j) {
    return a * 1e9 + b * 1e8 + c * 1e7 + d * 1e6 + e * 1e5 + f * 1e4 +
           g * 1e3 + h * 1e2 + i * 10 + j;
}

EXPORT float probe_floats(float a, float b, float c, float d, float e) {
    return a * 10000 + b * 1000 + c * 100 + d * 10 + e;
}

EXPORT double probe_mixed(int32_t a, double b, uint32_t c, float d, int64_t e,
                          double f, const char *s, float g, int32_t h) {
    return a * 1e8 + b * 1e7 + c * 1e6 + d * 1e5 + (double)e * 1e4 + f * 1e3 +
           (s ? s[0] - '0' : 0) * 1e2 + g * 10 + h;
}

EXPORT int32_t probe_negate(int32_t x) { return -x; }
EXPORT uint32_t probe_u32(uint32_t x) { return x; }
EXPORT int64_t probe_i64(int64_t x) { return x * 2; }
EXPORT const char *probe_hello(int32_t some) { return some ? "hello" : NULL; }
EXPORT void *probe_offset(void *p, int32_t by) {
    return p ? (char *)p + by : NULL;
}

EXPORT void probe_fill(uint8_t *out, int32_t n) {
    int32_t i;
    for (i = 0; i < n; i++) {
        out[i] = (uint8_t)(i + 1);
    }
}

/* Sum of UTF-16 code units, each multiplied by its position. */
EXPORT uint32_t probe_wsum(const uint16_t *s) {
    uint32_t sum = 0, i;
    for (i = 0; s && s[i]; i++) {
        sum += s[i] * (i + 1u);
    }
    return sum;
}

/* 0 when the caller left the stack 16-byte aligned. */
EXPORT int32_t probe_alignment(int32_t a, int32_t b, int32_t c, int32_t d,
                               int32_t e, int32_t f, int32_t g) {
    (void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g;
    return (int32_t)((uintptr_t)__builtin_frame_address(0) & 15u);
}
