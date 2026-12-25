/* The `buffer` module: growable bytes with read and write cursors. All
 * multi-byte values are little-endian and all offsets count from 0, as in the
 * C structures and file formats buffers are used for. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib_internal.h"

#define FN(name) static int name(LiraInterpreter *vm, int argc, LiraValue *args)

#define SELF(fn)                                                   \
    LiraBuffer *b;                                                 \
    do {                                                           \
        if (argc < 1 || args[0].type != LIRA_VAL_BUFFER) {         \
            return lira_bad_arg(vm, fn, 0, "buffer", argc, args);  \
        }                                                          \
        b = args[0].as.buffer;                                     \
    } while (0)

/* An integer argument in [low, high); returns 0 after reporting. */
static int integer(LiraInterpreter *vm, int argc, const LiraValue *args, int i,
                   double low, double high, const char *fn, double *out) {
    double d;
    if (i >= argc || args[i].type != LIRA_VAL_NUMBER) {
        lira_bad_arg(vm, fn, i, "number", argc, args);
        return 0;
    }
    d = args[i].as.number;
    if (!(d >= low && d < high) || d != floor(d)) {
        lira_throw(vm, "bad argument #%d to '%s' (integer in [%.0f, %.0f) "
                       "expected, got %.14g)",
                   i + 1, fn, low, high, d);
        return 0;
    }
    *out = d;
    return 1;
}

static int offset(LiraInterpreter *vm, int argc, const LiraValue *args, int i,
                  const char *fn, size_t *out) {
    double d;
    if (!integer(vm, argc, args, i, 0, (double)LIRA_BUFFER_LIMIT + 1, fn, &d)) {
        return 0;
    }
    *out = (size_t)d;
    return 1;
}

/* Room for `n` bytes at the write cursor, which advances past them. */
static unsigned char *reserve(LiraInterpreter *vm, LiraBuffer *b, size_t n) {
    unsigned char *at;
    if (n > LIRA_BUFFER_LIMIT - b->write ||
        !lira_buffer_resize(&vm->gc, b,
                            b->write + n > b->length ? b->write + n
                                                     : b->length)) {
        lira_throw(vm, "buffer is too large");
        return NULL;
    }
    at = b->data + b->write;
    b->write += n;
    return at;
}

/* The next `n` bytes at the read cursor, which advances past them. */
static const unsigned char *consume(LiraInterpreter *vm, LiraBuffer *b,
                                    size_t n, const char *fn) {
    const unsigned char *at;
    if (b->read > b->length || n > b->length - b->read) {
        lira_throw(vm, "%s: read past the end of the buffer (offset %lu, "
                       "length %lu)",
                   fn, (unsigned long)b->read, (unsigned long)b->length);
        return NULL;
    }
    at = b->data + b->read;
    b->read += n;
    return at;
}

/* buffer.new([size]) -> size zero bytes; both cursors at 0 */
FN(f_new) {
    size_t size = 0;
    LiraBuffer *b;
    if (argc > 0 && !offset(vm, argc, args, 0, "buffer.new", &size)) {
        return -1;
    }
    b = lira_buffer_new(&vm->gc, size);
    if (!b) {
        return lira_throw(vm, "out of memory");
    }
    args[0] = lira_value_buffer(b);
    return 1;
}

/* buffer.from(string) -> a buffer holding the string's bytes */
FN(f_from) {
    LiraBuffer *b;
    size_t n;
    if (argc < 1 || args[0].type != LIRA_VAL_STRING) {
        return lira_bad_arg(vm, "buffer.from", 0, "string", argc, args);
    }
    n = args[0].as.string->length;
    b = lira_buffer_new(&vm->gc, n);
    if (!b) {
        return lira_throw(vm, "out of memory");
    }
    if (n) {
        memcpy(b->data, args[0].as.string->data, n);
    }
    b->write = n;
    args[0] = lira_value_buffer(b);
    return 1;
}

static void store_le(unsigned char *at, uint64_t bits, size_t width) {
    size_t i;
    for (i = 0; i < width; i++) {
        at[i] = (unsigned char)(bits >> (8 * i));
    }
}

static uint64_t load_le(const unsigned char *at, size_t width) {
    uint64_t bits = 0;
    size_t i;
    for (i = 0; i < width; i++) {
        bits |= (uint64_t)at[i] << (8 * i);
    }
    return bits;
}

/* write_*(b, value) -> b, so writes chain. */
static int write_int(LiraInterpreter *vm, int argc, LiraValue *args,
                     size_t width, double low, double high, const char *fn) {
    double d;
    unsigned char *at;
    uint64_t bits;
    SELF(fn);
    if (!integer(vm, argc, args, 1, low, high, fn, &d) ||
        !(at = reserve(vm, b, width))) {
        return -1;
    }
    bits = d < 0 ? (uint64_t)(int64_t)d : (uint64_t)d;
    store_le(at, bits, width);
    return 1;
}

static int read_int(LiraInterpreter *vm, int argc, LiraValue *args,
                    size_t width, int is_signed, const char *fn) {
    const unsigned char *at;
    uint64_t bits;
    double d;
    SELF(fn);
    if (!(at = consume(vm, b, width, fn))) {
        return -1;
    }
    bits = load_le(at, width);
    if (is_signed && width < 8 && (bits >> (8 * width - 1))) {
        bits |= ~(uint64_t)0 << (8 * width);
    }
    d = is_signed ? (double)(int64_t)bits : (double)bits;
    args[0] = lira_value_number(d);
    return 1;
}

#define INTEGER(name, width, is_signed, low, high)                        \
    FN(w_##name) {                                                        \
        return write_int(vm, argc, args, width, low, high, "write_" #name); \
    }                                                                     \
    FN(r_##name) {                                                        \
        return read_int(vm, argc, args, width, is_signed, "read_" #name);  \
    }
INTEGER(u8, 1, 0, 0.0, 256.0)
INTEGER(i8, 1, 1, -128.0, 128.0)
INTEGER(u16, 2, 0, 0.0, 65536.0)
INTEGER(i16, 2, 1, -32768.0, 32768.0)
INTEGER(u32, 4, 0, 0.0, 4294967296.0)
INTEGER(i32, 4, 1, -2147483648.0, 2147483648.0)
/* Lira numbers are doubles: beyond 2^53 an i64 loses its low bits. */
INTEGER(i64, 8, 1, -9223372036854775808.0, 9223372036854775808.0)

/* A pointer field of a C structure: 8 bytes. */
FN(w_ptr) {
    unsigned char *at;
    void *p = NULL;
    SELF("write_ptr");
    if (argc > 1 && args[1].type == LIRA_VAL_POINTER) {
        p = args[1].as.pointer;
    } else if (argc > 1 && args[1].type == LIRA_VAL_BUFFER) {
        p = args[1].as.buffer->data;
    } else if (argc < 2 || args[1].type != LIRA_VAL_NIL) {
        return lira_bad_arg(vm, "write_ptr", 1, "pointer", argc, args);
    }
    if (!(at = reserve(vm, b, 8))) {
        return -1;
    }
    store_le(at, (uint64_t)(uintptr_t)p, 8);
    return 1;
}

FN(r_ptr) {
    const unsigned char *at;
    SELF("read_ptr");
    if (!(at = consume(vm, b, 8, "read_ptr"))) {
        return -1;
    }
    args[0] = lira_value_pointer((void *)(uintptr_t)load_le(at, 8));
    return 1;
}

static int write_float(LiraInterpreter *vm, int argc, LiraValue *args,
                       size_t width, const char *fn) {
    unsigned char *at;
    uint64_t bits;
    SELF(fn);
    if (argc < 2 || args[1].type != LIRA_VAL_NUMBER) {
        return lira_bad_arg(vm, fn, 1, "number", argc, args);
    }
    if (width == 4) {
        float f = (float)args[1].as.number;
        uint32_t u;
        memcpy(&u, &f, sizeof u);
        bits = u;
    } else {
        memcpy(&bits, &args[1].as.number, sizeof bits);
    }
    if (!(at = reserve(vm, b, width))) {
        return -1;
    }
    store_le(at, bits, width);
    return 1;
}

static int read_float(LiraInterpreter *vm, int argc, LiraValue *args,
                      size_t width, const char *fn) {
    const unsigned char *at;
    uint64_t bits;
    double d;
    SELF(fn);
    if (!(at = consume(vm, b, width, fn))) {
        return -1;
    }
    bits = load_le(at, width);
    if (width == 4) {
        uint32_t u = (uint32_t)bits;
        float f;
        memcpy(&f, &u, sizeof f);
        d = f;
    } else {
        memcpy(&d, &bits, sizeof d);
    }
    args[0] = lira_value_number(d);
    return 1;
}

FN(w_f32) { return write_float(vm, argc, args, 4, "write_f32"); }
FN(w_f64) { return write_float(vm, argc, args, 8, "write_f64"); }
FN(r_f32) { return read_float(vm, argc, args, 4, "read_f32"); }
FN(r_f64) { return read_float(vm, argc, args, 8, "read_f64"); }

/* write_string(b, s)    -> the bytes of s and a NUL
 * write_string(b, s, n) -> exactly n bytes: s cut or padded with NULs */
FN(w_string) {
    const char *s;
    size_t length, n, copy;
    unsigned char *at;
    SELF("write_string");
    if (argc < 2 || args[1].type != LIRA_VAL_STRING) {
        return lira_bad_arg(vm, "write_string", 1, "string", argc, args);
    }
    s = args[1].as.string->data;
    length = args[1].as.string->length;
    if (argc > 2 && args[2].type != LIRA_VAL_NIL) {
        if (!offset(vm, argc, args, 2, "write_string", &n)) {
            return -1;
        }
        copy = length < n ? length : n;
    } else {
        if (length && memchr(s, 0, length)) {
            return lira_throw(vm, "write_string: the string contains \\0; "
                                  "pass a length");
        }
        n = length + 1u;
        copy = length;
    }
    if (!(at = reserve(vm, b, n))) {
        return -1;
    }
    if (copy) {
        memcpy(at, s, copy);
    }
    if (n > copy) {
        memset(at + copy, 0, n - copy);
    }
    return 1;
}

/* read_string(b)    -> up to the next NUL (consumed) or the end
 * read_string(b, n) -> exactly n bytes */
FN(r_string) {
    size_t n, skip = 0;
    const unsigned char *at;
    SELF("read_string");
    if (argc > 1 && args[1].type != LIRA_VAL_NIL) {
        if (!offset(vm, argc, args, 1, "read_string", &n)) {
            return -1;
        }
    } else {
        const unsigned char *start, *nul;
        if (b->read >= b->length) {
            consume(vm, b, 1, "read_string");
            return -1;
        }
        start = b->data + b->read;
        nul = (const unsigned char *)memchr(start, 0, b->length - b->read);
        n = nul ? (size_t)(nul - start) : b->length - b->read;
        skip = nul != NULL;
    }
    if (!(at = consume(vm, b, n, "read_string"))) {
        return -1;
    }
    b->read += skip;
    return lira_new_string(vm, &args[0], n ? (const char *)at : "", n) ? 1 : -1;
}

/* seek(b, pos) moves both cursors; seek_read/seek_write move one. A write
 * past the end fills the gap with zeros. */
static int seek(LiraInterpreter *vm, int argc, LiraValue *args, int read,
                int write, const char *fn) {
    size_t at;
    SELF(fn);
    if (!offset(vm, argc, args, 1, fn, &at)) {
        return -1;
    }
    if (read) {
        b->read = at;
    }
    if (write) {
        b->write = at;
    }
    return 1;
}

FN(f_seek) { return seek(vm, argc, args, 1, 1, "seek"); }
FN(f_seek_read) { return seek(vm, argc, args, 1, 0, "seek_read"); }
FN(f_seek_write) { return seek(vm, argc, args, 0, 1, "seek_write"); }

/* tell(b) -> read offset, write offset */
FN(f_tell) {
    SELF("tell");
    args[0] = lira_value_number((double)b->read);
    args[1] = lira_value_number((double)b->write);
    return 2;
}

FN(f_len) {
    SELF("len");
    args[0] = lira_value_number((double)b->length);
    return 1;
}

FN(f_to_string) {
    SELF("to_string");
    return lira_new_string(vm, &args[0],
                           b->length ? (const char *)b->data : "", b->length)
               ? 1
               : -1;
}

#define RW(name) {"write_" #name, w_##name}, {"read_" #name, r_##name}

static const LiraNative BUFFER_LIB[] = {
    {"new", f_new},           {"from", f_from},
    RW(u8),                   RW(i8),
    RW(u16),                  RW(i16),
    RW(u32),                  RW(i32),
    RW(i64),                  RW(f32),
    RW(f64),                  RW(string),
    RW(ptr),
    {"seek", f_seek},         {"seek_read", f_seek_read},
    {"seek_write", f_seek_write}, {"tell", f_tell},
    {"len", f_len},           {"to_string", f_to_string},
    {NULL, NULL}};

int lira_open_buffer(LiraInterpreter *vm) {
    /* The same table serves as `b:method()`. */
    vm->buffer_lib = lira_lib_open(vm, "buffer", BUFFER_LIB);
    return vm->buffer_lib != NULL;
}
