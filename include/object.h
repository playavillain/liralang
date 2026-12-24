#ifndef LIRA_OBJECT_H
#define LIRA_OBJECT_H

#include <stddef.h>
#include <stdint.h>

#include "ast.h"
#include "gc.h"
#include "value.h"

struct LiraString {
    LiraGC gc;
    size_t length;
    uint32_t hash;
    char *data;
};

typedef struct LiraTableEntry {
    LiraValue key;
    LiraValue value;
    unsigned char state; /* 0 = empty, 1 = alive, 2 = tombstone */
} LiraTableEntry;

struct LiraTable {
    LiraGC gc;
    LiraValue *array;
    size_t array_len;
    size_t array_cap;
    LiraTableEntry *entries;
    size_t entry_count; /* alive entries */
    size_t entry_used;  /* alive + tombstones */
    size_t entry_cap;
};

#define LIRA_BUFFER_LIMIT ((size_t)1 << 28) /* 256 MiB */

struct LiraBuffer {
    LiraGC gc;
    unsigned char *data; /* may move when the buffer grows */
    size_t length;
    size_t capacity;
    size_t read;         /* cursors, from 0 */
    size_t write;
};

typedef struct LiraEnv LiraEnv;
typedef struct LiraUpvalue LiraUpvalue;

struct LiraClosure {
    LiraGC gc;
    const LiraFunctionExpr *fn;
    LiraEnv *env;
    const char *name;
    int is_method;
    /* VM closures only; tree-walker closures use fn/env instead. */
    const struct LiraProto *proto;
    size_t upvalue_count;
    LiraUpvalue *upvalues[];
};

struct LiraUpvalue {
    LiraGC gc;
    size_t slot;            /* VM stack index while open */
    int is_open;
    LiraValue closed;
    LiraUpvalue *next_open;
};

typedef struct LiraBinding {
    const char *name;
    LiraValue value;
} LiraBinding;

struct LiraEnv {
    LiraGC gc;
    LiraEnv *parent;
    LiraBinding *bindings;
    size_t count;
    size_t capacity;
};

LiraString *lira_string_new(LiraGCState *gc, const char *data, size_t length);
LiraTable *lira_table_new(LiraGCState *gc);
/* `length` zero bytes. */
LiraBuffer *lira_buffer_new(LiraGCState *gc, size_t length);
/* Grows (or keeps) the length, zero-filling; 0 on failure. */
int lira_buffer_resize(LiraGCState *gc, LiraBuffer *buffer, size_t length);
LiraClosure *lira_closure_new(LiraGCState *gc, const LiraFunctionExpr *fn,
                              LiraEnv *env, const char *name, int is_method);
LiraClosure *lira_closure_new_proto(LiraGCState *gc,
                                    const struct LiraProto *proto);
LiraUpvalue *lira_upvalue_new(LiraGCState *gc, size_t slot);
LiraEnv *lira_env_new(LiraGCState *gc, LiraEnv *parent, size_t capacity);
int lira_env_add(LiraGCState *gc, LiraEnv *env, const char *name,
                 LiraValue value);

/* Reads a table key. nil and NaN keys are absent. Returns 1 when a non-nil
 * value was found (stored in *out). */
int lira_table_get(const LiraTable *table, LiraValue key, LiraValue *out);
/* Writes a table key. The caller must reject nil/NaN keys beforehand.
 * Returns 1 on success, 0 on allocation failure. */
int lira_table_set(LiraGCState *gc, LiraTable *table, LiraValue key,
                   LiraValue value);

#endif
