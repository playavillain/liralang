#include "value.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ffi.h"
#include "object.h"

LiraValue lira_value_string(LiraString *string) {
    LiraValue value;
    if (!string) {
        return lira_value_nil();
    }
    value.type = LIRA_VAL_STRING;
    value.as.string = string;
    return value;
}

LiraValue lira_value_table(LiraTable *table) {
    LiraValue value;
    value.type = LIRA_VAL_TABLE;
    value.as.table = table;
    return value;
}

LiraValue lira_value_closure(LiraClosure *closure) {
    LiraValue value;
    value.type = LIRA_VAL_CLOSURE;
    value.as.closure = closure;
    return value;
}

LiraValue lira_value_native(const LiraNative *native) {
    LiraValue value;
    value.type = LIRA_VAL_NATIVE;
    value.as.native = native;
    return value;
}

LiraValue lira_value_buffer(LiraBuffer *buffer) {
    LiraValue value;
    value.type = LIRA_VAL_BUFFER;
    value.as.buffer = buffer;
    return value;
}

LiraValue lira_value_pointer(void *pointer) {
    LiraValue value;
    value.type = LIRA_VAL_POINTER;
    value.as.pointer = pointer;
    return value;
}

LiraValue lira_value_library(LiraLibrary *library) {
    LiraValue value;
    value.type = LIRA_VAL_LIBRARY;
    value.as.library = library;
    return value;
}

LiraValue lira_value_cfunc(LiraCFunction *cfunc) {
    LiraValue value;
    value.type = LIRA_VAL_CFUNC;
    value.as.cfunc = cfunc;
    return value;
}

const char *lira_value_type_name(LiraValueType type) {
    switch (type) {
        case LIRA_VAL_NIL: return "nil";
        case LIRA_VAL_BOOL: return "boolean";
        case LIRA_VAL_NUMBER: return "number";
        case LIRA_VAL_STRING: return "string";
        case LIRA_VAL_TABLE: return "table";
        case LIRA_VAL_CLOSURE: return "function";
        case LIRA_VAL_NATIVE: return "function";
        case LIRA_VAL_BUFFER: return "buffer";
        case LIRA_VAL_POINTER: return "pointer";
        case LIRA_VAL_LIBRARY: return "library";
        case LIRA_VAL_CFUNC: return "function";
    }
    return "unknown";
}

int lira_value_equal(LiraValue left, LiraValue right) {
    if (left.type != right.type) {
        return 0;
    }
    switch (left.type) {
        case LIRA_VAL_NIL: return 1;
        case LIRA_VAL_BOOL: return left.as.boolean == right.as.boolean;
        case LIRA_VAL_NUMBER: return left.as.number == right.as.number;
        case LIRA_VAL_STRING:
            return lira_string_equal(left.as.string, right.as.string);
        case LIRA_VAL_TABLE: return left.as.table == right.as.table;
        case LIRA_VAL_CLOSURE: return left.as.closure == right.as.closure;
        case LIRA_VAL_NATIVE: return left.as.native == right.as.native;
        case LIRA_VAL_BUFFER: return left.as.buffer == right.as.buffer;
        case LIRA_VAL_POINTER: return left.as.pointer == right.as.pointer;
        case LIRA_VAL_LIBRARY: return left.as.library == right.as.library;
        case LIRA_VAL_CFUNC: return left.as.cfunc == right.as.cfunc;
    }
    return 0;
}

static int finish_formatted(char *buffer, size_t buffer_size, int written,
                            const char **out_data, size_t *out_length) {
    if (written < 0) {
        return 0;
    }
    *out_data = buffer;
    *out_length = ((size_t)written < buffer_size) ? (size_t)written
                                                  : buffer_size - 1u;
    return 1;
}

/* Writes at most 15 characters and a '\0'. */
static size_t format_integer(char *buffer, long long number) {
    char digits[24];
    size_t count = 0, length = 0;
    unsigned long long rest = number < 0 ? 0ull - (unsigned long long)number
                                         : (unsigned long long)number;
    do {
        digits[count++] = (char)('0' + (int)(rest % 10u));
        rest /= 10u;
    } while (rest != 0u);
    if (number < 0) {
        buffer[length++] = '-';
    }
    while (count > 0u) {
        buffer[length++] = digits[--count];
    }
    buffer[length] = '\0';
    return length;
}

int lira_value_format(const LiraValue *value, char *buffer, size_t buffer_size,
                      const char **out_data, size_t *out_length) {
    const char *name;
    if (!value || !out_data || !out_length) {
        return 0;
    }
    switch (value->type) {
        case LIRA_VAL_NIL:
            *out_data = "nil";
            *out_length = 3u;
            return 1;
        case LIRA_VAL_BOOL:
            if (value->as.boolean) {
                *out_data = "true";
                *out_length = 4u;
            } else {
                *out_data = "false";
                *out_length = 5u;
            }
            return 1;
        case LIRA_VAL_NUMBER:
            if (!buffer || buffer_size == 0) {
                return 0;
            }
            /* "%.14g" writes integers below 1e14 as plain digits: do that
             * without printf, which dominates building keys like "id" .. n. */
            if (value->as.number > -1e14 && value->as.number < 1e14 &&
                value->as.number == (double)(long long)value->as.number &&
                !(value->as.number == 0.0 && signbit(value->as.number)) &&
                buffer_size >= 16u) {
                *out_length =
                    format_integer(buffer, (long long)value->as.number);
                *out_data = buffer;
                return 1;
            }
            return finish_formatted(buffer, buffer_size,
                                    snprintf(buffer, buffer_size, "%.14g",
                                             value->as.number),
                                    out_data, out_length);
        case LIRA_VAL_STRING:
            *out_data = value->as.string->data;
            *out_length = value->as.string->length;
            return 1;
        case LIRA_VAL_TABLE:
            if (!buffer || buffer_size == 0) {
                return 0;
            }
            return finish_formatted(
                buffer, buffer_size,
                snprintf(buffer, buffer_size, "table: %p",
                         (const void *)value->as.table),
                out_data, out_length);
        case LIRA_VAL_CLOSURE:
            name = (value->as.closure && value->as.closure->name)
                       ? value->as.closure->name
                       : "<anonymous>";
            if (!buffer || buffer_size == 0) {
                return 0;
            }
            return finish_formatted(buffer, buffer_size,
                                    snprintf(buffer, buffer_size,
                                             "function: %s", name),
                                    out_data, out_length);
        case LIRA_VAL_NATIVE:
            name = (value->as.native && value->as.native->name)
                       ? value->as.native->name
                       : "?";
            if (!buffer || buffer_size == 0) {
                return 0;
            }
            return finish_formatted(buffer, buffer_size,
                                    snprintf(buffer, buffer_size,
                                             "function: %s", name),
                                    out_data, out_length);
        case LIRA_VAL_BUFFER:
            if (!buffer || buffer_size == 0) {
                return 0;
            }
            return finish_formatted(
                buffer, buffer_size,
                snprintf(buffer, buffer_size, "buffer: %p",
                         (const void *)value->as.buffer),
                out_data, out_length);
        case LIRA_VAL_POINTER:
        case LIRA_VAL_LIBRARY:
        case LIRA_VAL_CFUNC:
            if (!buffer || buffer_size == 0) {
                return 0;
            }
            return finish_formatted(
                buffer, buffer_size,
                value->type == LIRA_VAL_POINTER
                    ? snprintf(buffer, buffer_size, "pointer: %p",
                               value->as.pointer)
                    : value->type == LIRA_VAL_LIBRARY
                          ? snprintf(buffer, buffer_size, "library: %s",
                                     value->as.library->name)
                          : snprintf(buffer, buffer_size, "function: %s",
                                     value->as.cfunc->name),
                out_data, out_length);
    }
    *out_data = "unknown";
    *out_length = 7u;
    return 1;
}
