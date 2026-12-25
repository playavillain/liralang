#include "object.h"

#include "bytecode.h"
#include "interp_internal.h"

#include <stdlib.h>
#include <string.h>

static void gc_account(LiraGCState *gc, LiraGC *owner, size_t old_bytes,
                       size_t new_bytes) {
    if (new_bytes >= old_bytes) {
        size_t delta = new_bytes - old_bytes;
        gc->bytes += delta;
        owner->size += delta;
    } else {
        size_t delta = old_bytes - new_bytes;
        gc->bytes -= delta;
        owner->size -= delta;
    }
}

static uint32_t hash_bytes(const char *data, size_t length) {
    uint32_t hash = 2166136261u;
    size_t i;
    for (i = 0; i < length; i++) {
        hash ^= (unsigned char)data[i];
        hash *= 16777619u;
    }
    return hash;
}

static uint32_t hash_mix(uint64_t bits) {
    uint32_t hash = (uint32_t)(bits ^ (bits >> 32));
    hash ^= hash >> 16;
    hash *= 0x7feb352du;
    hash ^= hash >> 15;
    hash *= 0x846ca68bu;
    hash ^= hash >> 16;
    return hash;
}

static uint32_t value_hash(LiraValue key) {
    switch (key.type) {
        case LIRA_VAL_NIL:
            return 0u;
        case LIRA_VAL_BOOL:
            return key.as.boolean ? 0x9e3779b9u : 0x85ebca6bu;
        case LIRA_VAL_NUMBER: {
            double d = key.as.number;
            uint64_t bits;
            if (d == 0.0) {
                d = 0.0;
            }
            memcpy(&bits, &d, sizeof bits);
            return hash_mix(bits);
        }
        case LIRA_VAL_STRING:
            if (key.as.string.owner) {
                LiraString *owner = key.as.string.owner;
                if (owner->hash == 0) {
                    owner->hash = hash_bytes(owner->data, owner->length);
                }
                return owner->hash;
            }
            return hash_bytes(key.as.string.data, key.as.string.length);
        case LIRA_VAL_TABLE:
            return hash_mix((uint64_t)(uintptr_t)key.as.table);
        case LIRA_VAL_CLOSURE:
            return hash_mix((uint64_t)(uintptr_t)key.as.closure);
        case LIRA_VAL_NATIVE:
            return hash_mix((uint64_t)(uintptr_t)key.as.native);
        case LIRA_VAL_BUFFER:
            return hash_mix((uint64_t)(uintptr_t)key.as.buffer);
        case LIRA_VAL_POINTER:
            return hash_mix((uint64_t)(uintptr_t)key.as.pointer);
        case LIRA_VAL_LIBRARY:
            return hash_mix((uint64_t)(uintptr_t)key.as.library);
        case LIRA_VAL_CFUNC:
            return hash_mix((uint64_t)(uintptr_t)key.as.cfunc);
    }
    return 0u;
}

/* ------------------------------------------------------------------------- */
/* Object constructors                                                       */
/* ------------------------------------------------------------------------- */

LiraString *lira_string_new(LiraGCState *gc, const char *data, size_t length) {
    LiraString *string;
    if (!data) {
        length = 0;
    }
    if (length == (size_t)-1) {
        return NULL;
    }
    string = (LiraString *)lira_gc_alloc(gc, sizeof(LiraString), LIRA_GC_STRING);
    if (!string) {
        return NULL;
    }
    /* Initialize every field before the next allocation so that the GC can
     * always destroy the object safely even if allocating `data` fails. */
    string->length = 0;
    string->hash = 0;
    string->data = NULL;
    string->data = (char *)malloc(length + 1u);
    if (!string->data) {
        return NULL;
    }
    if (length > 0) {
        memcpy(string->data, data, length);
    }
    string->data[length] = '\0';
    string->length = length;
    string->hash = 0; /* computed on first use as a table key */
    gc_account(gc, &string->gc, 0, length + 1u);
    return string;
}

LiraTable *lira_table_new(LiraGCState *gc) {
    LiraTable *table =
        (LiraTable *)lira_gc_alloc(gc, sizeof(LiraTable), LIRA_GC_TABLE);
    if (!table) {
        return NULL;
    }
    table->array = NULL;
    table->array_len = 0;
    table->array_cap = 0;
    table->entries = NULL;
    table->entry_count = 0;
    table->entry_used = 0;
    table->entry_cap = 0;
    return table;
}

LiraBuffer *lira_buffer_new(LiraGCState *gc, size_t length) {
    LiraBuffer *buffer = (LiraBuffer *)lira_gc_alloc(gc, sizeof(LiraBuffer),
                                                     LIRA_GC_BUFFER);
    if (!buffer) {
        return NULL;
    }
    buffer->data = NULL;
    buffer->length = 0;
    buffer->capacity = 0;
    buffer->read = 0;
    buffer->write = 0;
    /* A failure leaves an unreferenced object for the next collection. */
    return lira_buffer_resize(gc, buffer, length) ? buffer : NULL;
}

int lira_buffer_resize(LiraGCState *gc, LiraBuffer *buffer, size_t length) {
    if (length > LIRA_BUFFER_LIMIT) {
        return 0;
    }
    if (length > buffer->capacity || !buffer->data) {
        size_t next = buffer->capacity ? buffer->capacity : 16u;
        unsigned char *grown;
        while (next < length) {
            next *= 2u;
        }
        grown = (unsigned char *)realloc(buffer->data, next);
        if (!grown) {
            return 0;
        }
        memset(grown + buffer->capacity, 0, next - buffer->capacity);
        gc_account(gc, &buffer->gc, buffer->capacity, next);
        buffer->data = grown;
        buffer->capacity = next;
    }
    if (length > buffer->length) {
        buffer->length = length;
    }
    return 1;
}

LiraClosure *lira_closure_new(LiraGCState *gc, const LiraFunctionExpr *fn,
                              LiraEnv *env, const char *name, int is_method) {
    LiraClosure *closure = (LiraClosure *)lira_gc_alloc(
        gc, sizeof(LiraClosure), LIRA_GC_CLOSURE);
    if (!closure) {
        return NULL;
    }
    closure->fn = fn;
    closure->env = env;
    closure->name = name;
    closure->is_method = is_method ? 1 : 0;
    closure->proto = NULL;
    closure->upvalue_count = 0;
    return closure;
}

LiraClosure *lira_closure_new_proto(LiraGCState *gc, const LiraProto *proto) {
    size_t count = proto->upvalue_count;
    size_t i;
    LiraClosure *closure = (LiraClosure *)lira_gc_alloc(
        gc, sizeof(LiraClosure) + count * sizeof(LiraUpvalue *),
        LIRA_GC_CLOSURE);
    if (!closure) {
        return NULL;
    }
    closure->fn = NULL;
    closure->env = NULL;
    closure->name = proto->name;
    closure->is_method = 0;
    closure->proto = proto;
    closure->upvalue_count = count;
    for (i = 0; i < count; i++) {
        closure->upvalues[i] = NULL;
    }
    return closure;
}

LiraUpvalue *lira_upvalue_new(LiraGCState *gc, size_t slot) {
    LiraUpvalue *upvalue = (LiraUpvalue *)lira_gc_alloc(
        gc, sizeof(LiraUpvalue), LIRA_GC_UPVALUE);
    if (!upvalue) {
        return NULL;
    }
    upvalue->slot = slot;
    upvalue->is_open = 1;
    upvalue->closed = lira_value_nil();
    upvalue->next_open = NULL;
    return upvalue;
}

LiraEnv *lira_env_new(LiraGCState *gc, LiraEnv *parent, size_t capacity) {
    LiraEnv *env = (LiraEnv *)lira_gc_alloc(gc, sizeof(LiraEnv), LIRA_GC_ENV);
    if (!env) {
        return NULL;
    }
    env->parent = parent;
    env->bindings = NULL;
    env->count = 0;
    env->capacity = 0;
    if (capacity > 0) {
        if (capacity > ((size_t)-1) / sizeof(LiraBinding)) {
            return NULL;
        }
        env->bindings =
            (LiraBinding *)malloc(capacity * sizeof(LiraBinding));
        if (!env->bindings) {
            return NULL;
        }
        env->capacity = capacity;
        gc_account(gc, &env->gc, 0, capacity * sizeof(LiraBinding));
    }
    return env;
}

int lira_env_add(LiraGCState *gc, LiraEnv *env, const char *name,
                 LiraValue value) {
    if (env->count == env->capacity) {
        size_t new_capacity = env->capacity == 0 ? 4u : env->capacity * 2u;
        LiraBinding *grown;
        if (new_capacity < env->capacity ||
            new_capacity > ((size_t)-1) / sizeof(LiraBinding)) {
            return 0;
        }
        grown = (LiraBinding *)realloc(env->bindings,
                                       new_capacity * sizeof(LiraBinding));
        if (!grown) {
            return 0;
        }
        env->bindings = grown;
        gc_account(gc, &env->gc, env->capacity * sizeof(LiraBinding),
                   new_capacity * sizeof(LiraBinding));
        env->capacity = new_capacity;
    }
    env->bindings[env->count].name = name;
    env->bindings[env->count].value = value;
    env->count++;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Tables                                                                    */
/* ------------------------------------------------------------------------- */

static int table_array_reserve(LiraGCState *gc, LiraTable *table,
                               size_t need) {
    size_t new_capacity;
    LiraValue *grown;
    if (need <= table->array_cap) {
        return 1;
    }
    new_capacity = table->array_cap == 0 ? 4u : table->array_cap;
    while (new_capacity < need) {
        if (new_capacity > ((size_t)-1) / 2u) {
            new_capacity = need;
            break;
        }
        new_capacity *= 2u;
    }
    if (new_capacity > ((size_t)-1) / sizeof(LiraValue)) {
        return 0;
    }
    grown = (LiraValue *)realloc(table->array,
                                 new_capacity * sizeof(LiraValue));
    if (!grown) {
        return 0;
    }
    table->array = grown;
    gc_account(gc, &table->gc, table->array_cap * sizeof(LiraValue),
               new_capacity * sizeof(LiraValue));
    table->array_cap = new_capacity;
    return 1;
}

static LiraTableEntry *hash_find(const LiraTable *table, LiraValue key,
                                 uint32_t hash) {
    size_t mask;
    size_t i;
    if (table->entry_cap == 0) {
        return NULL;
    }
    mask = table->entry_cap - 1u;
    i = (size_t)hash & mask;
    for (;;) {
        LiraTableEntry *entry = &table->entries[i];
        if (entry->state == 0u) {
            return NULL;
        }
        if (entry->state == 1u && lira_value_equal(entry->key, key)) {
            return entry;
        }
        i = (i + 1u) & mask;
    }
}

static void table_hash_remove(LiraTable *table, LiraValue key) {
    LiraTableEntry *entry = hash_find(table, key, value_hash(key));
    if (entry) {
        entry->state = 2u;
        entry->key = lira_value_nil();
        entry->value = lira_value_nil();
        table->entry_count--;
    }
}

int lira_table_get(const LiraTable *table, LiraValue key, LiraValue *out) {
    LiraTableEntry *entry;
    if (!table || !out) {
        return 0;
    }
    if (key.type == LIRA_VAL_NIL) {
        return 0;
    }
    if (key.type == LIRA_VAL_NUMBER) {
        double d = key.as.number;
        if (d != d) {
            return 0;
        }
        if (d >= 1.0 && (double)table->array_len >= d) {
            size_t index = (size_t)d;
            if ((double)index == d) {
                LiraValue value = table->array[index - 1u];
                if (value.type != LIRA_VAL_NIL) {
                    *out = value;
                    return 1;
                }
                return 0;
            }
        }
    }
    entry = hash_find(table, key, value_hash(key));
    if (!entry) {
        return 0;
    }
    if (entry->value.type == LIRA_VAL_NIL) {
        return 0;
    }
    *out = entry->value;
    return 1;
}

int lira_table_iterate(const LiraTable *table, size_t *cursor, LiraValue *key,
                       LiraValue *value) {
    while (*cursor < table->array_len) {
        size_t i = (*cursor)++;
        if (table->array[i].type != LIRA_VAL_NIL) {
            *key = lira_value_number((double)(i + 1u));
            *value = table->array[i];
            return 1;
        }
    }
    while (*cursor - table->array_len < table->entry_cap) {
        const LiraTableEntry *entry =
            &table->entries[(*cursor)++ - table->array_len];
        if (entry->state == 1u) {
            *key = entry->key;
            *value = entry->value;
            return 1;
        }
    }
    return 0;
}

int lira_table_cursor(const LiraTable *table, LiraValue key, size_t *cursor) {
    const LiraTableEntry *entry;
    if (key.type == LIRA_VAL_NIL) {
        *cursor = 0;
        return 1;
    }
    if (key.type == LIRA_VAL_NUMBER && key.as.number >= 1.0 &&
        key.as.number <= (double)table->array_len) {
        *cursor = (size_t)key.as.number;
        return 1;
    }
    entry = hash_find(table, key, value_hash(key));
    if (entry) {
        *cursor = table->array_len + (size_t)(entry - table->entries) + 1u;
        return 1;
    }
    if (key.type == LIRA_VAL_NUMBER && key.as.number >= 1.0 &&
        key.as.number <= (double)table->array_cap) {
        *cursor = table->array_len; /* the array shrank under the loop */
        return 1;
    }
    return 0;
}

static int table_hash_set(LiraGCState *gc, LiraTable *table, LiraValue key,
                          LiraValue value) {
    uint32_t hash;
    LiraTableEntry *found;
    if (key.type == LIRA_VAL_STRING && key.as.string.owner == NULL) {
        LiraString *owned;
        /* Overwriting an existing field must not allocate a new key. */
        if (value.type != LIRA_VAL_NIL) {
            found = hash_find(table, key, value_hash(key));
            if (found) {
                found->value = value;
                return 1;
            }
        }
        owned = lira_string_new(gc, key.as.string.data,
                                key.as.string.length);
        if (!owned) {
            return 0;
        }
        key = lira_value_owned_string(owned);
    }
    hash = value_hash(key);
    if (value.type == LIRA_VAL_NIL) {
        found = hash_find(table, key, hash);
        if (found) {
            found->state = 2u;
            found->key = lira_value_nil();
            found->value = lira_value_nil();
            table->entry_count--;
        }
        return 1;
    }
    if (table->entry_cap == 0 ||
        (table->entry_used + 1u) * 4u > table->entry_cap * 3u) {
        size_t new_capacity = table->entry_cap == 0 ? 8u : table->entry_cap * 2u;
        LiraTableEntry *fresh;
        size_t i;
        if (new_capacity < table->entry_cap ||
            new_capacity > ((size_t)-1) / sizeof(LiraTableEntry)) {
            return 0;
        }
        fresh = (LiraTableEntry *)calloc(new_capacity, sizeof(LiraTableEntry));
        if (!fresh) {
            return 0;
        }
        for (i = 0; i < table->entry_cap; i++) {
            LiraTableEntry *old = &table->entries[i];
            if (old->state == 1u) {
                size_t mask = new_capacity - 1u;
                size_t j = (size_t)value_hash(old->key) & mask;
                while (fresh[j].state == 1u) {
                    j = (j + 1u) & mask;
                }
                fresh[j] = *old;
            }
        }
        free(table->entries);
        gc_account(gc, &table->gc, table->entry_cap * sizeof(LiraTableEntry),
                   new_capacity * sizeof(LiraTableEntry));
        table->entries = fresh;
        table->entry_cap = new_capacity;
        table->entry_used = table->entry_count;
    }
    {
        size_t mask = table->entry_cap - 1u;
        size_t i = (size_t)hash & mask;
        LiraTableEntry *slot = NULL;
        for (;;) {
            LiraTableEntry *entry = &table->entries[i];
            if (entry->state == 0u) {
                if (!slot) {
                    slot = entry;
                }
                break;
            }
            if (entry->state == 2u) {
                if (!slot) {
                    slot = entry;
                }
            } else if (lira_value_equal(entry->key, key)) {
                entry->value = value;
                return 1;
            }
            i = (i + 1u) & mask;
        }
        if (slot->state == 0u) {
            table->entry_used++;
        }
        slot->state = 1u;
        slot->key = key;
        slot->value = value;
        table->entry_count++;
    }
    return 1;
}

int lira_table_set(LiraGCState *gc, LiraTable *table, LiraValue key,
                   LiraValue value) {
    if (key.type == LIRA_VAL_NUMBER) {
        double d = key.as.number;
        if (d != d) {
            return 1;
        }
        if (d == 0.0) {
            d = 0.0;
            key.as.number = 0.0;
        }
        /* Only keys that can land in the array part (1..array_len + 1) are
         * converted to size_t; larger values would overflow a 32-bit size_t
         * (undefined behavior) and belong to the hash part anyway. */
        if (d >= 1.0 && d <= (double)table->array_len + 1.0) {
            size_t k = (size_t)d;
            if ((double)k == d) {
                if (k <= table->array_len) {
                    table->array[k - 1u] = value;
                    if (value.type == LIRA_VAL_NIL) {
                        while (table->array_len > 0 &&
                               table->array[table->array_len - 1u].type ==
                                   LIRA_VAL_NIL) {
                            table->array_len--;
                        }
                    }
                    return 1;
                }
                if (k == table->array_len + 1u) {
                    if (value.type == LIRA_VAL_NIL) {
                        return 1;
                    }
                    if (!table_array_reserve(gc, table, k)) {
                        return 0;
                    }
                    table->array[k - 1u] = value;
                    table->array_len = k;
                    for (;;) {
                        LiraValue next_key =
                            lira_value_number((double)(table->array_len + 1u));
                        LiraValue next_value;
                        if (!lira_table_get(table, next_key, &next_value)) {
                            break;
                        }
                        if (!table_array_reserve(gc, table,
                                                 table->array_len + 1u)) {
                            return 0;
                        }
                        table->array[table->array_len] = next_value;
                        table->array_len++;
                        table_hash_remove(table, next_key);
                    }
                    return 1;
                }
            }
        }
    }
    return table_hash_set(gc, table, key, value);
}
