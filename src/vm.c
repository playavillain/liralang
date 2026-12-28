/* Stack-based bytecode interpreter. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "interp_internal.h"
#include "jit.h"

static LiraValue *upvalue_ref(LiraInterpreter *vm, LiraUpvalue *upvalue) {
    return upvalue->is_open ? &vm->stack[upvalue->slot] : &upvalue->closed;
}

void lira_vm_close_upvalues(LiraInterpreter *vm, size_t from) {
    while (vm->open && vm->open->slot >= from) {
        LiraUpvalue *upvalue = vm->open;
        upvalue->closed = vm->stack[upvalue->slot];
        upvalue->is_open = 0;
        vm->open = upvalue->next_open;
    }
}

static LiraUpvalue *capture(LiraInterpreter *vm, size_t slot) {
    LiraUpvalue **link = &vm->open;
    LiraUpvalue *upvalue;
    while (*link && (*link)->slot > slot) {
        link = &(*link)->next_open;
    }
    if (*link && (*link)->slot == slot) {
        return *link;
    }
    /* May collect; open upvalues are roots, so `link` stays valid. */
    upvalue = lira_upvalue_new(&vm->gc, slot);
    if (upvalue) {
        upvalue->next_open = *link;
        *link = upvalue;
    }
    return upvalue;
}

void lira_vm_error_source(LiraInterpreter *vm) {
    const char *source;
    size_t n;
    if (vm->nframes <= 0) {
        return;
    }
    source = vm->frames[vm->nframes - 1].proto->source;
    if (!source) {
        vm->error->source[0] = '\0';
        return;
    }
    n = strlen(source);
    if (n >= sizeof vm->error->source) { /* keep the file name end */
        source += n - (sizeof vm->error->source - 4u);
        snprintf(vm->error->source, sizeof vm->error->source, "...%s", source);
    } else {
        memcpy(vm->error->source, source, n + 1u);
    }
}

static int is_bad_key(LiraInterpreter *vm, LiraValue key, LiraLoc loc) {
    if (key.type == LIRA_VAL_NIL) {
        lira_interp_error_at(vm, loc, "table index is nil");
        return 1;
    }
    if (key.type == LIRA_VAL_NUMBER && key.as.number != key.as.number) {
        lira_interp_error_at(vm, loc, "table index is NaN");
        return 1;
    }
    return 0;
}

/* Counts a call or loop iteration and compiles the prototype once hot. */
LIRA_INLINE void heat(LiraInterpreter *vm, LiraProto *proto) {
    if (proto->jit || proto->heat > vm->jit_threshold || !vm->jit_enabled) {
        return;
    }
    if (proto->heat++ == vm->jit_threshold) {
        proto->jit = lira_jit_compile(proto);
        if (proto->jit) {
            vm->jit_compiled++;
        }
    }
}

/* Moves `n` results down to `dst`, padded or cut to `want` (-1 = all).
 * Returns how many are there now. */
static int place(LiraValue *dst, const LiraValue *src, int n, int want) {
    int i;
    if (want < 0) {
        want = n;
    }
    if (n > 0 && want > 0) {
        memmove(dst, src, (size_t)(n < want ? n : want) * sizeof(LiraValue));
    }
    for (i = n; i < want; i++) {
        dst[i] = lira_value_nil();
    }
    return want;
}

/* object[key] after a raw miss on a table with a metatable. */
static int index_miss(LiraInterpreter *vm, LiraValue object, LiraValue key,
                      LiraLoc loc, LiraValue *value) {
    return lira_meta_lookup(vm, object.as.table, key, value) ||
           lira_meta_index(vm, object, key, loc, value);
}

static int precall(LiraInterpreter *vm, size_t func, int nargs, int want,
                   LiraLoc loc, int *count);

/* Calls the class in stack[func]. The instance takes its place as the result
 * and is passed to the constructor, whose own results are dropped. Returns as
 * precall does. */
static int construct(LiraInterpreter *vm, size_t func, int nargs, int want,
                     LiraLoc loc, int *count) {
    LiraValue *base = &vm->stack[func];
    LiraTable *cls = base->as.table;
    LiraValue target = cls->klass->construct;
    LiraTable *object;
    if (func + (size_t)nargs + 3u + LIRA_STACK_MARGIN > LIRA_STACK_SIZE) {
        lira_interp_error_at(vm, loc, "stack overflow");
        return 0;
    }
    vm->sp = func + 1u + (size_t)nargs;
    if (target.type == LIRA_VAL_NIL) {
        target = lira_table_read_field(cls, vm->init_name);
        if (target.type == LIRA_VAL_NIL && cls->meta &&
            !index_miss(vm, *base, vm->init_name, loc, &target)) {
            return 0;
        }
    }
    if (target.type != LIRA_VAL_NIL) {
        /* [class args...] -> [class init nil args...], so that the
         * allocation below finds everything rooted. */
        memmove(base + 3, base + 1, (size_t)nargs * sizeof(LiraValue));
        base[1] = target;
        base[2] = lira_value_nil();
        vm->sp += 2u;
    }
    object = cls->klass->constants
                 ? lira_table_copy_fields(&vm->gc, cls->klass->constants,
                                          cls->klass->size_hint)
                 : lira_table_new_sized(&vm->gc, 0, cls->klass->size_hint);
    if (!object) {
        lira_interp_error_at(vm, loc, "out of memory");
        return 0;
    }
    object->meta = cls;
    *base = lira_value_table(object);
    if (target.type == LIRA_VAL_NIL) {
        *count = place(base, base, 1, want);
        return 2;
    }
    base[2] = *base;
    if (target.type == LIRA_VAL_CLOSURE && target.as.closure->proto) {
        LiraFrame *frame;
        if (!precall(vm, func + 1u, nargs + 1, want, loc, count)) {
            return 0;
        }
        frame = &vm->frames[vm->nframes - 1];
        frame->ret = func;
        frame->construct = 1;
        return 1;
    }
    /* A builtin or a callable object as `init`. */
    if (lira_vm_call(vm, func + 1u, nargs + 1, 0) < 0) {
        if (vm->error->line == 0) {
            vm->error->line = loc.line;
            vm->error->column = loc.column;
            lira_vm_error_source(vm);
        }
        return 0;
    }
    *count = place(base, base, 1, want);
    return 2;
}

/* Starts a call of stack[func]. Returns 1 when a frame was pushed, 2 when a
 * builtin already ran (its results are in place, *count of them), 0 on error. */
static int precall(LiraInterpreter *vm, size_t func, int nargs, int want,
                   LiraLoc loc, int *count) {
    LiraValue *callee = &vm->stack[func];
    if (callee->type == LIRA_VAL_TABLE && callee->as.table->klass) {
        return construct(vm, func, nargs, want, loc, count);
    }
    if (callee->type == LIRA_VAL_TABLE && lira_is_callable(vm, *callee)) {
        /* __call: the table becomes the handler's first argument. */
        if (func + (size_t)nargs + 2u + LIRA_STACK_MARGIN > LIRA_STACK_SIZE) {
            lira_interp_error_at(vm, loc, "stack overflow");
            return 0;
        }
        memmove(callee + 1, callee,
                ((size_t)nargs + 1u) * sizeof(LiraValue));
        *callee = lira_meta_of(vm, callee[1], LIRA_MM_CALL);
        nargs++;
    }
    if (callee->type == LIRA_VAL_CLOSURE && callee->as.closure->proto) {
        /* Protos are owned by the interpreter, never const. */
        LiraProto *proto = (LiraProto *)callee->as.closure->proto;
        LiraFrame *frame;
        size_t base = func + 1u;
        int params = (int)proto->param_count;
        int extra = 0;
        if (vm->nframes > LIRA_VM_MAX_DEPTH - 1 ||
            base + (size_t)nargs + proto->max_stack + LIRA_STACK_MARGIN >
                LIRA_STACK_SIZE) {
            lira_interp_error_at(vm, loc, "stack overflow");
            return 0;
        }
        while (nargs < params) {
            vm->stack[base + (size_t)nargs++] = lira_value_nil();
        }
        if (proto->is_vararg) {
            /* Rearrange [params][extra] into [extra][params]. */
            extra = nargs - params;
            if (extra > 0) {
                LiraValue *args = &vm->stack[base];
                int i, j, pass;
                int from[3] = {0, params, 0};
                int to[3] = {params, nargs, nargs};
                for (pass = 0; pass < 3; pass++) { /* rotate by reversals */
                    for (i = from[pass], j = to[pass] - 1; i < j; i++, j--) {
                        LiraValue swap = args[i];
                        args[i] = args[j];
                        args[j] = swap;
                    }
                }
            }
            base += (size_t)extra;
        }
        frame = &vm->frames[vm->nframes++];
        frame->proto = proto;
        frame->closure = callee->as.closure;
        frame->ip = proto->code;
        frame->base = base;
        frame->ret = func;
        frame->want = want;
        frame->nvarargs = extra;
        frame->construct = 0;
        heat(vm, proto);
        return 1;
    }
    if (callee->type == LIRA_VAL_NATIVE || callee->type == LIRA_VAL_CFUNC) {
        int n;
        vm->sp = func + 1u + (size_t)nargs;
        if (vm->sp + LIRA_STACK_MARGIN > LIRA_STACK_SIZE) {
            lira_interp_error_at(vm, loc, "stack overflow");
            return 0;
        }
        n = callee->type == LIRA_VAL_NATIVE
                ? callee->as.native->fn(vm, nargs, callee + 1)
                : lira_ffi_call(vm, callee->as.cfunc, nargs, callee + 1);
        if (n < 0) {
            if (vm->error->line == 0) { /* raised by the builtin itself */
                vm->error->line = loc.line;
                vm->error->column = loc.column;
                lira_vm_error_source(vm);
            }
            return 0;
        }
        *count = place(callee, callee + 1, n, want);
        return 2;
    }
    if (callee->type == LIRA_VAL_CLOSURE) {
        lira_interp_error_at(vm, loc,
                             "cannot call a tree-walker function from here");
        return 0;
    }
    lira_interp_error_at(vm, loc, "attempt to call a %s value",
                         lira_value_type_name(callee->type));
    return 0;
}

/* Remembers how many fields a constructor set, to size the next instance. */
static void note_size(LiraValue instance) {
    const LiraTable *object = instance.as.table;
    if (instance.type == LIRA_VAL_TABLE && object->meta &&
        object->meta->klass) {
        size_t n = object->entry_count;
        object->meta->klass->size_hint = n < 64u ? n : 64u;
    }
}

/* Runs frames until only `entry` of them remain. */
static int execute(LiraInterpreter *vm, int entry) {
    LiraFrame *frame;
    const LiraInstr *ip;
    const LiraValue *k;
    LiraValue *slots;
    LiraValue *top;
    LiraInstr instr;
    const LiraJit *native; /* native code of the running function, or NULL */
    int count;

/* Call after anything that may change the frame or compile it. */
#define NATIVE() (native = vm->jit_enabled ? frame->proto->jit : NULL)
#define LOAD()                              \
    do {                                    \
        frame = &vm->frames[vm->nframes - 1]; \
        ip = frame->ip;                     \
        k = frame->proto->constants;        \
        slots = vm->stack + frame->base;    \
        NATIVE();                           \
    } while (0)

    LOAD();
    top = slots + frame->proto->param_count;

#define LOC (frame->proto->locs[ip - 1 - frame->proto->code])
/* Publish the live stack height before anything that may collect garbage. */
#define SYNC() (vm->sp = (size_t)(top - vm->stack))
#define THROW(...)                                  \
    do {                                            \
        lira_interp_error_at(vm, LOC, __VA_ARGS__); \
        return 0;                                   \
    } while (0)
/* Runs something that may call Lira code (a metamethod). */
#define META(call)              \
    do {                        \
        SYNC();                 \
        if (!(call)) {          \
            return 0;           \
        }                       \
        NATIVE();               \
    } while (0)
#define HAS_META(v) ((v).type == LIRA_VAL_TABLE && (v).as.table->meta)
#define SET_NUMBER(dst, n)         \
    do {                           \
        double result_ = (n);      \
        (dst).type = LIRA_VAL_NUMBER; \
        (dst).as.number = result_; \
    } while (0)
#define SET_BOOL(dst, v)         \
    do {                         \
        int result_ = (v);       \
        (dst).type = LIRA_VAL_BOOL; \
        (dst).as.boolean = result_; \
    } while (0)
#define ARITH(event, expression)                                 \
    do {                                                         \
        double a, b;                                             \
        if (top[-2].type != LIRA_VAL_NUMBER ||                   \
            top[-1].type != LIRA_VAL_NUMBER) {                   \
            META(lira_meta_arith(vm, event, top[-2], top[-1], LOC, \
                                 &top[-2]));                     \
            top--;                                               \
            break;                                               \
        }                                                        \
        a = top[-2].as.number;                                   \
        b = top[-1].as.number;                                   \
        top--;                                                   \
        SET_NUMBER(top[-1], expression);                         \
    } while (0)
#define ARITH_K(event, expression)                               \
    do {                                                         \
        double a, b = k[LIRA_ARG(instr)].as.number;              \
        if (top[-1].type != LIRA_VAL_NUMBER) {                   \
            META(lira_meta_arith(vm, event, top[-1],             \
                                 k[LIRA_ARG(instr)], LOC, &top[-1])); \
            break;                                               \
        }                                                        \
        a = top[-1].as.number;                                   \
        SET_NUMBER(top[-1], expression);                         \
    } while (0)
/* A comparison followed by OP_JUMPIFNOT branches without storing a bool. */
#define BRANCH(result, pops)                                  \
    do {                                                      \
        if (!(result)) {                                      \
            ip = frame->proto->code + LIRA_ARG(*ip);          \
        } else {                                              \
            ip++;                                             \
        }                                                     \
        top -= (pops);                                        \
    } while (0)
#define COMPARE(binop, cop)                                             \
    do {                                                                \
        if (top[-2].type == LIRA_VAL_NUMBER &&                          \
            top[-1].type == LIRA_VAL_NUMBER) {                          \
            if (LIRA_OPCODE(*ip) == OP_JUMPIFNOT) {                     \
                BRANCH(top[-2].as.number cop top[-1].as.number, 2);     \
                break;                                                  \
            }                                                           \
            SET_BOOL(top[-2], top[-2].as.number cop top[-1].as.number); \
        } else {                                                        \
            META(lira_meta_compare(vm, binop, top[-2], top[-1], LOC,    \
                                   &top[-2]));                          \
        }                                                               \
        top--;                                                          \
    } while (0)
#define COMPARE_K(binop, cop)                                          \
    do {                                                               \
        if (top[-1].type == LIRA_VAL_NUMBER) {                         \
            if (LIRA_OPCODE(*ip) == OP_JUMPIFNOT) {                    \
                BRANCH(top[-1].as.number cop                           \
                           k[LIRA_ARG(instr)].as.number, 1);           \
                break;                                                 \
            }                                                          \
            SET_BOOL(top[-1],                                          \
                     top[-1].as.number cop k[LIRA_ARG(instr)].as.number); \
        } else {                                                       \
            META(lira_meta_compare(vm, binop, top[-1],                 \
                                   k[LIRA_ARG(instr)], LOC, &top[-1])); \
        }                                                              \
    } while (0)

    for (;;) {
        /* Native code runs as far as it can; the instruction it stops at is
         * then interpreted below. */
        if (native) {
            size_t at = (size_t)(ip - frame->proto->code);
            if (lira_jit_can_enter(native, at)) {
                at = lira_jit_run(native, vm, frame->closure, slots, at);
                ip = frame->proto->code + at;
                top = slots + frame->proto->depths[at];
            }
        }
        instr = *ip++;
        switch ((LiraOpcode)LIRA_OPCODE(instr)) {
            case OP_CONST:
                *top++ = k[LIRA_ARG(instr)];
                break;
            case OP_NIL:
                *top++ = lira_value_nil();
                break;
            case OP_TRUE:
                *top++ = lira_value_bool(1);
                break;
            case OP_FALSE:
                *top++ = lira_value_bool(0);
                break;
            case OP_POP:
                top -= LIRA_ARG(instr);
                break;
            case OP_GETLOCAL:
                *top++ = slots[LIRA_ARG(instr)];
                break;
            case OP_SETLOCAL:
                slots[LIRA_ARG(instr)] = *--top;
                break;
            case OP_GETUPVAL:
                *top++ = *upvalue_ref(
                    vm, frame->closure->upvalues[LIRA_ARG(instr)]);
                break;
            case OP_SETUPVAL:
                *upvalue_ref(vm, frame->closure->upvalues[LIRA_ARG(instr)]) =
                    *--top;
                break;
            case OP_GETGLOBAL:
                *top++ = vm->globals->bindings[LIRA_ARG(instr)].value;
                break;
            case OP_SETGLOBAL:
                vm->globals->bindings[LIRA_ARG(instr)].value = *--top;
                break;
            case OP_CLOSE:
                lira_vm_close_upvalues(vm, frame->base + LIRA_ARG(instr));
                top = slots + LIRA_ARG(instr);
                break;
            case OP_NEWTABLE: {
                LiraTable *table;
                SYNC();
                table = lira_table_new_sized(&vm->gc, LIRA_B(instr),
                                             LIRA_C(instr));
                if (!table) THROW("out of memory");
                *top++ = lira_value_table(table);
                break;
            }
            case OP_SETARRAY:
                SYNC();
                if (!lira_table_set(&vm->gc, top[-2].as.table,
                                    lira_value_number((double)LIRA_ARG(instr)),
                                    top[-1])) {
                    THROW("out of memory");
                }
                top--;
                break;
            case OP_SETNAMED:
                SYNC();
                if (!lira_table_set(&vm->gc, top[-2].as.table,
                                    k[LIRA_ARG(instr)], top[-1])) {
                    THROW("out of memory");
                }
                top--;
                break;
            case OP_SETPAIR:
                if (is_bad_key(vm, top[-2], LOC)) return 0;
                SYNC();
                if (!lira_table_set(&vm->gc, top[-3].as.table, top[-2],
                                    top[-1])) {
                    THROW("out of memory");
                }
                top -= 2;
                break;
            case OP_CHECKTABLE:
                if (top[-1].type != LIRA_VAL_TABLE) {
                    THROW("attempt to index a %s value",
                          lira_value_type_name(top[-1].type));
                }
                break;
            case OP_GETINDEX: {
                LiraValue value = lira_value_nil();
                const LiraTable *table;
                if (top[-2].type == LIRA_VAL_TABLE) {
                    const LiraValue *item =
                        lira_table_item(top[-2].as.table, top[-1]);
                    if (item && item->type != LIRA_VAL_NIL) {
                        top--;
                        top[-1] = *item;
                        break;
                    }
                }
                table = lira_indexable(vm, top[-2]);
                if (!table) {
                    THROW("attempt to index a %s value",
                          lira_value_type_name(top[-2].type));
                }
                if (!lira_table_get(table, top[-1], &value)) {
                    value = lira_value_nil();
                }
                if (value.type == LIRA_VAL_NIL && HAS_META(top[-2])) {
                    META(index_miss(vm, top[-2], top[-1], LOC, &value));
                }
                top--;
                top[-1] = value;
                break;
            }
            case OP_GETFIELD: {
                const LiraTable *table = lira_indexable(vm, top[-1]);
                LiraValue value;
                if (!table) {
                    THROW("attempt to index a %s value",
                          lira_value_type_name(top[-1].type));
                }
                value = lira_table_read_field(table, k[LIRA_ARG(instr)]);
                if (value.type == LIRA_VAL_NIL && HAS_META(top[-1])) {
                    META(index_miss(vm, top[-1], k[LIRA_ARG(instr)], LOC,
                                    &value));
                }
                top[-1] = value;
                break;
            }
            case OP_SETINDEX: /* value object key */
                if (top[-2].type != LIRA_VAL_TABLE) {
                    THROW("attempt to index a %s value",
                          lira_value_type_name(top[-2].type));
                }
                {
                    LiraValue *item =
                        lira_table_item(top[-2].as.table, top[-1]);
                    if (item && top[-3].type != LIRA_VAL_NIL &&
                        (item->type != LIRA_VAL_NIL ||
                         !top[-2].as.table->meta)) {
                        *item = top[-3];
                        top -= 3;
                        break;
                    }
                }
                if (top[-2].as.table->meta) {
                    META(lira_meta_newindex(vm, top[-2], top[-1], top[-3],
                                            LOC));
                    top -= 3;
                    break;
                }
                if (is_bad_key(vm, top[-1], LOC)) return 0;
                SYNC();
                if (!lira_table_set(&vm->gc, top[-2].as.table, top[-1],
                                    top[-3])) {
                    THROW("out of memory");
                }
                top -= 3;
                break;
            case OP_SETFIELD: /* value object */
                if (top[-1].type != LIRA_VAL_TABLE) {
                    THROW("attempt to index a %s value",
                          lira_value_type_name(top[-1].type));
                }
                if (!lira_table_update_field(top[-1].as.table,
                                             k[LIRA_ARG(instr)], top[-2])) {
                    if (top[-1].as.table->meta) {
                        META(lira_meta_newindex(vm, top[-1],
                                                k[LIRA_ARG(instr)], top[-2],
                                                LOC));
                    } else {
                        SYNC();
                        if (!lira_table_set(&vm->gc, top[-1].as.table,
                                            k[LIRA_ARG(instr)], top[-2])) {
                            THROW("out of memory");
                        }
                    }
                }
                top -= 2;
                break;
            case OP_SELF: {
                const LiraTable *table = lira_indexable(vm, top[-1]);
                if (!table) {
                    THROW("attempt to index a %s value",
                          lira_value_type_name(top[-1].type));
                }
                top[0] = top[-1];
                top[-1] = lira_table_read_field(table, k[LIRA_ARG(instr)]);
                top++;
                if (top[-2].type == LIRA_VAL_NIL && HAS_META(top[-1])) {
                    META(index_miss(vm, top[-1], k[LIRA_ARG(instr)], LOC,
                                    &top[-2]));
                }
                break;
            }
            case OP_ADD: ARITH(LIRA_MM_ADD, a + b); break;
            case OP_SUB: ARITH(LIRA_MM_SUB, a - b); break;
            case OP_MUL: ARITH(LIRA_MM_MUL, a * b); break;
            case OP_DIV: ARITH(LIRA_MM_DIV, a / b); break;
            case OP_IDIV: ARITH(LIRA_MM_IDIV, floor(a / b)); break;
            case OP_MOD: ARITH(LIRA_MM_MOD, lira_mod(a, b)); break;
            case OP_POW: ARITH(LIRA_MM_POW, pow(a, b)); break;
            case OP_ADDK: ARITH_K(LIRA_MM_ADD, a + b); break;
            case OP_SUBK: ARITH_K(LIRA_MM_SUB, a - b); break;
            case OP_MULK: ARITH_K(LIRA_MM_MUL, a * b); break;
            case OP_MODK: ARITH_K(LIRA_MM_MOD, lira_mod(a, b)); break;
            case OP_CONCAT:
                SYNC(); /* both operands stay on the stack while allocating */
                if (!lira_meta_concat(vm, top[-2], top[-1], LOC, &top[-2])) {
                    return 0;
                }
                NATIVE();
                top--;
                break;
            case OP_EQ:
            case OP_NE: {
                int equal = top[-2].type == LIRA_VAL_NUMBER &&
                                    top[-1].type == LIRA_VAL_NUMBER
                                ? top[-2].as.number == top[-1].as.number
                                : lira_value_equal(top[-2], top[-1]);
                if (!equal && top[-2].type == LIRA_VAL_TABLE &&
                    top[-1].type == LIRA_VAL_TABLE &&
                    (top[-2].as.table->meta || top[-1].as.table->meta)) {
                    META(lira_meta_equal(vm, top[-2], top[-1], LOC, &equal));
                }
                if (LIRA_OPCODE(instr) == OP_NE) {
                    equal = !equal;
                }
                if (LIRA_OPCODE(*ip) == OP_JUMPIFNOT) {
                    BRANCH(equal, 2);
                    break;
                }
                SET_BOOL(top[-2], equal);
                top--;
                break;
            }
            case OP_LT: COMPARE(LIRA_BINOP_LT, <); break;
            case OP_LE: COMPARE(LIRA_BINOP_LE, <=); break;
            case OP_GT: COMPARE(LIRA_BINOP_GT, >); break;
            case OP_GE: COMPARE(LIRA_BINOP_GE, >=); break;
            case OP_LTK: COMPARE_K(LIRA_BINOP_LT, <); break;
            case OP_LEK: COMPARE_K(LIRA_BINOP_LE, <=); break;
            case OP_GTK: COMPARE_K(LIRA_BINOP_GT, >); break;
            case OP_GEK: COMPARE_K(LIRA_BINOP_GE, >=); break;
            case OP_NEG:
                if (top[-1].type != LIRA_VAL_NUMBER) {
                    META(lira_meta_arith(vm, LIRA_MM_UNM, top[-1], top[-1],
                                         LOC, &top[-1]));
                    break;
                }
                top[-1].as.number = -top[-1].as.number;
                break;
            case OP_NOT:
                SET_BOOL(top[-1], !lira_value_is_truthy(top[-1]));
                break;
            case OP_LEN:
                if (top[-1].type == LIRA_VAL_STRING) {
                    SET_NUMBER(top[-1], (double)top[-1].as.string->length);
                } else if (top[-1].type == LIRA_VAL_BUFFER) {
                    SET_NUMBER(top[-1], (double)top[-1].as.buffer->length);
                } else if (top[-1].type == LIRA_VAL_TABLE) {
                    if (top[-1].as.table->meta) {
                        LiraValue handler =
                            lira_meta_of(vm, top[-1], LIRA_MM_LEN);
                        if (handler.type != LIRA_VAL_NIL) {
                            LiraValue args[2];
                            args[0] = args[1] = top[-1];
                            META(lira_meta_call(vm, handler, args, 2, LOC,
                                                &top[-1]));
                            break;
                        }
                    }
                    SET_NUMBER(top[-1],
                               (double)top[-1].as.table->array_len);
                } else {
                    THROW("attempt to get length of a %s value",
                          lira_value_type_name(top[-1].type));
                }
                break;
            case OP_JUMP:
                if (frame->proto->code + LIRA_ARG(instr) < ip) {
                    heat(vm, frame->proto); /* back edge */
                    NATIVE();
                }
                ip = frame->proto->code + LIRA_ARG(instr);
                break;
            case OP_JUMPIFNOT:
                if (!lira_value_is_truthy(*--top)) {
                    ip = frame->proto->code + LIRA_ARG(instr);
                }
                break;
            case OP_JUMPIF:
                if (lira_value_is_truthy(*--top)) {
                    ip = frame->proto->code + LIRA_ARG(instr);
                }
                break;
            case OP_AND:
                if (!lira_value_is_truthy(top[-1])) {
                    ip = frame->proto->code + LIRA_ARG(instr);
                } else {
                    top--;
                }
                break;
            case OP_OR:
                if (lira_value_is_truthy(top[-1])) {
                    ip = frame->proto->code + LIRA_ARG(instr);
                } else {
                    top--;
                }
                break;
            case OP_FORCHECK: {
                static const char *const what[] = {"initial value", "limit",
                                                   "step"};
                size_t which = LIRA_ARG(instr);
                LiraValue value = top[(long)which - 3];
                if (value.type != LIRA_VAL_NUMBER) {
                    THROW("'for' %s must be a number", what[which]);
                }
                if (which == 2u && value.as.number == 0.0) {
                    THROW("'for' step is zero");
                }
                break;
            }
            case OP_FORTEST: {
                const LiraValue *hidden = &slots[LIRA_ARG(instr)];
                double current = hidden[0].as.number;
                double limit = hidden[1].as.number;
                if (hidden[2].as.number > 0.0 ? current <= limit
                                              : current >= limit) {
                    *top++ = hidden[0];
                    ip++; /* skip the exit jump */
                }
                break;
            }
            case OP_FORSTEP: {
                LiraValue *hidden = &slots[LIRA_ARG(instr)];
                double next = hidden[0].as.number + hidden[2].as.number;
                if (next == hidden[0].as.number) {
                    ip++; /* no progress: fall out past the back jump */
                } else {
                    hidden[0].as.number = next;
                    /* Take the back jump here instead of dispatching it. */
                    ip = frame->proto->code + LIRA_ARG(*ip);
                    heat(vm, frame->proto);
                    NATIVE();
                }
                break;
            }
            case OP_CLOSURE: {
                const LiraProto *proto =
                    frame->proto->children[LIRA_ARG(instr)];
                LiraClosure *closure;
                size_t i;
                SYNC();
                closure = lira_closure_new_proto(&vm->gc, proto);
                if (!closure) THROW("out of memory");
                *top++ = lira_value_closure(closure); /* root it first */
                SYNC();
                for (i = 0; i < proto->upvalue_count; i++) {
                    const LiraUpvalDesc *d = &proto->upvalues[i];
                    closure->upvalues[i] =
                        d->from_local
                            ? capture(vm, frame->base + d->index)
                            : frame->closure->upvalues[d->index];
                    if (!closure->upvalues[i]) THROW("out of memory");
                }
                break;
            }
            case OP_CALL: {
                LiraValue *callee = slots + LIRA_ARG(instr);
                int nargs = LIRA_B(instr) ? (int)LIRA_B(instr) - 1
                                          : (int)(top - callee) - 1;
                int want = (int)LIRA_C(instr) - 1;
                int kind;
                frame->ip = ip;
                top = callee + 1 + nargs;
                SYNC();
                kind = precall(vm, (size_t)(callee - vm->stack), nargs, want,
                               LOC, &count);
                if (kind == 0) return 0;
                if (kind == 2) {
                    top = callee + count;
                    break;
                }
                LOAD();
                top = slots + frame->proto->param_count;
                break;
            }
            case OP_RETURN: {
                LiraValue *first = slots + LIRA_ARG(instr);
                int n = LIRA_B(instr) ? (int)LIRA_B(instr) - 1
                                      : (int)(top - first);
                LiraValue *dst = vm->stack + frame->ret;
                if (vm->open && vm->open->slot >= frame->base) {
                    lira_vm_close_upvalues(vm, frame->base);
                }
                if (frame->construct) {
                    note_size(*dst);
                    count = place(dst, dst, 1, frame->want);
                } else if (n == 1 && frame->want == 1) {
                    *dst = *first;
                    count = 1;
                } else {
                    count = place(dst, first, n, frame->want);
                }
                top = dst + count;
                if (--vm->nframes == entry) {
                    SYNC();
                    return 1;
                }
                LOAD();
                break;
            }
            case OP_VARARG: {
                LiraValue *dst = slots + LIRA_ARG(instr);
                int n = frame->nvarargs;
                int want = (int)LIRA_C(instr) - 1;
                if ((size_t)(dst - vm->stack) + (size_t)n +
                        LIRA_STACK_MARGIN > LIRA_STACK_SIZE) {
                    THROW("stack overflow");
                }
                count = place(dst, slots - n, n, want);
                top = dst + count;
                break;
            }
            case OP_SETLIST: {
                LiraValue *table = slots + LIRA_ARG(instr);
                double key = (double)LIRA_B(instr);
                LiraValue *item;
                SYNC();
                for (item = table + 1; item < top; item++, key += 1.0) {
                    if (!lira_table_set(&vm->gc, table->as.table,
                                        lira_value_number(key), *item)) {
                        THROW("out of memory");
                    }
                }
                top = table + 1;
                break;
            }
            case OP_TFORPREP: {
                LiraValue *slot = slots + LIRA_ARG(instr);
                /* A table is walked with pairs(), unless it is callable and
                 * has no __pairs: then it is the iterator. */
                if (slot->type == LIRA_VAL_TABLE && !slot->as.table->klass &&
                    lira_is_callable(vm, *slot) &&
                    lira_meta_of(vm, *slot, LIRA_MM_PAIRS).type ==
                        LIRA_VAL_NIL) {
                    break;
                }
                if (slot->type == LIRA_VAL_TABLE) {
                    SYNC();
                    if (!lira_lib_pairs(vm, slot)) {
                        if (vm->error->line == 0) {
                            LiraLoc at = LOC;
                            vm->error->line = at.line;
                            vm->error->column = at.column;
                            lira_vm_error_source(vm);
                        }
                        return 0;
                    }
                    NATIVE();
                } else if (slot->type != LIRA_VAL_CLOSURE &&
                           slot->type != LIRA_VAL_CFUNC &&
                           slot->type != LIRA_VAL_NATIVE) {
                    THROW("attempt to iterate over a %s value",
                          lira_value_type_name(slot->type));
                }
                break;
            }
            case OP_TFORTEST: {
                LiraValue *hidden = slots + LIRA_ARG(instr);
                if (hidden[3].type != LIRA_VAL_NIL) {
                    hidden[2] = hidden[3];
                    ip++; /* skip the exit jump */
                }
                break;
            }
            case OP_CLASS: {
                LiraTable *parent = NULL;
                if (LIRA_ARG(instr)) {
                    if (top[-1].type != LIRA_VAL_TABLE) {
                        THROW("class parent must be a table, got %s",
                              lira_value_type_name(top[-1].type));
                    }
                    parent = top[-1].as.table;
                }
                *top++ = lira_value_nil();
                SYNC();
                if (!lira_class_new(vm, parent, &top[-1])) {
                    THROW("out of memory");
                }
                break;
            }
            case OP_DEFAULTSOF:
                top[-1] = top[-1].type == LIRA_VAL_TABLE &&
                                  top[-1].as.table->klass
                              ? top[-1].as.table->klass->defaults
                              : lira_value_nil();
                break;
            case OP_CLASSINIT:
                /* The slot is the compiler's own, so it holds the class. */
                SYNC();
                if (!lira_class_fields(vm, slots[LIRA_ARG(instr)].as.table,
                                       top[-1], slots[LIRA_B(instr)],
                                       top[-2])) {
                    THROW("out of memory");
                }
                top -= 2;
                break;
#if defined(__GNUC__) || defined(__clang__)
            default: /* the compiler emits no other opcodes */
                __builtin_unreachable();
#endif
        }
    }
}

int lira_vm_call(LiraInterpreter *vm, size_t func, int nargs, int want) {
    LiraLoc nowhere = {0, 0};
    int entry = vm->nframes;
    int count = 0;
    int kind;
    int ok = 1;
    if (vm->native_depth >= LIRA_MAX_NATIVE_DEPTH) {
        lira_throw(vm, "stack overflow");
        return -1;
    }
    vm->native_depth++;
    kind = precall(vm, func, nargs, want, nowhere, &count);
    if (kind == 1) {
        ok = execute(vm, entry);
        if (ok) {
            count = (int)(vm->sp - func);
        }
    }
    vm->native_depth--;
    if (kind == 0 || !ok) {
        return -1;
    }
    vm->sp = func + (size_t)count;
    return count;
}

int lira_vm_run(LiraInterpreter *vm, LiraProto *proto, LiraError *error) {
    LiraFrame *frame = &vm->frames[0];
    int ok;
    vm->error = error;
    vm->has_err_value = 0;
    vm->err_value = lira_value_nil();
    vm->native_depth = 0;
    if (proto->max_stack + LIRA_STACK_MARGIN > LIRA_STACK_SIZE) {
        LiraLoc nowhere = {0, 0};
        lira_interp_error_at(vm, nowhere, "stack overflow");
        return 0;
    }
    vm->stack[0] = lira_value_nil();
    frame->proto = proto;
    frame->closure = NULL;
    frame->ip = proto->code;
    frame->base = 1;
    frame->ret = 0;
    frame->want = 0;
    frame->nvarargs = 0;
    frame->construct = 0;
    vm->nframes = 1;
    vm->sp = 1;
    heat(vm, proto);
    ok = execute(vm, 0);
    /* Closures may outlive a failed run, so detach them from the stack. */
    lira_vm_close_upvalues(vm, 0);
    vm->sp = 0;
    vm->nframes = 0;
    vm->has_err_value = 0;
    vm->err_value = lira_value_nil();
    vm->error = NULL;
    return ok;
}
