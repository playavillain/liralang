#ifndef LIRA_OBJECT_H
#define LIRA_OBJECT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ast.h"
#include "gc.h"
#include "value.h"

/* Strings up to this length are interned: equal bytes, equal pointer. */
#define LIRA_SHORT_STRING 40u

struct LiraString {
    LiraGC gc;
    uint32_t hash;          /* long strings: 0 until used as a table key */
    unsigned char interned;
    LiraString *chain;      /* next string in the same intern bucket */
    size_t length;
    char data[];            /* `length` bytes followed by '\0' */
};

typedef struct LiraTableEntry {
    LiraValue key;
    LiraValue value;
    unsigned char state; /* 0 = empty, 1 = alive, 2 = tombstone */
} LiraTableEntry;

/* What a table made by `class` keeps besides its fields. Lira code cannot
 * reach these functions. */
typedef struct LiraClassInfo {
    LiraTable *constants; /* literal defaults, copied into new instances */
    LiraValue construct; /* (self, ...): computed defaults, then init; or nil */
    LiraValue defaults;  /* (self): computed defaults, shared with subclasses */
    size_t size_hint;    /* keys the last instance ended up with */
} LiraClassInfo;

struct LiraTable {
    LiraGC gc;
    LiraValue *array;
    size_t array_len;
    size_t array_cap;
    LiraTableEntry *entries;
    size_t entry_count; /* alive entries */
    size_t entry_used;  /* alive + tombstones */
    size_t entry_cap;
    LiraTable *meta;    /* metatable, or NULL */
    LiraClassInfo *klass; /* classes only, else NULL */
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

/* May collect before allocating. `data` may point into a live GC object. */
LiraString *lira_string_new(LiraGCState *gc, const char *data, size_t length);
/* A string that is never collected, created without running the collector:
 * for names and constants owned by the program itself. */
LiraString *lira_string_fixed(LiraGCState *gc, const char *data,
                              size_t length);
/* A long string (length > LIRA_SHORT_STRING) for the caller to fill. */
LiraString *lira_string_alloc(LiraGCState *gc, size_t length);
LiraTable *lira_table_new(LiraGCState *gc);
/* A new table with the string keys of `source`, which has no others, and room
 * for `nhash` keys in all. `source` must be reachable by the collector. */
LiraTable *lira_table_copy_fields(LiraGCState *gc, const LiraTable *source,
                                  size_t nhash);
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
/* The same for a string key given as bytes. Setting may allocate the key, so
 * the table and value must be rooted. */
int lira_table_get_str(const LiraTable *table, const char *data, size_t length,
                       LiraValue *out);
int lira_table_set_str(LiraGCState *gc, LiraTable *table, const char *data,
                       size_t length, LiraValue value);
/* A table with room for `narray` items and `nhash` other keys. */
LiraTable *lira_table_new_sized(LiraGCState *gc, size_t narray, size_t nhash);

LIRA_INLINE int lira_string_equal(const LiraString *a, const LiraString *b) {
    return a == b || (!a->interned && a->length == b->length &&
                      memcmp(a->data, b->data, a->length) == 0);
}

/* The value slot of an interned string key, or NULL when it is absent. */
LIRA_INLINE LiraValue *lira_table_field(const LiraTable *table,
                                        const LiraString *key) {
    size_t mask, i;
    if (table->entry_cap == 0) {
        return NULL;
    }
    mask = table->entry_cap - 1u;
    i = (size_t)key->hash & mask;
    for (;;) {
        LiraTableEntry *entry = &table->entries[i];
        if (entry->key.type == LIRA_VAL_STRING && entry->key.as.string == key) {
            return &entry->value;
        }
        if (entry->state == 0u) {
            return NULL;
        }
        i = (i + 1u) & mask;
    }
}

/* table[key] for a string key, nil when absent. */
LIRA_INLINE LiraValue lira_table_read_field(const LiraTable *table,
                                            LiraValue key) {
    LiraValue value;
    if (key.as.string->interned) {
        const LiraValue *slot = lira_table_field(table, key.as.string);
        return slot ? *slot : lira_value_nil();
    }
    return lira_table_get(table, key, &value) ? value : lira_value_nil();
}

/* The element of the array part that `key` names, or NULL. */
LIRA_INLINE LiraValue *lira_table_item(const LiraTable *table, LiraValue key) {
    double d;
    size_t index;
    if (key.type != LIRA_VAL_NUMBER) {
        return NULL;
    }
    d = key.as.number;
    if (!(d >= 1.0 && d <= (double)table->array_len)) {
        return NULL;
    }
    index = (size_t)d;
    return (double)index == d ? &table->array[index - 1u] : NULL;
}

/* Overwrites an existing string field with a non-nil value: never allocates.
 * Returns 0 when the general path is needed. */
LIRA_INLINE int lira_table_update_field(LiraTable *table, LiraValue key,
                                        LiraValue value) {
    LiraValue *slot;
    if (!key.as.string->interned || value.type == LIRA_VAL_NIL) {
        return 0;
    }
    slot = lira_table_field(table, key.as.string);
    if (!slot) {
        return 0;
    }
    *slot = value;
    return 1;
}

#endif
