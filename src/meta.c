/* Metatables: finding metamethods and running them.
 *
 * Metamethods are called from the middle of an instruction or a builtin, so
 * the call recurses through lira_vm_call (bounded by
 * LIRA_MAX_NATIVE_DEPTH). Operands must be GC-rooted by the caller. */
#include <stdlib.h>
#include <string.h>

#include "interp_internal.h"

#define MAX_CHAIN 200 /* __index / __newindex tables followed in a row */

static const char *const NAMES[LIRA_MM_COUNT] = {
    "__index", "__newindex", "__call",     "__eq",   "__lt",
    "__le",    "__len",      "__concat",   "__add",  "__sub",
    "__mul",   "__div",      "__idiv",     "__mod",  "__pow",
    "__unm",   "__tostring", "__metatable", "__pairs"};

int lira_meta_open(LiraInterpreter *vm) {
    int i;
    for (i = 0; i < LIRA_MM_COUNT; i++) {
        LiraString *name =
            lira_string_fixed(&vm->gc, NAMES[i], strlen(NAMES[i]));
        if (!name) {
            return 0;
        }
        vm->meta_names[i] = lira_value_string(name);
    }
    {
        LiraString *init = lira_string_fixed(&vm->gc, "init", 4u);
        if (!init) {
            return 0;
        }
        vm->init_name = lira_value_string(init);
    }
    return 1;
}

LiraValue lira_meta_field(const LiraInterpreter *vm, const LiraTable *mt,
                          LiraMetaEvent event) {
    return mt ? lira_table_read_field(mt, vm->meta_names[event])
              : lira_value_nil();
}

LiraValue lira_meta_of(const LiraInterpreter *vm, LiraValue v,
                       LiraMetaEvent event) {
    return v.type == LIRA_VAL_TABLE
               ? lira_meta_field(vm, v.as.table->meta, event)
               : lira_value_nil();
}

static int is_function(LiraValue v) {
    return v.type == LIRA_VAL_CLOSURE || v.type == LIRA_VAL_NATIVE ||
           v.type == LIRA_VAL_CFUNC;
}

int lira_is_callable(const LiraInterpreter *vm, LiraValue v) {
    return is_function(v) || (v.type == LIRA_VAL_TABLE && v.as.table->klass) ||
           is_function(lira_meta_of(vm, v, LIRA_MM_CALL));
}

int lira_class_new(LiraInterpreter *vm, LiraTable *parent, LiraValue *slot) {
    LiraTable *cls = lira_table_new(&vm->gc);
    int i;
    if (!cls) {
        return 0;
    }
    *slot = lira_value_table(cls); /* rooted before anything else */
    cls->klass = (LiraClassInfo *)malloc(sizeof *cls->klass);
    if (!cls->klass) {
        return 0;
    }
    cls->klass->constants = NULL;
    cls->klass->construct = lira_value_nil();
    cls->klass->defaults = lira_value_nil();
    cls->klass->size_hint = 0;
    if (!lira_table_set(&vm->gc, cls, vm->meta_names[LIRA_MM_INDEX], *slot)) {
        return 0;
    }
    if (!parent) {
        return 1;
    }
    /* Metamethods are read from the metatable itself, never through
     * __index, so a subclass gets its own copies. */
    for (i = 0; i < LIRA_MM_COUNT; i++) {
        LiraValue inherited = lira_meta_field(vm, parent, (LiraMetaEvent)i);
        if (i != LIRA_MM_INDEX && inherited.type != LIRA_VAL_NIL &&
            !lira_table_set(&vm->gc, cls, vm->meta_names[i], inherited)) {
            return 0;
        }
    }
    if (parent->klass) {
        cls->klass->constants = parent->klass->constants;
        cls->klass->defaults = parent->klass->defaults;
    }
    cls->meta = lira_table_new(&vm->gc);
    return cls->meta &&
           lira_table_set(&vm->gc, cls->meta, vm->meta_names[LIRA_MM_INDEX],
                          lira_value_table(parent));
}

static LiraValue raw_get(const LiraTable *t, LiraValue key) {
    LiraValue value;
    if (key.type == LIRA_VAL_STRING) {
        return lira_table_read_field(t, key);
    }
    return lira_table_get(t, key, &value) ? value : lira_value_nil();
}

int lira_class_fields(LiraInterpreter *vm, LiraTable *cls, LiraValue constants,
                      LiraValue defaults, LiraValue construct) {
    LiraClassInfo *info = cls->klass;
    const LiraTable *own;
    LiraTable *all;
    size_t i;
    /* Literal defaults can be copied in before any code runs, unless an
     * ancestor computes some: these have to come after those. */
    if (constants.type != LIRA_VAL_TABLE ||
        info->defaults.type != LIRA_VAL_NIL) {
        info->defaults = defaults;
        if (defaults.type != LIRA_VAL_NIL) {
            info->construct = construct;
        }
        return 1;
    }
    own = constants.as.table;
    if (!info->constants) {
        info->constants = own->entry_count ? constants.as.table : NULL;
        return 1;
    }
    all = lira_table_copy_fields(&vm->gc, info->constants,
                                 info->constants->entry_count +
                                     own->entry_count);
    if (!all) {
        return 0;
    }
    for (i = 0; i < own->entry_cap; i++) {
        if (own->entries[i].state == 1u &&
            !lira_table_set(&vm->gc, all, own->entries[i].key,
                            own->entries[i].value)) {
            return 0;
        }
    }
    info->constants = all;
    return 1;
}

int lira_meta_call(LiraInterpreter *vm, LiraValue handler,
                   const LiraValue *args, int n, LiraLoc loc, LiraValue *out) {
    size_t base = vm->sp;
    int i;
    if (base + (size_t)n + 1u + LIRA_STACK_MARGIN >= LIRA_STACK_SIZE) {
        lira_interp_error_at(vm, loc, "stack overflow");
        return 0;
    }
    vm->stack[base] = handler;
    for (i = 0; i < n; i++) {
        vm->stack[base + 1u + (size_t)i] = args[i];
    }
    vm->sp = base + 1u + (size_t)n;
    if (lira_vm_call(vm, base, n, 1) < 0) {
        if (vm->error->line == 0) { /* not raised inside Lira code */
            vm->error->line = loc.line;
            vm->error->column = loc.column;
            lira_vm_error_source(vm);
        }
        return 0;
    }
    if (out) {
        *out = vm->stack[base];
    }
    vm->sp = base;
    return 1;
}

int lira_meta_lookup(const LiraInterpreter *vm, const LiraTable *t,
                     LiraValue key, LiraValue *out) {
    LiraValue value = lira_value_nil();
    int depth;
    for (depth = 0; value.type == LIRA_VAL_NIL && t->meta; depth++) {
        LiraValue next = lira_meta_field(vm, t->meta, LIRA_MM_INDEX);
        if (next.type == LIRA_VAL_NIL) {
            break;
        }
        if (next.type != LIRA_VAL_TABLE || depth >= MAX_CHAIN) {
            return 0;
        }
        t = next.as.table;
        value = raw_get(t, key);
    }
    *out = value;
    return 1;
}

int lira_meta_index(LiraInterpreter *vm, LiraValue object, LiraValue key,
                    LiraLoc loc, LiraValue *out) {
    int depth;
    for (depth = 0; depth < MAX_CHAIN; depth++) {
        LiraValue next = lira_meta_of(vm, object, LIRA_MM_INDEX);
        const LiraTable *table;
        LiraValue value;
        if (next.type == LIRA_VAL_NIL) {
            *out = lira_value_nil();
            return 1;
        }
        if (is_function(next)) {
            LiraValue args[2];
            args[0] = object;
            args[1] = key;
            return lira_meta_call(vm, next, args, 2, loc, out);
        }
        object = next;
        table = lira_indexable(vm, object);
        if (!table) {
            lira_interp_error_at(vm, loc, "attempt to index a %s value",
                                 lira_value_type_name(object.type));
            return 0;
        }
        value = raw_get(table, key);
        if (value.type != LIRA_VAL_NIL || object.type != LIRA_VAL_TABLE) {
            *out = value;
            return 1;
        }
    }
    lira_interp_error_at(vm, loc, "'__index' chain is too long (a loop?)");
    return 0;
}

int lira_meta_intercepts(const LiraInterpreter *vm, const LiraTable *t,
                         LiraValue key) {
    return t->meta && raw_get(t, key).type == LIRA_VAL_NIL &&
           lira_meta_field(vm, t->meta, LIRA_MM_NEWINDEX).type != LIRA_VAL_NIL;
}

int lira_meta_newindex(LiraInterpreter *vm, LiraValue object, LiraValue key,
                       LiraValue value, LiraLoc loc) {
    int depth;
    for (depth = 0; depth < MAX_CHAIN; depth++) {
        LiraValue next;
        if (object.type != LIRA_VAL_TABLE) {
            lira_interp_error_at(vm, loc, "attempt to index a %s value",
                                 lira_value_type_name(object.type));
            return 0;
        }
        if (!lira_meta_intercepts(vm, object.as.table, key)) {
            if (key.type == LIRA_VAL_NIL ||
                (key.type == LIRA_VAL_NUMBER &&
                 key.as.number != key.as.number)) {
                lira_interp_error_at(vm, loc, "table index is %s",
                                     key.type == LIRA_VAL_NIL ? "nil" : "NaN");
                return 0;
            }
            if (!lira_table_set(&vm->gc, object.as.table, key, value)) {
                lira_interp_error_at(vm, loc, "out of memory");
                return 0;
            }
            return 1;
        }
        next = lira_meta_of(vm, object, LIRA_MM_NEWINDEX);
        if (is_function(next)) {
            LiraValue args[3];
            args[0] = object;
            args[1] = key;
            args[2] = value;
            return lira_meta_call(vm, next, args, 3, loc, NULL);
        }
        object = next;
    }
    lira_interp_error_at(vm, loc, "'__newindex' chain is too long (a loop?)");
    return 0;
}

/* The handler of the first operand that has one. */
static LiraValue either(const LiraInterpreter *vm, LiraValue a, LiraValue b,
                        LiraMetaEvent event) {
    LiraValue handler = lira_meta_of(vm, a, event);
    return handler.type != LIRA_VAL_NIL ? handler : lira_meta_of(vm, b, event);
}

int lira_meta_arith(LiraInterpreter *vm, LiraMetaEvent event, LiraValue a,
                    LiraValue b, LiraLoc loc, LiraValue *out) {
    LiraValue handler = either(vm, a, b, event);
    LiraValue args[2];
    if (handler.type == LIRA_VAL_NIL) {
        lira_interp_error_at(
            vm, loc, "attempt to perform arithmetic on a %s value",
            lira_value_type_name(a.type != LIRA_VAL_NUMBER ? a.type : b.type));
        return 0;
    }
    args[0] = a;
    args[1] = b;
    return lira_meta_call(vm, handler, args, 2, loc, out);
}

int lira_meta_compare(LiraInterpreter *vm, LiraBinaryOp op, LiraValue a,
                      LiraValue b, LiraLoc loc, LiraValue *out) {
    int swap = op == LIRA_BINOP_GT || op == LIRA_BINOP_GE;
    int strict = op == LIRA_BINOP_LT || op == LIRA_BINOP_GT;
    LiraValue handler = lira_value_nil();
    LiraValue args[2];
    LiraValue result;
    args[0] = swap ? b : a; /* a > b is b < a */
    args[1] = swap ? a : b;
    if (a.type == LIRA_VAL_TABLE || b.type == LIRA_VAL_TABLE) {
        handler = either(vm, args[0], args[1],
                         strict ? LIRA_MM_LT : LIRA_MM_LE);
    }
    if (handler.type == LIRA_VAL_NIL) {
        return lira_op_compare(vm, op, a, b, loc, out);
    }
    if (!lira_meta_call(vm, handler, args, 2, loc, &result)) {
        return 0;
    }
    *out = lira_value_bool(lira_value_is_truthy(result));
    return 1;
}

int lira_meta_concat(LiraInterpreter *vm, LiraValue a, LiraValue b,
                     LiraLoc loc, LiraValue *out) {
    if (a.type == LIRA_VAL_TABLE || b.type == LIRA_VAL_TABLE) {
        LiraValue handler = either(vm, a, b, LIRA_MM_CONCAT);
        if (handler.type != LIRA_VAL_NIL) {
            LiraValue args[2];
            args[0] = a;
            args[1] = b;
            return lira_meta_call(vm, handler, args, 2, loc, out);
        }
    }
    return lira_op_concat(vm, a, b, loc, out);
}

int lira_meta_equal(LiraInterpreter *vm, LiraValue a, LiraValue b,
                    LiraLoc loc, int *equal) {
    LiraValue handler = either(vm, a, b, LIRA_MM_EQ);
    LiraValue args[2];
    LiraValue result;
    if (handler.type == LIRA_VAL_NIL) {
        return 1;
    }
    args[0] = a;
    args[1] = b;
    if (!lira_meta_call(vm, handler, args, 2, loc, &result)) {
        return 0;
    }
    *equal = lira_value_is_truthy(result);
    return 1;
}
