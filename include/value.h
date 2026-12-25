#ifndef LIRA_VALUE_H
#define LIRA_VALUE_H

#include <stddef.h>

#include "error.h"

#if defined(__GNUC__) || defined(__clang__)
#define LIRA_INLINE static __inline__
#else
#define LIRA_INLINE static inline
#endif

typedef struct LiraInterpreter LiraInterpreter;
typedef struct LiraValue LiraValue;
typedef struct LiraNative LiraNative;
typedef struct LiraString LiraString;
typedef struct LiraTable LiraTable;
typedef struct LiraClosure LiraClosure;
typedef struct LiraBuffer LiraBuffer;
typedef struct LiraLibrary LiraLibrary;
typedef struct LiraCFunction LiraCFunction;

typedef enum {
    LIRA_VAL_NIL,
    LIRA_VAL_BOOL,
    LIRA_VAL_NUMBER,
    LIRA_VAL_STRING,
    LIRA_VAL_TABLE,
    LIRA_VAL_CLOSURE,
    LIRA_VAL_NATIVE,
    LIRA_VAL_BUFFER,
    LIRA_VAL_POINTER, /* a raw C address; not managed by the GC */
    LIRA_VAL_LIBRARY,
    LIRA_VAL_CFUNC
} LiraValueType;

/* A builtin reads argc values from args and writes its results back starting
 * at args[0]; it returns how many, or -1 after lira_throw(). */
typedef int (*LiraNativeFn)(LiraInterpreter *interp, int argc,
                            LiraValue *args);

struct LiraNative {
    const char *name;
    LiraNativeFn fn;
};

struct LiraValue {
    LiraValueType type;
    union {
        int boolean;
        double number;
        LiraString *string; /* never NULL when type is LIRA_VAL_STRING */
        LiraTable *table;
        LiraClosure *closure;
        const LiraNative *native;
        LiraBuffer *buffer;
        void *pointer;
        LiraLibrary *library;
        LiraCFunction *cfunc;
    } as;
};

LIRA_INLINE LiraValue lira_value_nil(void) {
    LiraValue value;
    value.type = LIRA_VAL_NIL;
    value.as.number = 0.0;
    return value;
}
LIRA_INLINE LiraValue lira_value_bool(int boolean) {
    LiraValue value;
    value.type = LIRA_VAL_BOOL;
    value.as.number = 0.0;
    value.as.boolean = boolean ? 1 : 0;
    return value;
}
LIRA_INLINE LiraValue lira_value_number(double number) {
    LiraValue value;
    value.type = LIRA_VAL_NUMBER;
    value.as.number = number;
    return value;
}
/* nil when `string` is NULL. */
LiraValue lira_value_string(LiraString *string);
LiraValue lira_value_table(LiraTable *table);
LiraValue lira_value_closure(LiraClosure *closure);
LiraValue lira_value_native(const LiraNative *native);
LiraValue lira_value_buffer(LiraBuffer *buffer);
LiraValue lira_value_pointer(void *pointer);
LiraValue lira_value_library(LiraLibrary *library);
LiraValue lira_value_cfunc(LiraCFunction *cfunc);

const char *lira_value_type_name(LiraValueType type);
LIRA_INLINE int lira_value_is_truthy(LiraValue value) {
    return value.type != LIRA_VAL_NIL &&
           (value.type != LIRA_VAL_BOOL || value.as.boolean != 0);
}
int lira_value_equal(LiraValue left, LiraValue right);

/* Formats a value for print(). Strings are returned as raw bytes; other
 * values are written into buffer. Returns 1 on success. */
int lira_value_format(const LiraValue *value, char *buffer, size_t buffer_size,
                      const char **out_data, size_t *out_length);

#endif
