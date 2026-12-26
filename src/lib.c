/* Builtin functions. A builtin reads args[0..argc-1], writes its results from
 * args[0] and returns their number (see LiraNativeFn).
 *
 * GC rule: everything below vm->sp is a root. A freshly created object must be
 * stored in such a slot or in a rooted table before the next allocation. */
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "console.h"
#include "lib_internal.h"

#define FN(name) static int name(LiraInterpreter *vm, int argc, LiraValue *args)

int lira_throw(LiraInterpreter *vm, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (vm->error) {
        vsnprintf(vm->error->message, sizeof vm->error->message, fmt, ap);
        vm->error->source[0] = '\0';
        vm->error->line = 0; /* the caller fills in the position */
        vm->error->column = 0;
    }
    va_end(ap);
    return -1;
}

#define OOM() lira_throw(vm, "out of memory")

/* ---- arguments ----------------------------------------------------------- */

static int bad_arg(LiraInterpreter *vm, const char *fn, int i,
                   const char *what, int argc, const LiraValue *args) {
    return lira_throw(vm, "bad argument #%d to '%s' (%s expected, got %s)",
                      i + 1, fn, what,
                      i < argc ? lira_value_type_name(args[i].type)
                               : "no value");
}

#define WANT(i, kind, what, fn)                              \
    do {                                                     \
        if ((i) >= argc || args[i].type != (kind)) {         \
            return bad_arg(vm, fn, i, what, argc, args);     \
        }                                                    \
    } while (0)
#define WANT_NUMBER(i, fn) WANT(i, LIRA_VAL_NUMBER, "number", fn)
#define WANT_STRING(i, fn) WANT(i, LIRA_VAL_STRING, "string", fn)
#define WANT_TABLE(i, fn) WANT(i, LIRA_VAL_TABLE, "table", fn)
#define WANT_ANY(i, fn)                                      \
    do {                                                     \
        if ((i) >= argc) {                                   \
            return bad_arg(vm, fn, i, "value", argc, args);  \
        }                                                    \
    } while (0)
#define WANT_FUNCTION(i, fn)                                 \
    do {                                                     \
        if ((i) >= argc || !lira_is_callable(vm, args[i])) { \
            return bad_arg(vm, fn, i, "function", argc, args); \
        }                                                    \
    } while (0)

static int opt_number(LiraInterpreter *vm, int argc, const LiraValue *args,
                      int i, double fallback, const char *fn, double *out) {
    if (i >= argc || args[i].type == LIRA_VAL_NIL) {
        *out = fallback;
        return 1;
    }
    if (args[i].type != LIRA_VAL_NUMBER) {
        bad_arg(vm, fn, i, "number", argc, args);
        return 0;
    }
    *out = args[i].as.number;
    return 1;
}

/* Converts a number to a bounded integer; huge and NaN values are clamped. */
static long to_long(double d) {
    if (!(d > -1e9)) {
        return -1000000000L;
    }
    return d < 1e9 ? (long)d : 1000000000L;
}

/* ---- stack and object helpers -------------------------------------------- */

static int ret(LiraValue *args, LiraValue value) {
    args[0] = value;
    return 1;
}

static int push(LiraInterpreter *vm, LiraValue value) {
    if (vm->sp + LIRA_STACK_MARGIN >= LIRA_STACK_SIZE) {
        lira_throw(vm, "stack overflow");
        return 0;
    }
    vm->stack[vm->sp++] = value;
    return 1;
}

static int new_string(LiraInterpreter *vm, LiraValue *slot, const char *data,
                      size_t length) {
    LiraString *s = lira_string_new(&vm->gc, data, length);
    if (!s) {
        OOM();
        return 0;
    }
    *slot = lira_value_string(s);
    return 1;
}

static int ret_string(LiraInterpreter *vm, LiraValue *args, const char *data,
                      size_t length) {
    return new_string(vm, &args[0], data, length) ? 1 : -1;
}

/* Pushes a new empty table and returns it (NULL after an error). */
static LiraTable *push_table(LiraInterpreter *vm) {
    LiraTable *t;
    if (!push(vm, lira_value_nil())) {
        return NULL;
    }
    t = lira_table_new(&vm->gc);
    if (!t) {
        OOM();
        return NULL;
    }
    vm->stack[vm->sp - 1u] = lira_value_table(t);
    return t;
}

static int set_index(LiraInterpreter *vm, LiraTable *t, size_t i,
                     LiraValue value) {
    if (!lira_table_set(&vm->gc, t, lira_value_number((double)i), value)) {
        OOM();
        return 0;
    }
    return 1;
}

static LiraValue get_index(const LiraTable *t, size_t i) {
    LiraValue v;
    if (!lira_table_get(t, lira_value_number((double)i), &v)) {
        v = lira_value_nil();
    }
    return v;
}

/* Calls fn(a[0], ..) and stores the first result in *out (not rooted). */
static int call(LiraInterpreter *vm, LiraValue fn, const LiraValue *a, int n,
                LiraValue *out) {
    size_t base = vm->sp;
    int i;
    if (!push(vm, fn)) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (!push(vm, a[i])) {
            return 0;
        }
    }
    if (lira_vm_call(vm, base, n, 1) < 0) {
        return 0;
    }
    *out = vm->stack[base];
    vm->sp = base;
    return 1;
}

/* Replaces *slot by what its __tostring returns, if it has one. */
static int apply_tostring(LiraInterpreter *vm, LiraValue *slot) {
    LiraValue handler = lira_meta_of(vm, *slot, LIRA_MM_TOSTRING);
    LiraValue result;
    if (handler.type == LIRA_VAL_NIL) {
        return 1;
    }
    if (!call(vm, handler, slot, 1, &result)) {
        return 0;
    }
    if (result.type == LIRA_VAL_NUMBER) { /* accepted, as in Lua */
        char scratch[128];
        const char *data;
        size_t length;
        *slot = result;
        return lira_value_format(slot, scratch, sizeof scratch, &data,
                                 &length) &&
               new_string(vm, slot, data, length);
    }
    if (result.type != LIRA_VAL_STRING) {
        lira_throw(vm, "'__tostring' must return a string");
        return 0;
    }
    *slot = result;
    return 1;
}

/* ---- growable byte buffer ------------------------------------------------ */

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    int failed;
} Buffer;

#define BUFFER_LIMIT ((size_t)1 << 28) /* 256 MiB */

static void add(Buffer *b, const char *data, size_t n) {
    if (b->failed || n > BUFFER_LIMIT - b->length) {
        b->failed = 1;
        return;
    }
    if (b->length + n > b->capacity) {
        size_t next = b->capacity ? b->capacity : 64u;
        char *grown;
        while (next < b->length + n) {
            next *= 2u;
        }
        grown = (char *)realloc(b->data, next);
        if (!grown) {
            b->failed = 1;
            return;
        }
        b->data = grown;
        b->capacity = next;
    }
    if (n) {
        memcpy(b->data + b->length, data, n);
    }
    b->length += n;
}

/* Text of a value as print() shows it. `scratch` needs 128 bytes. */
static int text_of(const LiraValue *v, char *scratch, const char **data,
                   size_t *length) {
    return lira_value_format(v, scratch, 128u, data, length);
}

static int add_value(Buffer *b, const LiraValue *v) {
    char scratch[128];
    const char *data;
    size_t length;
    if (!text_of(v, scratch, &data, &length)) {
        return 0;
    }
    add(b, data, length);
    return 1;
}

static int ret_buffer(LiraInterpreter *vm, LiraValue *args, Buffer *b) {
    int n = b->failed
                ? lira_throw(vm, "string is too large")
                : ret_string(vm, args, b->data ? b->data : "", b->length);
    free(b->data);
    return n;
}

/* ---- basics -------------------------------------------------------------- */

static int emit_values(LiraInterpreter *vm, int argc, LiraValue *args,
                       int line) {
    FILE *out = vm->out ? vm->out : stdout;
    int i;
    for (i = 0; i < argc; i++) {
        char scratch[128];
        const char *data;
        size_t length;
        if (!apply_tostring(vm, &args[i])) {
            return -1;
        }
        if (line && i > 0) {
            fputc('\t', out);
        }
        if (!text_of(&args[i], scratch, &data, &length)) {
            return lira_throw(vm, "cannot format value for print");
        }
        if (length) {
            fwrite(data, 1u, length, out);
        }
    }
    if (line) {
        fputc('\n', out);
    }
    return 0;
}

FN(b_print) { return emit_values(vm, argc, args, 1); }
FN(b_write) { return emit_values(vm, argc, args, 0); }

/* input([prompt]) -> line without the newline, or nil at end of input. */
FN(b_input) {
    Buffer b = {0};
    FILE *out = vm->out ? vm->out : stdout;
    int c;
    if (emit_values(vm, argc, args, 0) < 0) {
        return -1;
    }
    fflush(out);
    lira_console_restore();
    {
        static char line[16384];
        long n = lira_console_read_line(line, sizeof line);
        if (n == -2) {
            return ret(args, lira_value_nil());
        }
        if (n >= 0) {
            return ret_string(vm, args, line, (size_t)n);
        }
    }
    while ((c = getchar()) != EOF && c != '\n') {
        char ch = (char)c;
        add(&b, &ch, 1u);
    }
    if (c == EOF && b.length == 0) {
        free(b.data);
        return ret(args, lira_value_nil());
    }
    if (b.length && b.data[b.length - 1u] == '\r') {
        b.length--;
    }
    return ret_buffer(vm, args, &b);
}

FN(b_type) {
    const char *name;
    WANT_ANY(0, "type");
    name = args[0].type == LIRA_VAL_NATIVE
               ? "function"
               : lira_value_type_name(args[0].type);
    return ret_string(vm, args, name, strlen(name));
}

FN(b_tostring) {
    char scratch[128];
    const char *data;
    size_t length;
    WANT_ANY(0, "tostring");
    if (!apply_tostring(vm, &args[0])) {
        return -1;
    }
    if (args[0].type == LIRA_VAL_STRING) {
        return 1;
    }
    if (!text_of(&args[0], scratch, &data, &length)) {
        return lira_throw(vm, "cannot convert value to string");
    }
    return ret_string(vm, args, data, length);
}

static int digit_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return 99;
}

/* tonumber(v [, base]) -> number or nil */
FN(b_tonumber) {
    const char *s;
    const char *end;
    char *stop;
    double base;
    double result;
    WANT_ANY(0, "tonumber");
    if (!opt_number(vm, argc, args, 1, 10.0, "tonumber", &base)) {
        return -1;
    }
    if (args[0].type == LIRA_VAL_NUMBER && argc < 2) {
        return 1;
    }
    if (args[0].type != LIRA_VAL_STRING) {
        return ret(args, lira_value_nil());
    }
    if (!(base >= 2 && base <= 36)) {
        return lira_throw(vm, "bad argument #2 to 'tonumber' (base out of range)");
    }
    s = args[0].as.string->data;
    end = s + args[0].as.string->length;
    while (s < end && isspace((unsigned char)*s)) s++;
    while (end > s && isspace((unsigned char)end[-1])) end--;
    if (s == end) {
        return ret(args, lira_value_nil());
    }
    if (base != 10.0) {
        int negative = *s == '-';
        s += negative;
        if (s == end) {
            return ret(args, lira_value_nil());
        }
        for (result = 0; s < end; s++) {
            int d = digit_value((unsigned char)*s);
            if (d >= (int)base) {
                return ret(args, lira_value_nil());
            }
            result = result * (int)base + d;
        }
        return ret(args, lira_value_number(negative ? -result : result));
    } else {
        /* The copy is NUL-terminated for strtod. "inf"/"nan" are not numbers. */
        char copy[128];
        size_t n = (size_t)(end - s);
        size_t i;
        if (n >= sizeof copy) {
            return ret(args, lira_value_nil());
        }
        memcpy(copy, s, n);
        copy[n] = '\0';
        for (i = 0; i < n; i++) {
            if (copy[i] == 'n' || copy[i] == 'N') {
                return ret(args, lira_value_nil());
            }
        }
        result = strtod(copy, &stop);
        return ret(args, stop == copy + n ? lira_value_number(result)
                                          : lira_value_nil());
    }
}

static int raise_value(LiraInterpreter *vm, LiraValue value) {
    vm->err_value = value;
    vm->has_err_value = 1;
    if (value.type == LIRA_VAL_STRING) {
        return lira_throw(vm, "%.*s",
                          (int)(value.as.string->length < 200
                                    ? value.as.string->length
                                    : 200),
                          value.as.string->data);
    }
    if (value.type == LIRA_VAL_NUMBER) {
        return lira_throw(vm, "%.14g", value.as.number);
    }
    return lira_throw(vm, "(error object is a %s value)",
                      lira_value_type_name(value.type));
}

FN(b_error) {
    return raise_value(vm, argc > 0 ? args[0] : lira_value_nil());
}

FN(b_assert) {
    WANT_ANY(0, "assert");
    if (lira_value_is_truthy(args[0])) {
        return argc;
    }
    if (argc > 1) {
        return raise_value(vm, args[1]);
    }
    return lira_throw(vm, "assertion failed!");
}

/* pcall(f, ...) -> true, results... | false, error */
FN(b_pcall) {
    size_t func = (size_t)(args - vm->stack);
    int frames = vm->nframes;
    int n;
    Buffer b = {0};
    char where[224];
    WANT_ANY(0, "pcall");
    vm->has_err_value = 0;
    n = lira_vm_call(vm, func, argc - 1, -1);
    if (n >= 0) {
        if (func + (size_t)n + LIRA_STACK_MARGIN >= LIRA_STACK_SIZE) {
            return lira_throw(vm, "stack overflow");
        }
        memmove(args + 1, args, (size_t)n * sizeof(LiraValue));
        args[0] = lira_value_bool(1);
        return n + 1;
    }
    vm->nframes = frames;
    lira_vm_close_upvalues(vm, func);
    args[0] = lira_value_bool(0);
    vm->sp = func + 1u;
    if (vm->has_err_value && vm->err_value.type != LIRA_VAL_STRING) {
        args[1] = vm->err_value;
    } else {
        snprintf(where, sizeof where, "%s%s%d:%d: ", vm->error->source,
                 vm->error->source[0] ? ":" : "", vm->error->line,
                 vm->error->column);
        if (vm->error->line > 0) {
            add(&b, where, strlen(where));
        }
        if (vm->has_err_value) {
            add(&b, vm->err_value.as.string->data,
                vm->err_value.as.string->length);
        } else {
            add(&b, vm->error->message, strlen(vm->error->message));
        }
        if (b.failed || !new_string(vm, &args[1], b.data, b.length)) {
            free(b.data);
            return OOM();
        }
        free(b.data);
    }
    vm->has_err_value = 0;
    vm->err_value = lira_value_nil();
    lira_error_clear(vm->error);
    return 2;
}

FN(b_select) {
    int n;
    WANT_ANY(0, "select");
    if (args[0].type == LIRA_VAL_STRING && args[0].as.string->length == 1 &&
        args[0].as.string->data[0] == '#') {
        return ret(args, lira_value_number(argc - 1));
    }
    WANT_NUMBER(0, "select");
    n = (int)to_long(args[0].as.number);
    if (n < 0) {
        n = argc + n;
    } else if (n > argc) {
        n = argc;
    }
    if (n < 1) {
        return lira_throw(vm, "bad argument #1 to 'select' (index out of range)");
    }
    memmove(args, args + n, (size_t)(argc - n) * sizeof(LiraValue));
    return argc - n;
}

FN(b_next) {
    size_t cursor;
    LiraValue key;
    LiraValue value;
    WANT_TABLE(0, "next");
    if (!lira_table_cursor(args[0].as.table,
                           argc > 1 ? args[1] : lira_value_nil(), &cursor)) {
        return lira_throw(vm, "invalid key to 'next'");
    }
    if (!lira_table_iterate(args[0].as.table, &cursor, &key, &value)) {
        return ret(args, lira_value_nil());
    }
    args[0] = key;
    args[1] = value;
    return 2;
}

/* setmetatable(t, mt | nil) -> t */
FN(b_setmetatable) {
    WANT_TABLE(0, "setmetatable");
    if (argc < 2 || (args[1].type != LIRA_VAL_NIL &&
                     args[1].type != LIRA_VAL_TABLE)) {
        return bad_arg(vm, "setmetatable", 1, "nil or table", argc, args);
    }
    if (vm->mode != LIRA_EXEC_VM) {
        return lira_throw(vm, "setmetatable is not supported with --tree");
    }
    if (lira_meta_of(vm, args[0], LIRA_MM_METATABLE).type != LIRA_VAL_NIL) {
        return lira_throw(vm, "cannot change a protected metatable");
    }
    args[0].as.table->meta =
        args[1].type == LIRA_VAL_TABLE ? args[1].as.table : NULL;
    return 1;
}

/* getmetatable(v) -> the metatable, its __metatable field, or nil */
FN(b_getmetatable) {
    LiraValue shown;
    WANT_ANY(0, "getmetatable");
    if (args[0].type != LIRA_VAL_TABLE || !args[0].as.table->meta) {
        return ret(args, lira_value_nil());
    }
    shown = lira_meta_of(vm, args[0], LIRA_MM_METATABLE);
    return ret(args, shown.type != LIRA_VAL_NIL
                         ? shown
                         : lira_value_table(args[0].as.table->meta));
}

FN(b_rawget) {
    LiraValue value;
    WANT_TABLE(0, "rawget");
    WANT_ANY(1, "rawget");
    if (!lira_table_get(args[0].as.table, args[1], &value)) {
        value = lira_value_nil();
    }
    return ret(args, value);
}

FN(b_rawset) {
    WANT_TABLE(0, "rawset");
    WANT_ANY(1, "rawset");
    WANT_ANY(2, "rawset");
    if (args[1].type == LIRA_VAL_NIL) {
        return lira_throw(vm, "table index is nil");
    }
    if (args[1].type == LIRA_VAL_NUMBER &&
        args[1].as.number != args[1].as.number) {
        return lira_throw(vm, "table index is NaN");
    }
    if (!lira_table_set(&vm->gc, args[0].as.table, args[1], args[2])) {
        return OOM();
    }
    return 1;
}

FN(b_rawequal) {
    WANT_ANY(0, "rawequal");
    WANT_ANY(1, "rawequal");
    return ret(args, lira_value_bool(lira_value_equal(args[0], args[1])));
}

FN(b_rawlen) {
    if (argc > 0 && args[0].type == LIRA_VAL_TABLE) {
        return ret(args, lira_value_number(
                             (double)args[0].as.table->array_len));
    }
    if (argc > 0 && args[0].type == LIRA_VAL_STRING) {
        return ret(args, lira_value_number(
                             (double)args[0].as.string->length));
    }
    return bad_arg(vm, "rawlen", 0, "table or string", argc, args);
}

/* pairs() walks a snapshot of the keys, so the loop body may change the table.
 * State table: [0] = position, [1] = the table, [2..] = keys. */
FN(pairs_step) {
    LiraTable *state;
    LiraTable *table;
    size_t at;
    WANT_TABLE(0, "pairs iterator");
    state = args[0].as.table;
    table = get_index(state, 1u).as.table;
    for (at = (size_t)get_index(state, 0u).as.number;; at++) {
        LiraValue key = get_index(state, at);
        LiraValue value;
        if (key.type == LIRA_VAL_NIL) {
            return ret(args, lira_value_nil());
        }
        if (lira_table_get(table, key, &value)) {
            if (!set_index(vm, state, 0u,
                           lira_value_number((double)(at + 1u)))) {
                return -1;
            }
            args[0] = key;
            args[1] = value;
            return 2;
        }
    }
}

static const LiraNative PAIRS_STEP = {"pairs iterator", pairs_step};

int lira_lib_pairs(LiraInterpreter *vm, LiraValue *slot) {
    size_t mark = vm->sp;
    size_t cursor = 0;
    size_t n = 1;
    LiraValue key;
    LiraValue value;
    LiraTable *state;
    LiraValue handler = lira_meta_of(vm, slot[0], LIRA_MM_PAIRS);
    if (handler.type != LIRA_VAL_NIL) { /* __pairs(t) gives all three */
        if (!push(vm, handler) || !push(vm, slot[0]) ||
            lira_vm_call(vm, mark, 1, 3) < 0) {
            return 0;
        }
        memmove(slot, vm->stack + mark, 3u * sizeof(LiraValue));
        vm->sp = mark;
        return 1;
    }
    state = push_table(vm);
    if (!state || !set_index(vm, state, 1u, slot[0]) ||
        !set_index(vm, state, 0u, lira_value_number(2))) {
        return 0;
    }
    while (lira_table_iterate(slot[0].as.table, &cursor, &key, &value)) {
        if (!set_index(vm, state, ++n, key)) {
            return 0;
        }
    }
    slot[0] = lira_value_native(&PAIRS_STEP);
    slot[1] = lira_value_table(state);
    slot[2] = lira_value_nil();
    vm->sp = mark;
    return 1;
}

FN(b_pairs) {
    WANT_TABLE(0, "pairs");
    /* The call arguments leave room: two more slots are within the margin. */
    args[1] = lira_value_nil();
    args[2] = lira_value_nil();
    vm->sp = (size_t)(args - vm->stack) + 3u;
    return lira_lib_pairs(vm, args) ? 3 : -1;
}

FN(ipairs_step) {
    double i;
    LiraValue value;
    WANT_TABLE(0, "ipairs iterator");
    WANT_NUMBER(1, "ipairs iterator");
    i = args[1].as.number + 1.0;
    if (args[0].as.table->meta) { /* ipairs respects __index */
        LiraLoc nowhere = {0, 0};
        LiraValue key = lira_value_number(i);
        if (!lira_table_get(args[0].as.table, key, &value)) {
            value = lira_value_nil();
        }
        if (value.type == LIRA_VAL_NIL &&
            !lira_meta_lookup(vm, args[0].as.table, key, &value) &&
            !lira_meta_index(vm, args[0], key, nowhere, &value)) {
            return -1;
        }
        if (value.type == LIRA_VAL_NIL) {
            return ret(args, value);
        }
        args[0] = lira_value_number(i);
        args[1] = value;
        return 2;
    }
    if (!lira_table_get(args[0].as.table, lira_value_number(i), &value)) {
        return ret(args, lira_value_nil());
    }
    args[0] = lira_value_number(i);
    args[1] = value;
    return 2;
}

static const LiraNative IPAIRS_STEP = {"ipairs iterator", ipairs_step};

FN(b_ipairs) {
    WANT_TABLE(0, "ipairs");
    args[1] = args[0];
    args[0] = lira_value_native(&IPAIRS_STEP);
    args[2] = lira_value_number(0);
    return 3;
}

/* ---- math ---------------------------------------------------------------- */

#define MATH1(cname, lname, expression)                \
    FN(cname) {                                        \
        double x;                                      \
        WANT_NUMBER(0, "math." lname);                 \
        x = args[0].as.number;                         \
        return ret(args, lira_value_number(expression)); \
    }
MATH1(m_floor, "floor", floor(x))
MATH1(m_ceil, "ceil", ceil(x))
MATH1(m_abs, "abs", fabs(x))
MATH1(m_sqrt, "sqrt", sqrt(x))
MATH1(m_sin, "sin", sin(x))
MATH1(m_cos, "cos", cos(x))
MATH1(m_tan, "tan", tan(x))
MATH1(m_asin, "asin", asin(x))
MATH1(m_acos, "acos", acos(x))
MATH1(m_exp, "exp", exp(x))
MATH1(m_sign, "sign", x > 0 ? 1.0 : x < 0 ? -1.0 : 0.0)

FN(m_atan) {
    double x;
    WANT_NUMBER(0, "math.atan");
    if (!opt_number(vm, argc, args, 1, 1.0, "math.atan", &x)) return -1;
    return ret(args, lira_value_number(atan2(args[0].as.number, x)));
}

FN(m_log) {
    double base;
    double x;
    WANT_NUMBER(0, "math.log");
    x = args[0].as.number;
    if (argc < 2) {
        return ret(args, lira_value_number(log(x)));
    }
    if (!opt_number(vm, argc, args, 1, 0.0, "math.log", &base)) return -1;
    return ret(args, lira_value_number(log(x) / log(base)));
}

FN(m_pow) {
    WANT_NUMBER(0, "math.pow");
    WANT_NUMBER(1, "math.pow");
    return ret(args, lira_value_number(pow(args[0].as.number,
                                           args[1].as.number)));
}

FN(m_fmod) {
    WANT_NUMBER(0, "math.fmod");
    WANT_NUMBER(1, "math.fmod");
    return ret(args, lira_value_number(fmod(args[0].as.number,
                                            args[1].as.number)));
}

/* math.round(x [, digits]) */
FN(m_round) {
    double digits;
    double scale;
    double x;
    WANT_NUMBER(0, "math.round");
    if (!opt_number(vm, argc, args, 1, 0.0, "math.round", &digits)) return -1;
    scale = pow(10.0, floor(digits));
    x = args[0].as.number * scale;
    x = x < 0 ? -floor(-x + 0.5) : floor(x + 0.5);
    return ret(args, lira_value_number(x / scale));
}

FN(m_clamp) {
    double x;
    WANT_NUMBER(0, "math.clamp");
    WANT_NUMBER(1, "math.clamp");
    WANT_NUMBER(2, "math.clamp");
    x = args[0].as.number;
    if (x < args[1].as.number) x = args[1].as.number;
    if (x > args[2].as.number) x = args[2].as.number;
    return ret(args, lira_value_number(x));
}

static int extreme(LiraInterpreter *vm, int argc, LiraValue *args, int max,
                   const char *fn) {
    double best;
    int i;
    WANT_NUMBER(0, fn);
    best = args[0].as.number;
    for (i = 1; i < argc; i++) {
        WANT_NUMBER(i, fn);
        if (max ? args[i].as.number > best : args[i].as.number < best) {
            best = args[i].as.number;
        }
    }
    return ret(args, lira_value_number(best));
}
FN(m_min) { return extreme(vm, argc, args, 0, "math.min"); }
FN(m_max) { return extreme(vm, argc, args, 1, "math.max"); }

/* xorshift64*: the same quality on every platform (unlike rand()). */
static double random_unit(LiraInterpreter *vm) {
    uint64_t x = vm->random_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    vm->random_state = x;
    return (double)((x * UINT64_C(2685821657736338717)) >> 11) *
           (1.0 / 9007199254740992.0);
}

/* random() in [0,1); random(n) in 1..n; random(m, n) in m..n */
FN(m_random) {
    double low = 1;
    double high;
    if (argc == 0) {
        return ret(args, lira_value_number(random_unit(vm)));
    }
    WANT_NUMBER(0, "math.random");
    high = args[0].as.number;
    if (argc > 1) {
        WANT_NUMBER(1, "math.random");
        low = high;
        high = args[1].as.number;
    }
    low = ceil(low);
    high = floor(high);
    if (!(low <= high)) {
        return lira_throw(vm, "bad argument to 'math.random' (empty interval)");
    }
    return ret(args, lira_value_number(
                         low + floor(random_unit(vm) * (high - low + 1.0))));
}

FN(m_randomseed) {
    WANT_NUMBER(0, "math.randomseed");
    vm->random_state =
        (uint64_t)to_long(args[0].as.number) * 2654435761u + 1u;
    return 0;
}

/* ---- strings ------------------------------------------------------------- */

#define SDATA(i) (args[i].as.string->data)
#define SLEN(i) (args[i].as.string->length)

/* Lua-style position: negative counts from the end. */
static long position(double d, size_t length) {
    long p = to_long(d);
    return p < 0 ? (long)length + p + 1 : p;
}

FN(s_len) {
    WANT_STRING(0, "string.len");
    return ret(args, lira_value_number((double)SLEN(0)));
}

FN(s_sub) {
    double a;
    double b;
    long i;
    long j;
    WANT_STRING(0, "string.sub");
    if (!opt_number(vm, argc, args, 1, 1, "string.sub", &a) ||
        !opt_number(vm, argc, args, 2, -1, "string.sub", &b)) {
        return -1;
    }
    i = position(a, SLEN(0));
    j = position(b, SLEN(0));
    if (i < 1) i = 1;
    if (j > (long)SLEN(0)) j = (long)SLEN(0);
    return ret_string(vm, args, i <= j ? SDATA(0) + i - 1 : "",
                      i <= j ? (size_t)(j - i + 1) : 0u);
}

static int map_chars(LiraInterpreter *vm, int argc, LiraValue *args,
                     int (*f)(int), const char *fn) {
    Buffer b = {0};
    size_t i;
    WANT_STRING(0, fn);
    for (i = 0; i < SLEN(0); i++) {
        char c = (char)f((unsigned char)SDATA(0)[i]);
        add(&b, &c, 1u);
    }
    return ret_buffer(vm, args, &b);
}
FN(s_upper) { return map_chars(vm, argc, args, toupper, "string.upper"); }
FN(s_lower) { return map_chars(vm, argc, args, tolower, "string.lower"); }

FN(s_rep) {
    Buffer b = {0};
    long n;
    long i;
    WANT_STRING(0, "string.rep");
    WANT_NUMBER(1, "string.rep");
    n = to_long(args[1].as.number);
    if (n > 0 && SLEN(0) && (size_t)n > BUFFER_LIMIT / SLEN(0)) {
        return lira_throw(vm, "string is too large");
    }
    for (i = 0; i < n && SLEN(0); i++) {
        add(&b, SDATA(0), SLEN(0));
    }
    return ret_buffer(vm, args, &b);
}

FN(s_reverse) {
    Buffer b = {0};
    size_t i;
    WANT_STRING(0, "string.reverse");
    for (i = SLEN(0); i > 0; i--) {
        add(&b, SDATA(0) + i - 1, 1u);
    }
    return ret_buffer(vm, args, &b);
}

FN(s_byte) {
    double a;
    long i;
    WANT_STRING(0, "string.byte");
    if (!opt_number(vm, argc, args, 1, 1, "string.byte", &a)) return -1;
    i = position(a, SLEN(0));
    return ret(args, i >= 1 && i <= (long)SLEN(0)
                         ? lira_value_number((unsigned char)SDATA(0)[i - 1])
                         : lira_value_nil());
}

FN(s_char) {
    Buffer b = {0};
    int i;
    for (i = 0; i < argc; i++) {
        char c;
        if (args[i].type != LIRA_VAL_NUMBER || args[i].as.number < 0 ||
            args[i].as.number > 255) {
            free(b.data);
            return lira_throw(vm,
                              "bad argument #%d to 'string.char' (0..255)",
                              i + 1);
        }
        c = (char)(unsigned char)args[i].as.number;
        add(&b, &c, 1u);
    }
    return ret_buffer(vm, args, &b);
}

/* First occurrence of needle at or after `from`, or -1. */
static long find_plain(const char *s, size_t n, const char *needle, size_t m,
                       size_t from) {
    size_t i;
    for (i = from; m <= n && i <= n - m; i++) {
        if (memcmp(s + i, needle, m) == 0) {
            return (long)i;
        }
    }
    return -1;
}

/* find(s, text [, init]) -> start, end. Plain text, no patterns. */
FN(s_find) {
    double a;
    long init;
    long at;
    WANT_STRING(0, "string.find");
    WANT_STRING(1, "string.find");
    if (!opt_number(vm, argc, args, 2, 1, "string.find", &a)) return -1;
    init = position(a, SLEN(0));
    if (init < 1) init = 1;
    at = init - 1 <= (long)SLEN(0)
             ? find_plain(SDATA(0), SLEN(0), SDATA(1), SLEN(1),
                          (size_t)(init - 1))
             : -1;
    if (at < 0) {
        return ret(args, lira_value_nil());
    }
    args[1] = lira_value_number((double)at + (double)SLEN(1));
    args[0] = lira_value_number((double)at + 1);
    return 2;
}

FN(s_contains) {
    WANT_STRING(0, "string.contains");
    WANT_STRING(1, "string.contains");
    return ret(args, lira_value_bool(find_plain(SDATA(0), SLEN(0), SDATA(1),
                                                SLEN(1), 0) >= 0));
}

FN(s_starts_with) {
    WANT_STRING(0, "string.starts_with");
    WANT_STRING(1, "string.starts_with");
    return ret(args, lira_value_bool(SLEN(1) <= SLEN(0) &&
                                     !memcmp(SDATA(0), SDATA(1), SLEN(1))));
}

FN(s_ends_with) {
    WANT_STRING(0, "string.ends_with");
    WANT_STRING(1, "string.ends_with");
    return ret(args, lira_value_bool(
                         SLEN(1) <= SLEN(0) &&
                         !memcmp(SDATA(0) + SLEN(0) - SLEN(1), SDATA(1),
                                 SLEN(1))));
}

FN(s_trim) {
    size_t i = 0;
    size_t j;
    WANT_STRING(0, "string.trim");
    j = SLEN(0);
    while (i < j && isspace((unsigned char)SDATA(0)[i])) i++;
    while (j > i && isspace((unsigned char)SDATA(0)[j - 1])) j--;
    return ret_string(vm, args, SDATA(0) + i, j - i);
}

/* replace(s, old, new) -> result, number of replacements (plain text) */
FN(s_replace) {
    Buffer b = {0};
    size_t from = 0;
    double count = 0;
    long at;
    WANT_STRING(0, "string.replace");
    WANT_STRING(1, "string.replace");
    WANT_STRING(2, "string.replace");
    if (SLEN(1) == 0) {
        args[1] = lira_value_number(0);
        return 2;
    }
    while ((at = find_plain(SDATA(0), SLEN(0), SDATA(1), SLEN(1), from)) >= 0) {
        add(&b, SDATA(0) + from, (size_t)at - from);
        add(&b, SDATA(2), SLEN(2));
        from = (size_t)at + SLEN(1);
        count++;
    }
    add(&b, SDATA(0) + from, SLEN(0) - from);
    if (ret_buffer(vm, args, &b) < 0) return -1;
    args[1] = lira_value_number(count);
    return 2;
}

/* split(s [, separator]): without a separator, splits on whitespace. */
FN(s_split) {
    LiraTable *out;
    size_t i = 0;
    size_t n = 0;
    int spaces = argc < 2 || args[1].type == LIRA_VAL_NIL;
    WANT_STRING(0, "string.split");
    if (!spaces) WANT_STRING(1, "string.split");
    out = push_table(vm);
    if (!out || !push(vm, lira_value_nil())) return -1;
#define PIECE(start, length)                                              \
    do {                                                                  \
        if (!new_string(vm, &vm->stack[vm->sp - 1u], SDATA(0) + (start),  \
                        (length)) ||                                      \
            !set_index(vm, out, ++n, vm->stack[vm->sp - 1u])) return -1;  \
    } while (0)
    if (spaces) {
        while (i < SLEN(0)) {
            size_t start;
            while (i < SLEN(0) && isspace((unsigned char)SDATA(0)[i])) i++;
            start = i;
            while (i < SLEN(0) && !isspace((unsigned char)SDATA(0)[i])) i++;
            if (i > start) PIECE(start, i - start);
        }
    } else if (SLEN(1) == 0) {
        for (i = 0; i < SLEN(0); i++) PIECE(i, 1u);
    } else {
        long at;
        while ((at = find_plain(SDATA(0), SLEN(0), SDATA(1), SLEN(1), i)) >= 0) {
            PIECE(i, (size_t)at - i);
            i = (size_t)at + SLEN(1);
        }
        PIECE(i, SLEN(0) - i);
    }
#undef PIECE
    return ret(args, lira_value_table(out));
}

/* format(fmt, ...): %d %i %c %x %X %o %f %F %e %E %g %G %s %% */
FN(s_format) {
    Buffer b = {0};
    const char *f;
    const char *end;
    int next = 1;
    WANT_STRING(0, "string.format");
    f = SDATA(0);
    end = f + SLEN(0);
    while (f < end) {
        char spec[32];
        char out[512];
        size_t n = 1;
        int digits = 0;
        char kind;
        if (*f != '%') {
            add(&b, f++, 1u);
            continue;
        }
        f++;
        spec[0] = '%';
        /* flags, width and precision; numbers are limited to two digits */
        while (f < end && n < 16 && *f && strchr("-+ #0123456789.", *f)) {
            digits = isdigit((unsigned char)*f) ? digits + 1 : 0;
            if (digits > 2 && spec[n - 1] != '0') goto invalid;
            spec[n++] = *f++;
        }
        if (f >= end) goto invalid;
        kind = *f++;
        if (kind == '%') {
            add(&b, "%", 1u);
            continue;
        }
        if (next >= argc) {
            free(b.data);
            return lira_throw(vm, "not enough arguments to 'string.format'");
        }
        if (kind == 's') {
            spec[n] = '\0';
            if (!apply_tostring(vm, &args[next])) {
                free(b.data);
                return -1;
            }
            if (n == 1) {
                if (!add_value(&b, &args[next++])) goto invalid;
            } else {
                char scratch[128];
                const char *data;
                size_t length;
                if (!text_of(&args[next++], scratch, &data, &length) ||
                    length >= sizeof out) goto invalid;
                {
                    char copy[512];
                    memcpy(copy, data, length);
                    copy[length] = '\0';
                    spec[n] = 's';
                    spec[n + 1] = '\0';
                    snprintf(out, sizeof out, spec, copy);
                    add(&b, out, strlen(out));
                }
            }
            continue;
        }
        if (args[next].type != LIRA_VAL_NUMBER) {
            free(b.data);
            return bad_arg(vm, "string.format", next, "number", argc, args);
        }
        {
            double value = args[next++].as.number;
            int length;
            if (strchr("diouxXc", kind) && kind) {
                if (value != floor(value) || !(value >= -9.2e18) ||
                    !(value <= 9.2e18)) {
                    free(b.data);
                    return lira_throw(vm,
                        "bad argument #%d to 'string.format' "
                        "(number has no integer representation)", next);
                }
                if (kind == 'c') {
                    spec[n] = 'c';
                    spec[n + 1] = '\0';
                    length = snprintf(out, sizeof out, spec, (int)value);
                } else {
                    spec[n] = 'l';
                    spec[n + 1] = 'l';
                    spec[n + 2] = kind;
                    spec[n + 3] = '\0';
                    length = snprintf(out, sizeof out, spec, (long long)value);
                }
            } else if (kind && strchr("eEfFgG", kind)) {
                spec[n] = kind;
                spec[n + 1] = '\0';
                length = snprintf(out, sizeof out, spec, value);
            } else {
                goto invalid;
            }
            if (length < 0) goto invalid;
            add(&b, out, (size_t)length < sizeof out ? (size_t)length
                                                     : sizeof out - 1);
        }
    }
    return ret_buffer(vm, args, &b);
invalid:
    free(b.data);
    return lira_throw(vm, "invalid format to 'string.format'");
}

/* ---- tables -------------------------------------------------------------- */

/* insert(t, v) or insert(t, pos, v) */
FN(t_insert) {
    LiraTable *t;
    size_t n;
    size_t at;
    WANT_TABLE(0, "table.insert");
    t = args[0].as.table;
    n = t->array_len;
    if (argc == 2) {
        return set_index(vm, t, n + 1u, args[1]) ? 0 : -1;
    }
    if (argc != 3) {
        return lira_throw(vm, "wrong number of arguments to 'table.insert'");
    }
    WANT_NUMBER(1, "table.insert");
    if (!(args[1].as.number >= 1 && args[1].as.number <= (double)n + 1)) {
        return lira_throw(vm, "bad argument #2 to 'table.insert' "
                              "(position out of bounds)");
    }
    at = (size_t)args[1].as.number;
    if (args[2].type == LIRA_VAL_NIL) {
        return lira_throw(vm, "cannot insert nil in the middle of a list");
    }
    if (!set_index(vm, t, n + 1u, args[2])) return -1;
    memmove(t->array + at, t->array + at - 1u,
            (n + 1u - at) * sizeof(LiraValue));
    t->array[at - 1u] = args[2];
    return 0;
}

/* remove(t [, pos]) -> removed value */
FN(t_remove) {
    LiraTable *t;
    size_t n;
    size_t at;
    double pos;
    LiraValue removed;
    WANT_TABLE(0, "table.remove");
    t = args[0].as.table;
    n = t->array_len;
    if (!opt_number(vm, argc, args, 1, (double)n, "table.remove", &pos)) {
        return -1;
    }
    if (n == 0) {
        return ret(args, lira_value_nil());
    }
    if (!(pos >= 1 && pos <= (double)n)) {
        return lira_throw(vm, "bad argument #2 to 'table.remove' "
                              "(position out of bounds)");
    }
    at = (size_t)pos;
    removed = t->array[at - 1u];
    memmove(t->array + at - 1u, t->array + at, (n - at) * sizeof(LiraValue));
    t->array[n - 1u] = removed; /* stays rooted while we clear the slot */
    if (!set_index(vm, t, n, lira_value_nil())) return -1;
    return ret(args, removed);
}

FN(t_concat) {
    Buffer b = {0};
    double i;
    double j;
    LiraTable *t;
    WANT_TABLE(0, "table.concat");
    t = args[0].as.table;
    if (argc > 1 && args[1].type != LIRA_VAL_NIL) {
        WANT_STRING(1, "table.concat");
    }
    if (!opt_number(vm, argc, args, 2, 1, "table.concat", &i) ||
        !opt_number(vm, argc, args, 3, (double)t->array_len, "table.concat",
                    &j)) {
        return -1;
    }
    for (i = floor(i); i <= j && !b.failed; i++) {
        LiraValue v = get_index(t, (size_t)to_long(i));
        if (v.type != LIRA_VAL_STRING && v.type != LIRA_VAL_NUMBER) {
            free(b.data);
            return lira_throw(vm, "invalid value (%s) at index %ld in "
                                  "'table.concat'",
                              lira_value_type_name(v.type), to_long(i));
        }
        add_value(&b, &v);
        if (i + 1 <= j && argc > 1 && args[1].type == LIRA_VAL_STRING) {
            add(&b, SDATA(1), SLEN(1));
        }
    }
    return ret_buffer(vm, args, &b);
}

FN(t_unpack) {
    double i;
    double j;
    long from;
    long to;
    long n;
    long k;
    const LiraTable *t;
    WANT_TABLE(0, "unpack");
    t = args[0].as.table;
    if (!opt_number(vm, argc, args, 1, 1, "unpack", &i) ||
        !opt_number(vm, argc, args, 2, (double)t->array_len, "unpack", &j)) {
        return -1;
    }
    from = to_long(i);
    to = to_long(j);
    n = to - from + 1;
    if (n <= 0) return 0;
    if ((size_t)(args - vm->stack) + (size_t)n + LIRA_STACK_MARGIN >=
        LIRA_STACK_SIZE) {
        return lira_throw(vm, "too many results to unpack");
    }
    /* The table stays rooted: args[0] is overwritten last, without any
     * allocation in between. */
    for (k = n - 1; k >= 0; k--) {
        args[k] = get_index(t, (size_t)(from + k));
    }
    return (int)n;
}

FN(t_pack) {
    LiraTable *t = push_table(vm);
    int i;
    if (!t) return -1;
    for (i = 0; i < argc; i++) {
        if (!set_index(vm, t, (size_t)i + 1u, args[i])) return -1;
    }
    if (!lira_table_set_str(&vm->gc, t, "n", 1, lira_value_number(argc))) {
        return OOM();
    }
    return ret(args, lira_value_table(t));
}

/* 1 when a sorts before b, 0 when not, -1 on error. */
static int before(LiraInterpreter *vm, LiraValue less, LiraValue a,
                  LiraValue b) {
    if (less.type != LIRA_VAL_NIL) {
        LiraValue pair[2];
        LiraValue result;
        pair[0] = a;
        pair[1] = b;
        if (!call(vm, less, pair, 2, &result)) return -1;
        return lira_value_is_truthy(result);
    }
    if (a.type == LIRA_VAL_NUMBER && b.type == LIRA_VAL_NUMBER) {
        return a.as.number < b.as.number;
    }
    if (a.type == LIRA_VAL_STRING && b.type == LIRA_VAL_STRING) {
        LiraValue result;
        LiraLoc nowhere = {0, 0};
        if (!lira_op_compare(vm, LIRA_BINOP_LT, a, b, nowhere, &result)) {
            return -1;
        }
        return result.as.boolean;
    }
    return lira_throw(vm, "attempt to compare %s with %s",
                      lira_value_type_name(a.type),
                      lira_value_type_name(b.type));
}

/* sort(t [, less]): a stable merge sort over two private tables. */
FN(t_sort) {
    LiraTable *t;
    LiraTable *from;
    LiraTable *to;
    LiraValue less;
    size_t n;
    size_t i;
    size_t width;
    WANT_TABLE(0, "table.sort");
    less = argc > 1 ? args[1] : lira_value_nil();
    if (less.type != LIRA_VAL_NIL) WANT_FUNCTION(1, "table.sort");
    t = args[0].as.table;
    n = t->array_len;
    from = push_table(vm);
    to = from ? push_table(vm) : NULL;
    if (!to) return -1;
    for (i = 0; i < n; i++) {
        if (t->array[i].type == LIRA_VAL_NIL) {
            return lira_throw(vm, "cannot sort a list with holes");
        }
        if (!set_index(vm, from, i + 1u, t->array[i]) ||
            !set_index(vm, to, i + 1u, t->array[i])) {
            return -1;
        }
    }
    for (width = 1; width < n; width *= 2) {
        LiraTable *swap;
        size_t lo;
        for (lo = 0; lo < n; lo += 2 * width) {
            size_t mid = lo + width < n ? lo + width : n;
            size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
            size_t a = lo;
            size_t b = mid;
            size_t out = lo;
            while (out < hi) {
                int take_b = a >= mid;
                if (a < mid && b < hi) {
                    take_b = before(vm, less, from->array[b], from->array[a]);
                    if (take_b < 0) return -1;
                }
                to->array[out++] = take_b ? from->array[b++]
                                          : from->array[a++];
            }
        }
        swap = from;
        from = to;
        to = swap;
    }
    if (t->array_len != n) {
        return lira_throw(vm, "list changed while being sorted");
    }
    if (n) memcpy(t->array, from->array, n * sizeof(LiraValue));
    return 0;
}

FN(t_keys) {
    LiraTable *out;
    size_t cursor = 0;
    size_t n = 0;
    LiraValue key;
    LiraValue value;
    WANT_TABLE(0, "table.keys");
    if (!(out = push_table(vm))) return -1;
    while (lira_table_iterate(args[0].as.table, &cursor, &key, &value)) {
        if (!set_index(vm, out, ++n, key)) return -1;
    }
    return ret(args, lira_value_table(out));
}

FN(t_values) {
    LiraTable *out;
    size_t cursor = 0;
    size_t n = 0;
    LiraValue key;
    LiraValue value;
    WANT_TABLE(0, "table.values");
    if (!(out = push_table(vm))) return -1;
    while (lira_table_iterate(args[0].as.table, &cursor, &key, &value)) {
        if (!set_index(vm, out, ++n, value)) return -1;
    }
    return ret(args, lira_value_table(out));
}

FN(t_count) {
    size_t cursor = 0;
    double n = 0;
    LiraValue key;
    LiraValue value;
    WANT_TABLE(0, "table.count");
    while (lira_table_iterate(args[0].as.table, &cursor, &key, &value)) n++;
    return ret(args, lira_value_number(n));
}

/* index_of(list, v) -> position or nil */
FN(t_index_of) {
    size_t i;
    WANT_TABLE(0, "table.index_of");
    WANT_ANY(1, "table.index_of");
    for (i = 1; i <= args[0].as.table->array_len; i++) {
        if (lira_value_equal(get_index(args[0].as.table, i), args[1])) {
            return ret(args, lira_value_number((double)i));
        }
    }
    return ret(args, lira_value_nil());
}

FN(t_contains) {
    int n = t_index_of(vm, argc, args);
    if (n > 0) args[0] = lira_value_bool(args[0].type != LIRA_VAL_NIL);
    return n;
}

/* reverse(list), slice(list [, i [, j]]), copy(t): all return new tables. */
FN(t_reverse) {
    LiraTable *out;
    size_t n;
    size_t i;
    WANT_TABLE(0, "table.reverse");
    n = args[0].as.table->array_len;
    if (!(out = push_table(vm))) return -1;
    for (i = 1; i <= n; i++) {
        if (!set_index(vm, out, i, get_index(args[0].as.table, n + 1 - i))) {
            return -1;
        }
    }
    return ret(args, lira_value_table(out));
}

FN(t_slice) {
    LiraTable *out;
    double a;
    double b;
    long i;
    long j;
    size_t n = 0;
    WANT_TABLE(0, "table.slice");
    if (!opt_number(vm, argc, args, 1, 1, "table.slice", &a) ||
        !opt_number(vm, argc, args, 2, -1, "table.slice", &b)) {
        return -1;
    }
    i = position(a, args[0].as.table->array_len);
    j = position(b, args[0].as.table->array_len);
    if (i < 1) i = 1;
    if (j > (long)args[0].as.table->array_len) {
        j = (long)args[0].as.table->array_len;
    }
    if (!(out = push_table(vm))) return -1;
    for (; i <= j; i++) {
        if (!set_index(vm, out, ++n, get_index(args[0].as.table, (size_t)i))) {
            return -1;
        }
    }
    return ret(args, lira_value_table(out));
}

FN(t_copy) {
    LiraTable *out;
    size_t cursor = 0;
    LiraValue key;
    LiraValue value;
    WANT_TABLE(0, "table.copy");
    if (!(out = push_table(vm))) return -1;
    while (lira_table_iterate(args[0].as.table, &cursor, &key, &value)) {
        if (!lira_table_set(&vm->gc, out, key, value)) return OOM();
    }
    return ret(args, lira_value_table(out));
}

/* map(list, f), filter(list, f), reduce(list, f [, initial]) */
static int walk(LiraInterpreter *vm, int argc, LiraValue *args, int filter,
                const char *fn) {
    LiraTable *out;
    size_t i;
    size_t n = 0;
    WANT_TABLE(0, fn);
    WANT_FUNCTION(1, fn);
    if (!(out = push_table(vm)) || !push(vm, lira_value_nil())) return -1;
    for (i = 1; i <= args[0].as.table->array_len; i++) {
        size_t hold = vm->sp - 1u;
        LiraValue pair[2];
        LiraValue result;
        pair[0] = get_index(args[0].as.table, i);
        pair[1] = lira_value_number((double)i);
        vm->stack[hold] = pair[0]; /* the callee may remove it from the list */
        if (!call(vm, args[1], pair, 2, &result)) return -1;
        if (filter) {
            if (!lira_value_is_truthy(result)) continue;
        } else {
            vm->stack[hold] = result;
        }
        if (vm->stack[hold].type != LIRA_VAL_NIL &&
            !set_index(vm, out, ++n, vm->stack[hold])) {
            return -1;
        }
    }
    return ret(args, lira_value_table(out));
}
FN(t_map) { return walk(vm, argc, args, 0, "table.map"); }
FN(t_filter) { return walk(vm, argc, args, 1, "table.filter"); }

FN(t_reduce) {
    size_t i = 1;
    size_t hold;
    WANT_TABLE(0, "table.reduce");
    WANT_FUNCTION(1, "table.reduce");
    hold = vm->sp;
    if (!push(vm, argc > 2 ? args[2]
                           : get_index(args[0].as.table, i++))) {
        return -1;
    }
    for (; i <= args[0].as.table->array_len; i++) {
        LiraValue pair[2];
        LiraValue result;
        pair[0] = vm->stack[hold];
        pair[1] = get_index(args[0].as.table, i);
        if (!call(vm, args[1], pair, 2, &result)) return -1;
        vm->stack[hold] = result;
    }
    return ret(args, vm->stack[hold]);
}

/* ---- os and files -------------------------------------------------------- */

FN(o_clock) {
    (void)vm;
    (void)argc;
    return ret(args, lira_value_number((double)clock() / CLOCKS_PER_SEC));
}

FN(o_time) {
    (void)vm;
    (void)argc;
    return ret(args, lira_value_number((double)time(NULL)));
}

/* os.key() -> pressed key or nil, without waiting. */
FN(o_key) {
    char key[LIRA_KEY_MAX];
    size_t n;
    (void)argc;
    fflush(vm->out ? vm->out : stdout); /* show the frame drawn so far */
    n = lira_console_read_key(key);
    if (!n) {
        return ret(args, lira_value_nil());
    }
    return ret_string(vm, args, key, n);
}

/* os.sleep(ms) */
FN(o_sleep) {
    WANT_NUMBER(0, "os.sleep");
    if (!(args[0].as.number >= 0 && args[0].as.number <= 4e9)) {
        return lira_throw(vm, "bad argument #1 to 'os.sleep' "
                              "(milliseconds out of range)");
    }
    fflush(vm->out ? vm->out : stdout);
    lira_sleep_ms(args[0].as.number);
    return 0;
}

/* os.ticks() -> monotonic milliseconds; os.clock() is CPU time on POSIX. */
FN(o_ticks) {
    (void)vm;
    (void)argc;
    return ret(args, lira_value_number(lira_ticks_ms()));
}

/* Returns nil, message (the usual convention for file functions). */
static int file_error(LiraInterpreter *vm, LiraValue *args,
                      const char *path) {
    char message[320];
    snprintf(message, sizeof message, "%.200s: %s", path, strerror(errno));
    args[0] = lira_value_nil();
    vm->sp = (size_t)(args - vm->stack) + 2u;
    args[1] = lira_value_nil();
    return new_string(vm, &args[1], message, strlen(message)) ? 2 : -1;
}

static int path_ok(const LiraValue *v) {
    return strlen(v->as.string->data) == v->as.string->length;
}

FN(f_read) {
    Buffer b = {0};
    FILE *file;
    char chunk[4096];
    size_t n;
    WANT_STRING(0, "file.read");
    if (!path_ok(&args[0])) return lira_throw(vm, "file name contains \\0");
    file = fopen(SDATA(0), "rb");
    if (!file) return file_error(vm, args, SDATA(0));
    while ((n = fread(chunk, 1u, sizeof chunk, file)) > 0 && !b.failed) {
        add(&b, chunk, n);
    }
    if (ferror(file)) {
        fclose(file);
        free(b.data);
        return file_error(vm, args, SDATA(0));
    }
    fclose(file);
    return ret_buffer(vm, args, &b);
}

static int write_to(LiraInterpreter *vm, int argc, LiraValue *args,
                    const char *mode, const char *fn) {
    FILE *file;
    int ok;
    WANT_STRING(0, fn);
    WANT_STRING(1, fn);
    if (!path_ok(&args[0])) return lira_throw(vm, "file name contains \\0");
    file = fopen(SDATA(0), mode);
    if (!file) return file_error(vm, args, SDATA(0));
    ok = fwrite(SDATA(1), 1u, SLEN(1), file) == SLEN(1);
    ok = fclose(file) == 0 && ok;
    if (!ok) return file_error(vm, args, SDATA(0));
    return ret(args, lira_value_bool(1));
}
FN(f_write) { return write_to(vm, argc, args, "wb", "file.write"); }
FN(f_append) { return write_to(vm, argc, args, "ab", "file.append"); }

FN(f_exists) {
    FILE *file;
    WANT_STRING(0, "file.exists");
    file = path_ok(&args[0]) ? fopen(SDATA(0), "rb") : NULL;
    if (file) fclose(file);
    return ret(args, lira_value_bool(file != NULL));
}

/* ---- bit ----------------------------------------------------------------- */

/* 32-bit operations for flags and packed data; results are unsigned. */
static int bits_of(LiraInterpreter *vm, int argc, const LiraValue *args, int i,
                   const char *fn, uint32_t *out) {
    double d;
    if (i >= argc || args[i].type != LIRA_VAL_NUMBER) {
        bad_arg(vm, fn, i, "number", argc, args);
        return 0;
    }
    d = args[i].as.number;
    if (!(d >= -9007199254740992.0 && d <= 9007199254740992.0) ||
        d != floor(d)) {
        lira_throw(vm, "bad argument #%d to '%s' (integer expected)", i + 1,
                   fn);
        return 0;
    }
    *out = (uint32_t)(uint64_t)(int64_t)d;
    return 1;
}

static int fold(LiraInterpreter *vm, int argc, LiraValue *args, int op,
                const char *fn) {
    uint32_t total, next;
    int i;
    if (!bits_of(vm, argc, args, 0, fn, &total)) return -1;
    for (i = 1; i < argc; i++) {
        if (!bits_of(vm, argc, args, i, fn, &next)) return -1;
        total = op == 0 ? total & next : op == 1 ? total | next : total ^ next;
    }
    return ret(args, lira_value_number((double)total));
}
FN(bit_band) { return fold(vm, argc, args, 0, "bit.band"); }
FN(bit_bor) { return fold(vm, argc, args, 1, "bit.bor"); }
FN(bit_bxor) { return fold(vm, argc, args, 2, "bit.bxor"); }

FN(bit_bnot) {
    uint32_t x;
    if (!bits_of(vm, argc, args, 0, "bit.bnot", &x)) return -1;
    return ret(args, lira_value_number((double)(uint32_t)~x));
}

static int shift(LiraInterpreter *vm, int argc, LiraValue *args, int left,
                 const char *fn) {
    uint32_t x, n;
    if (!bits_of(vm, argc, args, 0, fn, &x) ||
        !bits_of(vm, argc, args, 1, fn, &n)) {
        return -1;
    }
    x = n > 31u ? 0u : left ? x << n : x >> n;
    return ret(args, lira_value_number((double)x));
}
FN(bit_lshift) { return shift(vm, argc, args, 1, "bit.lshift"); }
FN(bit_rshift) { return shift(vm, argc, args, 0, "bit.rshift"); }

static const LiraNative BIT[] = {
    {"band", bit_band},     {"bor", bit_bor},       {"bxor", bit_bxor},
    {"bnot", bit_bnot},     {"lshift", bit_lshift}, {"rshift", bit_rshift},
    {NULL, NULL}};

/* ---- modules ------------------------------------------------------------- */

#define PATH_MAX_LIRA 1024

/* "game.player" -> "game/player.lira"; names with a separator or a ".lira"
 * extension are paths already. Returns 0 when too long. */
static int module_path(const char *name, char *out, size_t size) {
    size_t n = strlen(name);
    int has_extension = n > 5u && strcmp(name + n - 5u, ".lira") == 0;
    int is_path = has_extension || strchr(name, '/') || strchr(name, '\\');
    size_t i;
    if (n + 6u > size) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        out[i] = !is_path && name[i] == '.' ? '/' : name[i];
    }
    strcpy(out + n, has_extension ? "" : ".lira");
    return 1;
}

static int is_absolute(const char *path) {
    return path[0] == '/' || path[0] == '\\' ||
           (isalpha((unsigned char)path[0]) && path[1] == ':');
}

/* Reads a whole module into the arena.
 * Returns NULL when the file cannot be opened; *bad is set on other errors. */
static const char *read_module(LiraInterpreter *vm, const char *path,
                               const char **bad) {
    Buffer b = {0};
    char chunk[4096];
    char *text = NULL;
    size_t n;
    FILE *file = fopen(path, "rb");
    if (!file) {
        return NULL;
    }
    while ((n = fread(chunk, 1u, sizeof chunk, file)) > 0 && !b.failed) {
        add(&b, chunk, n);
    }
    if (ferror(file) || b.failed) {
        *bad = "cannot be read";
    } else if (b.length && memchr(b.data, 0, b.length)) {
        *bad = "contains a NUL byte";
    } else {
        text = (char *)lira_arena_alloc(vm->arena, b.length + 1u);
        if (b.length) {
            memcpy(text, b.data, b.length);
        }
        text[b.length] = '\0';
    }
    fclose(file);
    free(b.data);
    return text;
}

static int circular(LiraInterpreter *vm, const char *name) {
    const LiraLoading *entry;
    char chain[200];
    size_t used;
    snprintf(chain, sizeof chain, "%.60s", name);
    for (entry = vm->loading; entry; entry = entry->prev) {
        char longer[200];
        snprintf(longer, sizeof longer, "%.60s -> %.130s", entry->name, chain);
        used = strlen(longer);
        memcpy(chain, longer, used + 1u);
        if (strcmp(entry->name, name) == 0) {
            break;
        }
    }
    return lira_throw(vm, "circular require: %s", chain);
}

/* Compiles and runs the module once; leaves its value at vm->stack[*at]. */
static int load_module(LiraInterpreter *vm, LiraValue key, size_t *at) {
    const char *name = key.as.string->data;
    char relative[PATH_MAX_LIRA];
    char local[PATH_MAX_LIRA * 2];
    const char *path = relative;
    const char *source = NULL;
    const char *bad = NULL;
    LiraError error;
    LiraProto *proto;
    LiraClosure *closure;
    if (!module_path(name, relative, sizeof relative)) {
        lira_throw(vm, "module name is too long");
        return 0;
    }
    local[0] = '\0';
    if (vm->script_dir && vm->script_dir[0] && !is_absolute(relative) &&
        strlen(vm->script_dir) < PATH_MAX_LIRA) {
        snprintf(local, sizeof local, "%s%s", vm->script_dir, relative);
        source = read_module(vm, local, &bad);
        if (source || bad) {
            path = local;
        }
    }
    if (!source && !bad) {
        source = read_module(vm, relative, &bad);
    }
    if (bad) {
        lira_throw(vm, "module '%.60s': %.100s %s", name, path, bad);
        return 0;
    }
    if (!source) {
        lira_throw(vm, "module '%.60s' not found (tried '%.80s'%s%.80s%s)",
                   name, local[0] ? local : relative,
                   local[0] ? " and '" : "", local[0] ? relative : "",
                   local[0] ? "'" : "");
        return 0;
    }
    path = lira_arena_strdup(vm->arena, path);
    proto = lira_interp_load_module(vm, source, path, &error);
    if (!proto) {
        lira_throw(vm, "module '%.60s': %.80s:%d:%d: %s", name, path,
                   error.line, error.column, error.message);
        return 0;
    }
    closure = lira_closure_new_proto(&vm->gc, proto);
    if (!closure) {
        OOM();
        return 0;
    }
    *at = vm->sp;
    /* `...` is the caller's value itself: a borrowed view of its bytes would
     * dangle once the caller's string is collected. */
    if (!push(vm, lira_value_closure(closure)) || !push(vm, key)) {
        return 0;
    }
    return lira_vm_call(vm, *at, 1, 1) >= 0;
}

/* require(name) -> the module's value, loading it on first use. */
FN(b_require) {
    LiraLoading entry;
    LiraValue value;
    const char *name;
    size_t at = 0;
    int ok;
    WANT_STRING(0, "require");
    name = SDATA(0);
    if (!SLEN(0) || !path_ok(&args[0])) {
        return lira_throw(vm, "bad argument #1 to 'require' (bad module name)");
    }
    if (vm->mode != LIRA_EXEC_VM) {
        return lira_throw(vm, "require is not supported with --tree");
    }
    if (lira_table_get(vm->loaded, args[0], &value)) {
        return ret(args, value);
    }
    {
        const LiraLoading *busy;
        for (busy = vm->loading; busy; busy = busy->prev) {
            if (strcmp(busy->name, name) == 0) {
                return circular(vm, name);
            }
        }
    }
    entry.name = name;
    entry.prev = vm->loading;
    vm->loading = &entry;
    ok = load_module(vm, args[0], &at);
    vm->loading = entry.prev;
    if (!ok) {
        return -1;
    }
    value = vm->stack[at];
    if (value.type == LIRA_VAL_NIL &&
        !lira_table_get(vm->loaded, args[0], &value)) {
        value = lira_value_bool(1);
    }
    if (!lira_table_set(&vm->gc, vm->loaded, args[0], value)) {
        return OOM();
    }
    vm->sp = at;
    return ret(args, value);
}

/* ---- registration -------------------------------------------------------- */

static const LiraNative BASE[] = {
    {"print", b_print},       {"write", b_write},   {"input", b_input},
    {"type", b_type},         {"tostring", b_tostring},
    {"tonumber", b_tonumber}, {"error", b_error},   {"assert", b_assert},
    {"pcall", b_pcall},       {"select", b_select}, {"next", b_next},
    {"pairs", b_pairs},       {"ipairs", b_ipairs}, {"unpack", t_unpack},
    {"require", b_require},
    {"setmetatable", b_setmetatable},     {"getmetatable", b_getmetatable},
    {"rawget", b_rawget},     {"rawset", b_rawset},
    {"rawequal", b_rawequal}, {"rawlen", b_rawlen},
    {NULL, NULL}};

static const LiraNative MATH[] = {
    {"floor", m_floor}, {"ceil", m_ceil},     {"abs", m_abs},
    {"sqrt", m_sqrt},   {"sin", m_sin},       {"cos", m_cos},
    {"tan", m_tan},     {"asin", m_asin},     {"acos", m_acos},
    {"atan", m_atan},   {"exp", m_exp},       {"log", m_log},
    {"pow", m_pow},     {"fmod", m_fmod},     {"min", m_min},
    {"max", m_max},     {"round", m_round},   {"sign", m_sign},
    {"clamp", m_clamp}, {"random", m_random}, {"randomseed", m_randomseed},
    {NULL, NULL}};

static const LiraNative STRING[] = {
    {"len", s_len},           {"sub", s_sub},
    {"upper", s_upper},       {"lower", s_lower},
    {"rep", s_rep},           {"reverse", s_reverse},
    {"byte", s_byte},         {"char", s_char},
    {"find", s_find},         {"format", s_format},
    {"split", s_split},       {"trim", s_trim},
    {"replace", s_replace},   {"contains", s_contains},
    {"starts_with", s_starts_with}, {"ends_with", s_ends_with},
    {NULL, NULL}};

static const LiraNative TABLE[] = {
    {"insert", t_insert},     {"remove", t_remove},  {"concat", t_concat},
    {"sort", t_sort},         {"unpack", t_unpack},  {"pack", t_pack},
    {"keys", t_keys},         {"values", t_values},  {"count", t_count},
    {"contains", t_contains}, {"index_of", t_index_of},
    {"reverse", t_reverse},   {"slice", t_slice},    {"copy", t_copy},
    {"map", t_map},           {"filter", t_filter},  {"reduce", t_reduce},
    {NULL, NULL}};

static const LiraNative OS[] = {
    {"clock", o_clock}, {"time", o_time},   {"key", o_key},
    {"sleep", o_sleep}, {"ticks", o_ticks}, {NULL, NULL}};

static const LiraNative FILES[] = {
    {"read", f_read},     {"write", f_write}, {"append", f_append},
    {"exists", f_exists}, {NULL, NULL}};

int lira_lib_set(LiraInterpreter *vm, LiraTable *t, const char *name,
                 LiraValue value) {
    LiraString *key = lira_string_fixed(&vm->gc, name, strlen(name));
    return key &&
           lira_table_set(&vm->gc, t, lira_value_string(key), value);
}

/* Creates the global table `name` holding `functions`. */
LiraTable *lira_lib_open(LiraInterpreter *vm, const char *name,
                         const LiraNative *functions) {
    LiraTable *t = lira_table_new(&vm->gc);
    if (!t || !lira_env_add(&vm->gc, vm->globals, name,
                            lira_value_table(t))) {
        return NULL;
    }
    for (; functions->name; functions++) {
        if (!lira_lib_set(vm, t, functions->name,
                       lira_value_native(functions))) {
            return NULL;
        }
    }
    return t;
}

static int open_package(LiraInterpreter *vm) {
    LiraTable *package = lira_table_new(&vm->gc);
    if (!package || !lira_env_add(&vm->gc, vm->globals, "package",
                                  lira_value_table(package))) {
        return 0;
    }
    vm->loaded = lira_table_new(&vm->gc);
    return vm->loaded &&
           lira_lib_set(vm, package, "loaded", lira_value_table(vm->loaded));
}

int lira_bad_arg(LiraInterpreter *vm, const char *fn, int i,
                 const char *what, int argc, const LiraValue *args) {
    return bad_arg(vm, fn, i, what, argc, args);
}

int lira_new_string(LiraInterpreter *vm, LiraValue *slot, const char *data,
                    size_t length) {
    return new_string(vm, slot, data, length);
}

int lira_open_libs(LiraInterpreter *vm) {
    const LiraNative *f;
    LiraTable *math;
    if (!lira_meta_open(vm)) {
        return 0;
    }
    for (f = BASE; f->name; f++) {
        if (!lira_env_add(&vm->gc, vm->globals, f->name,
                          lira_value_native(f))) {
            return 0;
        }
    }
    math = lira_lib_open(vm, "math", MATH);
    vm->string_lib = lira_lib_open(vm, "string", STRING);
    return math && vm->string_lib && lira_open_buffer(vm) &&
           lira_open_ffi(vm) && lira_lib_open(vm, "bit", BIT) && open_package(vm) && lira_lib_open(vm, "table", TABLE) &&
           lira_lib_open(vm, "os", OS) && lira_lib_open(vm, "file", FILES) &&
           lira_lib_set(vm, math, "pi", lira_value_number(acos(-1.0))) &&
           lira_lib_set(vm, math, "huge", lira_value_number(HUGE_VAL));
}
