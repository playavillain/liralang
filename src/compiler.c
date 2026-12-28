/* AST -> bytecode. The chunk is validated before it gets here. */
#include "bytecode.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "interp_internal.h"
#include "jit.h"

/* What a local named `super` stands for. */
enum { NOT_SUPER, SUPER_PARENT, SUPER_NONE };

typedef struct {
    const char *name; /* NULL for hidden loop slots */
    int captured;
    int super_kind;
} Local;

typedef struct Loop {
    struct Loop *parent;
    size_t base;      /* stack depth that `break` unwinds to */
    size_t *breaks;
    size_t count;
    size_t capacity;
    size_t *continues;
    size_t continue_count;
    size_t continue_capacity;
    size_t body_base;    /* stack depth that `continue` unwinds to */
    int no_continue;     /* repeat: the condition may use body locals */
} Loop;

typedef struct FuncState {
    struct FuncState *parent;
    LiraInterpreter *interp;
    LiraProto *proto;
    Local *locals;
    size_t local_count;
    size_t local_capacity;
    const char **upvalue_names;
    size_t upvalue_name_capacity;
    size_t depth;     /* current stack depth of the frame */
    Loop *loop;
    int *failed;
    LiraError *error;
} FuncState;

static void fail(FuncState *fs, LiraLoc loc, const char *message) {
    if (!*fs->failed) {
        *fs->failed = 1;
        lira_error_set(fs->error, loc.line, loc.column, "%s", message);
    }
}

static int grow(FuncState *fs, void **items, size_t *capacity, size_t need,
                size_t size) {
    size_t next = *capacity ? *capacity : 8u;
    void *grown;
    if (need <= *capacity) {
        return 1;
    }
    while (next < need) {
        next *= 2u;
    }
    grown = realloc(*items, next * size);
    if (!grown) {
        LiraLoc loc = {0, 0};
        fail(fs, loc, "out of memory");
        return 0;
    }
    *items = grown;
    *capacity = next;
    return 1;
}

static char *copy_text(const char *data, size_t length) {
    char *copy = (char *)malloc(length + 1u);
    if (copy) {
        if (length) {
            memcpy(copy, data, length);
        }
        copy[length] = '\0';
    }
    return copy;
}

void lira_proto_free(LiraProto *proto) {
    size_t i;
    if (!proto) {
        return;
    }
    for (i = 0; i < proto->child_count; i++) {
        lira_proto_free(proto->children[i]);
    }
    free(proto->code);
    free(proto->locs);
    free(proto->depths);
    lira_jit_free(proto->jit);
    free(proto->constants);
    free(proto->children);
    free(proto->upvalues);
    free(proto->name);
    free(proto);
}

/* ---- emission ------------------------------------------------------------ */

static void adjust(FuncState *fs, int delta) {
    fs->depth = (size_t)((long)fs->depth + delta);
    if (fs->depth > fs->proto->max_stack) {
        fs->proto->max_stack = fs->depth;
    }
}

/* Appends an instruction and records its effect on the stack depth. */
static size_t emit(FuncState *fs, LiraOpcode op, size_t a, int delta,
                   LiraLoc loc) {
    LiraProto *p = fs->proto;
    size_t capacity = p->capacity;
    if (a > LIRA_OPERAND_MAX || p->count >= LIRA_OPERAND_MAX) {
        fail(fs, loc, "function is too large");
        return 0;
    }
    if (!grow(fs, (void **)&p->code, &capacity, p->count + 1u,
              sizeof *p->code)) {
        return 0;
    }
    capacity = p->capacity;
    if (!grow(fs, (void **)&p->locs, &capacity, p->count + 1u,
              sizeof *p->locs)) {
        return 0;
    }
    capacity = p->capacity;
    if (!grow(fs, (void **)&p->depths, &capacity, p->count + 1u,
              sizeof *p->depths)) {
        return 0;
    }
    p->capacity = capacity;
    p->code[p->count] = LIRA_INSTR(op, a);
    p->locs[p->count] = loc;
    p->depths[p->count] = (uint32_t)fs->depth;
    adjust(fs, delta);
    return p->count++;
}

static void patch(FuncState *fs, size_t at, size_t target) {
    if (!*fs->failed) {
        LiraInstr instr = fs->proto->code[at];
        fs->proto->code[at] = LIRA_INSTR(LIRA_OPCODE(instr), target);
    }
}

static void set_bc(FuncState *fs, size_t at, size_t b, size_t c) {
    if (b > 0xFFFFu || c > 0xFFFFu) {
        LiraLoc loc = {0, 0};
        fail(fs, loc, "too many values in one expression list");
    } else if (!*fs->failed) {
        fs->proto->code[at] |= LIRA_BC(b, c);
    }
}

/* Sets the static depth after an instruction with a variable effect. */
static void set_depth(FuncState *fs, size_t depth) {
    adjust(fs, (int)((long)depth - (long)fs->depth));
}

static void patch_here(FuncState *fs, size_t at) {
    patch(fs, at, fs->proto->count);
}

static size_t add_constant(FuncState *fs, LiraValue value) {
    LiraProto *p = fs->proto;
    if (!grow(fs, (void **)&p->constants, &p->constant_capacity,
              p->constant_count + 1u, sizeof *p->constants)) {
        return 0;
    }
    p->constants[p->constant_count] = value;
    return p->constant_count++;
}

static size_t number_constant(FuncState *fs, double number) {
    LiraProto *p = fs->proto;
    size_t i;
    for (i = 0; i < p->constant_count; i++) {
        /* signbit keeps 0.0 and -0.0 apart. */
        if (p->constants[i].type == LIRA_VAL_NUMBER &&
            p->constants[i].as.number == number &&
            !signbit(p->constants[i].as.number) == !signbit(number)) {
            return i;
        }
    }
    return add_constant(fs, lira_value_number(number));
}

static size_t string_constant(FuncState *fs, const char *data, size_t length) {
    LiraProto *p = fs->proto;
    LiraString *string;
    size_t i;
    for (i = 0; i < p->constant_count; i++) {
        if (p->constants[i].type == LIRA_VAL_STRING &&
            p->constants[i].as.string->length == length &&
            memcmp(p->constants[i].as.string->data, data, length) == 0) {
            return i;
        }
    }
    string = lira_string_fixed(&fs->interp->gc, data, length);
    if (!string) {
        LiraLoc loc = {0, 0};
        fail(fs, loc, "out of memory");
        return 0;
    }
    return add_constant(fs, lira_value_string(string));
}

static size_t name_constant(FuncState *fs, const char *name) {
    return string_constant(fs, name, strlen(name));
}

/* ---- names --------------------------------------------------------------- */

static void declare_local(FuncState *fs, const char *name) {
    if (grow(fs, (void **)&fs->locals, &fs->local_capacity,
             fs->local_count + 1u, sizeof *fs->locals)) {
        fs->locals[fs->local_count].name = name;
        fs->locals[fs->local_count].captured = 0;
        fs->locals[fs->local_count].super_kind = NOT_SUPER;
        fs->local_count++;
    }
}

static int find_local(const FuncState *fs, const char *name, size_t *slot) {
    size_t i = fs->local_count;
    while (i > 0) {
        i--;
        if (fs->locals[i].name && strcmp(fs->locals[i].name, name) == 0) {
            *slot = i;
            return 1;
        }
    }
    return 0;
}

static int find_upvalue(FuncState *fs, const char *name, size_t *index) {
    LiraProto *p = fs->proto;
    LiraUpvalDesc desc;
    size_t outer;
    size_t i;
    if (!fs->parent) {
        return 0;
    }
    for (i = 0; i < p->upvalue_count; i++) {
        if (strcmp(fs->upvalue_names[i], name) == 0) {
            *index = i;
            return 1;
        }
    }
    if (find_local(fs->parent, name, &outer)) {
        fs->parent->locals[outer].captured = 1;
        desc.from_local = 1;
    } else if (find_upvalue(fs->parent, name, &outer)) {
        desc.from_local = 0;
    } else {
        return 0;
    }
    desc.index = (uint32_t)outer;
    if (!grow(fs, (void **)&p->upvalues, &p->upvalue_capacity,
              p->upvalue_count + 1u, sizeof *p->upvalues) ||
        !grow(fs, (void **)&fs->upvalue_names, &fs->upvalue_name_capacity,
              p->upvalue_count + 1u, sizeof *fs->upvalue_names)) {
        return 0;
    }
    p->upvalues[p->upvalue_count] = desc;
    fs->upvalue_names[p->upvalue_count] = name;
    *index = p->upvalue_count++;
    return 1;
}

/* Globals live in the same environment the tree-walker uses, so both modes see
 * the same values. Bindings are never removed, which keeps slots stable. */
static size_t global_slot(FuncState *fs, const char *name) {
    LiraInterpreter *interp = fs->interp;
    LiraEnv *globals = interp->globals;
    size_t length = strlen(name);
    LiraName *owned;
    size_t i;
    for (i = 0; i < globals->count; i++) {
        if (strcmp(globals->bindings[i].name, name) == 0) {
            return i;
        }
    }
    owned = (LiraName *)malloc(sizeof(LiraName) + length + 1u);
    if (owned) {
        memcpy(owned->text, name, length + 1u);
        owned->next = interp->names;
        interp->names = owned;
    }
    if (!owned || !lira_env_add(&interp->gc, globals, owned->text,
                                lira_value_nil())) {
        LiraLoc loc = {0, 0};
        fail(fs, loc, "out of memory");
        return 0;
    }
    return globals->count - 1u;
}

/* Whether `name` here means the `super` of an enclosing class. */
static int super_kind(const FuncState *fs, const char *name) {
    size_t slot;
    if (strcmp(name, "super") != 0) {
        return NOT_SUPER;
    }
    for (; fs; fs = fs->parent) {
        if (find_local(fs, name, &slot)) {
            return fs->locals[slot].super_kind;
        }
    }
    return NOT_SUPER;
}

static void load_name(FuncState *fs, const char *name, LiraLoc loc) {
    size_t index;
    if (super_kind(fs, name) == SUPER_NONE) {
        fail(fs, loc, "'super' used in a class that has no parent");
    }
    if (find_local(fs, name, &index)) {
        emit(fs, OP_GETLOCAL, index, 1, loc);
    } else if (find_upvalue(fs, name, &index)) {
        emit(fs, OP_GETUPVAL, index, 1, loc);
    } else {
        emit(fs, OP_GETGLOBAL, global_slot(fs, name), 1, loc);
    }
}

static void store_name(FuncState *fs, const char *name, LiraLoc loc) {
    size_t index;
    if (super_kind(fs, name) != NOT_SUPER) {
        fail(fs, loc, "cannot assign to 'super'");
    }
    if (find_local(fs, name, &index)) {
        emit(fs, OP_SETLOCAL, index, -1, loc);
    } else if (find_upvalue(fs, name, &index)) {
        emit(fs, OP_SETUPVAL, index, -1, loc);
    } else {
        emit(fs, OP_SETGLOBAL, global_slot(fs, name), -1, loc);
    }
}

/* ---- expressions --------------------------------------------------------- */

static void compile_expr(FuncState *fs, const LiraExpr *expr);
static void compile_block(FuncState *fs, const LiraBlock *block);
static void compile_statements(FuncState *fs, const LiraBlock *block);
static int is_multi(const LiraExpr *expr);
static void compile_multi(FuncState *fs, const LiraExpr *expr, int results);
static void compile_function(FuncState *fs, const LiraFunctionExpr *fn,
                             const char *name, LiraLoc loc);
static int open_function(FuncState *fs, FuncState *child, const char *name,
                         LiraLoc loc);
static void close_function(FuncState *fs, FuncState *child, LiraLoc loc);

static const LiraExpr *strip_parens(const LiraExpr *expr) {
    while (expr->kind == LIRA_EXPR_PAREN) {
        expr = expr->as.paren.inner;
    }
    return expr;
}

/* True when evaluating the expression cannot fail or have side effects, so a
 * type check of an earlier operand may safely happen after it. */
static int is_trivial(const LiraExpr *expr) {
    expr = strip_parens(expr);
    return expr->kind == LIRA_EXPR_NIL || expr->kind == LIRA_EXPR_BOOL ||
           expr->kind == LIRA_EXPR_NUMBER || expr->kind == LIRA_EXPR_STRING ||
           expr->kind == LIRA_EXPR_NAME;
}

static void compile_binary(FuncState *fs, const LiraExpr *expr) {
    static const LiraOpcode ops[] = {
        OP_OR, OP_AND, OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, OP_CONCAT,
        OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_MOD, OP_POW};
    LiraBinaryOp op = expr->as.binary.op;
    const LiraExpr *right = strip_parens(expr->as.binary.right);
    compile_expr(fs, expr->as.binary.left);
    if (op == LIRA_BINOP_AND || op == LIRA_BINOP_OR) {
        size_t jump = emit(fs, ops[op], 0, -1, expr->loc);
        compile_expr(fs, expr->as.binary.right);
        patch_here(fs, jump);
        return;
    }
    if (right->kind == LIRA_EXPR_NUMBER) {
        int fused = -1;
        switch (op) {
            case LIRA_BINOP_ADD: fused = OP_ADDK; break;
            case LIRA_BINOP_SUB: fused = OP_SUBK; break;
            case LIRA_BINOP_MUL: fused = OP_MULK; break;
            case LIRA_BINOP_MOD: fused = OP_MODK; break;
            case LIRA_BINOP_LT: fused = OP_LTK; break;
            case LIRA_BINOP_LE: fused = OP_LEK; break;
            case LIRA_BINOP_GT: fused = OP_GTK; break;
            case LIRA_BINOP_GE: fused = OP_GEK; break;
            default: break;
        }
        if (fused >= 0) {
            emit(fs, (LiraOpcode)fused,
                 number_constant(fs, right->as.number), 0, expr->loc);
            return;
        }
    }
    compile_expr(fs, expr->as.binary.right);
    emit(fs, ops[op], 0, -1, expr->loc);
}

static void compile_table(FuncState *fs, const LiraExpr *expr) {
    const LiraTableField *field;
    size_t array_index = 0;
    size_t narray = 0, nhash = 0;
    size_t create = emit(fs, OP_NEWTABLE, 0, 1, expr->loc);
    for (field = expr->as.table_fields; field; field = field->next) {
        if (field->kind == LIRA_FIELD_NAMED) {
            nhash += nhash < 0xFFFFu;
        } else if (field->kind == LIRA_FIELD_ARRAY &&
                   (field->next || !is_multi(field->value))) {
            narray += narray < 0xFFFFu;
        }
    }
    set_bc(fs, create, narray, nhash); /* room to reserve */
    for (field = expr->as.table_fields; field; field = field->next) {
        if (field->kind == LIRA_FIELD_ARRAY && !field->next &&
            is_multi(field->value)) {
            size_t table = fs->depth - 1u;
            size_t at;
            compile_multi(fs, field->value, -1);
            at = emit(fs, OP_SETLIST, table, 0, field->loc);
            set_bc(fs, at, array_index + 1u, 0u);
            set_depth(fs, table + 1u);
        } else if (field->kind == LIRA_FIELD_ARRAY) {
            compile_expr(fs, field->value);
            emit(fs, OP_SETARRAY, ++array_index, -1, field->loc);
        } else if (field->kind == LIRA_FIELD_NAMED) {
            compile_expr(fs, field->value);
            emit(fs, OP_SETNAMED, name_constant(fs, field->name), -1,
                 field->loc);
        } else {
            compile_expr(fs, field->key);
            compile_expr(fs, field->value);
            emit(fs, OP_SETPAIR, 0, -2, field->loc);
        }
    }
}

static int compile_list(FuncState *fs, const LiraExprList *list, int wanted,
                        LiraLoc loc);

static int is_super(const FuncState *fs, const LiraExpr *expr) {
    return expr->kind == LIRA_EXPR_NAME &&
           super_kind(fs, expr->as.name) != NOT_SUPER;
}

/* `super.name(...)` and `super:name(...)` call the parent's method on the
 * current `self`. Pushes the function and `self` and returns 1 for those. */
static int compile_super_method(FuncState *fs, const LiraExpr *expr) {
    const LiraExpr *object;
    size_t name;
    if (expr->kind == LIRA_EXPR_METHOD_CALL) {
        object = expr->as.method_call.object;
        if (!is_super(fs, object)) {
            return 0;
        }
        name = name_constant(fs, expr->as.method_call.method);
    } else {
        const LiraExpr *callee = expr->as.call.callee;
        const LiraExpr *key;
        if (is_super(fs, callee)) {
            fail(fs, expr->loc, "call the parent's method as super.name(...)");
            return 0;
        }
        if (callee->kind != LIRA_EXPR_INDEX ||
            !is_super(fs, callee->as.index.object)) {
            return 0;
        }
        key = callee->as.index.key;
        if (key->kind != LIRA_EXPR_STRING) {
            return 0;
        }
        object = callee->as.index.object;
        name = string_constant(fs, key->as.string.data, key->as.string.length);
    }
    load_name(fs, object->as.name, object->loc);
    emit(fs, OP_GETFIELD, name, 0, expr->loc);
    load_name(fs, "self", expr->loc);
    return 1;
}

/* Emits a call producing `results` values (-1 = however many it returns). */
static void compile_call(FuncState *fs, const LiraExpr *expr, int results) {
    size_t slot = fs->depth;
    const LiraExprList *args;
    int open;
    size_t count;
    size_t at;
    if (compile_super_method(fs, expr)) {
        args = expr->kind == LIRA_EXPR_METHOD_CALL ? expr->as.method_call.args
                                                   : expr->as.call.args;
    } else if (expr->kind == LIRA_EXPR_METHOD_CALL) {
        compile_expr(fs, expr->as.method_call.object);
        emit(fs, OP_SELF, name_constant(fs, expr->as.method_call.method), 1,
             expr->loc);
        args = expr->as.method_call.args;
    } else {
        compile_expr(fs, expr->as.call.callee);
        args = expr->as.call.args;
    }
    open = compile_list(fs, args, -1, expr->loc);
    count = fs->depth - slot - 1u;
    at = emit(fs, OP_CALL, slot, 0, expr->loc);
    set_bc(fs, at, open ? 0u : count + 1u,
           results < 0 ? 0u : (size_t)results + 1u);
    set_depth(fs, slot + (results < 0 ? 1u : (size_t)results));
}

static void compile_vararg(FuncState *fs, const LiraExpr *expr, int results) {
    size_t slot = fs->depth;
    size_t at;
    if (!fs->proto->is_vararg) {
        fail(fs, expr->loc, "cannot use '...' outside a vararg function");
        return;
    }
    at = emit(fs, OP_VARARG, slot, 0, expr->loc);
    set_bc(fs, at, 0u, results < 0 ? 0u : (size_t)results + 1u);
    set_depth(fs, slot + (results < 0 ? 1u : (size_t)results));
}

static int is_multi(const LiraExpr *expr) {
    return expr->kind == LIRA_EXPR_CALL ||
           expr->kind == LIRA_EXPR_METHOD_CALL ||
           expr->kind == LIRA_EXPR_VARARG;
}

static void compile_multi(FuncState *fs, const LiraExpr *expr, int results) {
    if (expr->kind == LIRA_EXPR_VARARG) {
        compile_vararg(fs, expr, results);
    } else {
        compile_call(fs, expr, results);
    }
}

/* Pushes an expression list. With wanted >= 0 pushes exactly that many values
 * (evaluating all). With wanted -1 the last call or `...` keeps all its
 * results and 1 is returned: the next instruction must consume them. */
static int compile_list(FuncState *fs, const LiraExprList *list, int wanted,
                        LiraLoc loc) {
    int count = 0;
    for (; list; list = list->next) {
        if (!list->next && is_multi(list->expr) &&
            (wanted < 0 || wanted >= count)) {
            compile_multi(fs, list->expr, wanted < 0 ? -1 : wanted - count);
            return wanted < 0;
        }
        compile_expr(fs, list->expr);
        count++;
    }
    if (wanted >= 0) {
        if (count > wanted) {
            emit(fs, OP_POP, (size_t)(count - wanted), wanted - count, loc);
        }
        for (; count < wanted; count++) {
            emit(fs, OP_NIL, 0, 1, loc);
        }
    }
    return 0;
}

static void compile_expr(FuncState *fs, const LiraExpr *expr) {
    if (*fs->failed) {
        return;
    }
    switch (expr->kind) {
        case LIRA_EXPR_NIL:
            emit(fs, OP_NIL, 0, 1, expr->loc);
            return;
        case LIRA_EXPR_BOOL:
            emit(fs, expr->as.boolean ? OP_TRUE : OP_FALSE, 0, 1, expr->loc);
            return;
        case LIRA_EXPR_NUMBER:
            emit(fs, OP_CONST, number_constant(fs, expr->as.number), 1,
                 expr->loc);
            return;
        case LIRA_EXPR_STRING:
            emit(fs, OP_CONST,
                 string_constant(fs, expr->as.string.data,
                                 expr->as.string.length),
                 1, expr->loc);
            return;
        case LIRA_EXPR_NAME:
            load_name(fs, expr->as.name, expr->loc);
            return;
        case LIRA_EXPR_PAREN:
            compile_expr(fs, expr->as.paren.inner);
            return;
        case LIRA_EXPR_UNARY:
            compile_expr(fs, expr->as.unary.operand);
            emit(fs,
                 expr->as.unary.op == LIRA_UNOP_NEG
                     ? OP_NEG
                     : expr->as.unary.op == LIRA_UNOP_NOT ? OP_NOT : OP_LEN,
                 0, 0, expr->loc);
            return;
        case LIRA_EXPR_BINARY:
            compile_binary(fs, expr);
            return;
        case LIRA_EXPR_CALL:
        case LIRA_EXPR_METHOD_CALL:
            compile_call(fs, expr, 1);
            return;
        case LIRA_EXPR_INDEX: {
            const LiraExpr *key = strip_parens(expr->as.index.key);
            compile_expr(fs, expr->as.index.object);
            if (key->kind == LIRA_EXPR_STRING) {
                emit(fs, OP_GETFIELD,
                     string_constant(fs, key->as.string.data,
                                     key->as.string.length),
                     0, expr->loc);
                return;
            }
            if (!is_trivial(key)) {
                emit(fs, OP_CHECKTABLE, 0, 0, expr->loc);
            }
            compile_expr(fs, key);
            emit(fs, OP_GETINDEX, 0, -1, expr->loc);
            return;
        }
        case LIRA_EXPR_TABLE:
            compile_table(fs, expr);
            return;
        case LIRA_EXPR_FUNCTION:
            compile_function(fs, expr->as.function, NULL, expr->loc);
            return;
        case LIRA_EXPR_VARARG:
            compile_vararg(fs, expr, 1);
            return;
    }
}

/* ---- statements ---------------------------------------------------------- */

/* Drops the locals declared since `base`, closing captured ones. */
static void leave_scope(FuncState *fs, size_t base, LiraLoc loc) {
    int captured = 0;
    size_t i;
    for (i = base; i < fs->local_count; i++) {
        captured |= fs->locals[i].captured;
    }
    if (captured) {
        emit(fs, OP_CLOSE, base, -(int)(fs->depth - base), loc);
    } else if (fs->depth > base) {
        emit(fs, OP_POP, fs->depth - base, -(int)(fs->depth - base), loc);
    }
    fs->local_count = base;
}

static void compile_block(FuncState *fs, const LiraBlock *block) {
    size_t base = fs->local_count;
    compile_statements(fs, block);
    leave_scope(fs, base, block->loc);
}

static void enter_loop(FuncState *fs, Loop *loop) {
    memset(loop, 0, sizeof *loop);
    loop->parent = fs->loop;
    loop->base = fs->depth;
    loop->body_base = fs->depth;
    fs->loop = loop;
}

static void exit_loop(FuncState *fs, Loop *loop) {
    size_t i;
    for (i = 0; i < loop->count; i++) {
        patch_here(fs, loop->breaks[i]);
    }
    free(loop->breaks);
    free(loop->continues);
    fs->loop = loop->parent;
}

static void patch_continues(FuncState *fs, const Loop *loop, size_t target) {
    size_t i;
    for (i = 0; i < loop->continue_count; i++) {
        patch(fs, loop->continues[i], target);
    }
}

/* The constant of a `obj.name` or `obj["name"]` target, or -1. */
static long field_key(FuncState *fs, const LiraExpr *target) {
    const LiraExpr *key = strip_parens(target->as.index.key);
    if (key->kind != LIRA_EXPR_STRING) {
        return -1;
    }
    return (long)string_constant(fs, key->as.string.data,
                                 key->as.string.length);
}

static void compile_assign(FuncState *fs, const LiraStmt *stmt) {
    const LiraExprList *targets = stmt->as.assign.targets;
    const LiraExprList *values = stmt->as.assign.values;
    const LiraExprList *item;
    size_t value_count = 0;
    size_t base = fs->depth;
    size_t temp;
    size_t index;

    if (!targets->next) { /* single target: no temporaries needed */
        const LiraExpr *target = targets->expr;
        compile_list(fs, values, 1, stmt->loc);
        if (target->kind == LIRA_EXPR_NAME) {
            store_name(fs, target->as.name, stmt->loc);
        } else {
            long field;
            compile_expr(fs, target->as.index.object);
            field = field_key(fs, target);
            if (field >= 0) {
                emit(fs, OP_SETFIELD, (size_t)field, -2, target->loc);
                return;
            }
            if (!is_trivial(target->as.index.key)) {
                emit(fs, OP_CHECKTABLE, 0, 0, target->loc);
            }
            compile_expr(fs, target->as.index.key);
            emit(fs, OP_SETINDEX, 0, -3, target->loc);
        }
        return;
    }
    /* All values first, then every table and key, then the writes. */
    value_count = 0;
    for (item = targets; item; item = item->next) {
        value_count++;
    }
    compile_list(fs, values, (int)value_count, stmt->loc);
    for (item = targets; item; item = item->next) {
        const LiraExpr *target = item->expr;
        if (target->kind == LIRA_EXPR_INDEX) {
            compile_expr(fs, target->as.index.object);
            emit(fs, OP_CHECKTABLE, 0, 0, target->loc);
            compile_expr(fs, target->as.index.key);
        }
    }
    temp = base + value_count;
    index = 0;
    for (item = targets; item; item = item->next, index++) {
        const LiraExpr *target = item->expr;
        if (target->kind == LIRA_EXPR_INDEX) {
            emit(fs, OP_GETLOCAL, base + index, 1, target->loc);
            emit(fs, OP_GETLOCAL, temp, 1, target->loc);
            emit(fs, OP_GETLOCAL, temp + 1u, 1, target->loc);
            emit(fs, OP_SETINDEX, 0, -3, target->loc);
            temp += 2u;
        } else {
            emit(fs, OP_GETLOCAL, base + index, 1, stmt->loc);
            store_name(fs, target->as.name, stmt->loc);
        }
    }
    emit(fs, OP_POP, fs->depth - base, -(int)(fs->depth - base), stmt->loc);
}

static void compile_compound(FuncState *fs, const LiraStmt *stmt) {
    static const LiraOpcode ops[] = {
        OP_OR, OP_AND, OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, OP_CONCAT,
        OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_MOD, OP_POW};
    const LiraExpr *target = stmt->as.compound.target;
    LiraOpcode op = ops[stmt->as.compound.op];
    size_t base = fs->depth;
    if (target->kind == LIRA_EXPR_NAME) {
        load_name(fs, target->as.name, target->loc);
        compile_expr(fs, stmt->as.compound.value);
        emit(fs, op, 0, -1, stmt->loc);
        store_name(fs, target->as.name, stmt->loc);
        return;
    }
    /* The table and key are evaluated once. */
    compile_expr(fs, target->as.index.object);
    {
        long field = field_key(fs, target);
        if (field >= 0) {
            emit(fs, OP_GETLOCAL, base, 1, target->loc);
            emit(fs, OP_GETFIELD, (size_t)field, 0, target->loc);
            compile_expr(fs, stmt->as.compound.value);
            emit(fs, op, 0, -1, stmt->loc);
            emit(fs, OP_GETLOCAL, base, 1, target->loc);
            emit(fs, OP_SETFIELD, (size_t)field, -2, target->loc);
            emit(fs, OP_POP, 1u, -1, target->loc);
            return;
        }
    }
    compile_expr(fs, target->as.index.key);
    emit(fs, OP_GETLOCAL, base, 1, target->loc);
    emit(fs, OP_GETLOCAL, base + 1u, 1, target->loc);
    emit(fs, OP_GETINDEX, 0, -1, target->loc);
    compile_expr(fs, stmt->as.compound.value);
    emit(fs, op, 0, -1, stmt->loc);
    emit(fs, OP_GETLOCAL, base + 2u, 1, target->loc);
    emit(fs, OP_GETLOCAL, base, 1, target->loc);
    emit(fs, OP_GETLOCAL, base + 1u, 1, target->loc);
    emit(fs, OP_SETINDEX, 0, -3, target->loc);
    emit(fs, OP_POP, 3u, -3, target->loc);
}

static void compile_gen_for(FuncState *fs, const LiraStmt *stmt) {
    const LiraGenForStmt *f = &stmt->as.gen_for;
    const LiraNameList *name;
    size_t base = fs->local_count;
    size_t names = 0;
    size_t var_base;
    size_t head;
    size_t exit_word;
    size_t exit_depth;
    size_t at;
    size_t i;
    Loop loop;

    compile_list(fs, f->iterators, 3, stmt->loc); /* function, state, key */
    emit(fs, OP_TFORPREP, base, 0, stmt->loc);
    for (i = 0; i < 3u; i++) {
        declare_local(fs, NULL);
    }
    for (name = f->names; name; name = name->next) {
        names++;
    }
    enter_loop(fs, &loop);
    head = fs->proto->count;
    for (i = 0; i < 3u; i++) {
        emit(fs, OP_GETLOCAL, base + i, 1, stmt->loc);
    }
    at = emit(fs, OP_CALL, base + 3u, 0, stmt->loc);
    set_bc(fs, at, 3u, names + 1u);
    set_depth(fs, base + 3u + names);
    emit(fs, OP_TFORTEST, base, 0, stmt->loc);
    exit_word = emit(fs, OP_JUMP, 0, 0, stmt->loc);
    var_base = fs->local_count;
    for (name = f->names; name; name = name->next) {
        declare_local(fs, name->name);
    }
    exit_depth = fs->depth;
    compile_statements(fs, f->body);
    leave_scope(fs, var_base, stmt->loc);
    emit(fs, OP_JUMP, head, 0, stmt->loc);
    patch_continues(fs, &loop, head);
    patch_here(fs, exit_word);
    fs->depth = exit_depth; /* leaving at the test: variables still pushed */
    emit(fs, OP_POP, names, -(int)names, stmt->loc);
    exit_loop(fs, &loop);
    leave_scope(fs, base, stmt->loc);
}

static void compile_if(FuncState *fs, const LiraStmt *stmt) {
    const LiraIfBranch *branch;
    size_t *exits = NULL;
    size_t count = 0;
    size_t capacity = 0;
    size_t i;
    for (branch = stmt->as.if_stmt.branches; branch; branch = branch->next) {
        size_t skip;
        compile_expr(fs, branch->condition);
        skip = emit(fs, OP_JUMPIFNOT, 0, -1, branch->loc);
        compile_block(fs, branch->body);
        if ((branch->next || stmt->as.if_stmt.else_block) &&
            grow(fs, (void **)&exits, &capacity, count + 1u, sizeof *exits)) {
            exits[count++] = emit(fs, OP_JUMP, 0, 0, branch->loc);
        }
        patch_here(fs, skip);
    }
    if (stmt->as.if_stmt.else_block) {
        compile_block(fs, stmt->as.if_stmt.else_block);
    }
    for (i = 0; i < count; i++) {
        patch_here(fs, exits[i]);
    }
    free(exits);
}

static void compile_num_for(FuncState *fs, const LiraStmt *stmt) {
    const LiraNumForStmt *f = &stmt->as.num_for;
    size_t base = fs->local_count;
    size_t head;
    size_t exit_word;
    size_t var_base;
    Loop loop;

    compile_expr(fs, f->start);
    compile_expr(fs, f->limit);
    compile_expr(fs, f->step);
    emit(fs, OP_FORCHECK, 0, 0, f->start->loc);
    emit(fs, OP_FORCHECK, 1u, 0, f->limit->loc);
    emit(fs, OP_FORCHECK, 2u, 0, f->step->loc);
    declare_local(fs, NULL);
    declare_local(fs, NULL);
    declare_local(fs, NULL);

    enter_loop(fs, &loop);
    head = fs->proto->count;
    emit(fs, OP_FORTEST, base, 1, stmt->loc); /* pushes the loop variable */
    exit_word = emit(fs, OP_JUMP, 0, 0, stmt->loc);
    var_base = fs->local_count;
    declare_local(fs, f->name);
    compile_statements(fs, f->body);
    leave_scope(fs, var_base, stmt->loc);
    patch_continues(fs, &loop, fs->proto->count);
    emit(fs, OP_FORSTEP, base, 0, stmt->loc);
    emit(fs, OP_JUMP, head, 0, stmt->loc);
    patch_here(fs, exit_word);
    exit_loop(fs, &loop); /* breaks land before the hidden slots are dropped */
    leave_scope(fs, base, stmt->loc);
}

/* ---- classes ------------------------------------------------------------- */

/* Starts a function the compiler writes itself; its first parameter is
 * `self`. */
static int open_helper(FuncState *fs, FuncState *child, int is_vararg,
                       LiraLoc loc) {
    if (!open_function(fs, child, NULL, loc)) {
        return 0;
    }
    declare_local(child, "self");
    adjust(child, 1);
    child->proto->param_count = 1;
    child->proto->is_vararg = is_vararg;
    return 1;
}

static void call_local(FuncState *fs, size_t slot, int nargs, int open,
                       LiraLoc loc) {
    size_t at = emit(fs, OP_CALL, slot, 0, loc);
    set_bc(fs, at, open ? 0u : (size_t)nargs + 1u, 1u);
    set_depth(fs, slot);
}

/* A value that is the same for every instance: it can be copied in. */
static int is_constant_default(const LiraExpr *expr) {
    expr = strip_parens(expr);
    if (expr->kind == LIRA_EXPR_UNARY && expr->as.unary.op == LIRA_UNOP_NEG) {
        return strip_parens(expr->as.unary.operand)->kind == LIRA_EXPR_NUMBER;
    }
    return expr->kind == LIRA_EXPR_NUMBER || expr->kind == LIRA_EXPR_STRING ||
           expr->kind == LIRA_EXPR_BOOL;
}

/* Pushes a table of the class's defaults when all are literals, else nil. */
static void compile_constants(FuncState *fs, const LiraClassStmt *cls,
                              LiraLoc loc) {
    const LiraClassMember *member;
    size_t count = 0;
    size_t at;
    for (member = cls->members; member; member = member->next) {
        if (member->value) {
            if (!is_constant_default(member->value)) {
                emit(fs, OP_NIL, 0, 1, loc);
                return;
            }
            count += count < 0xFFFFu;
        }
    }
    at = emit(fs, OP_NEWTABLE, 0, 1, loc);
    set_bc(fs, at, 0u, count);
    for (member = cls->members; member; member = member->next) {
        if (member->value) {
            compile_expr(fs, member->value);
            emit(fs, OP_SETNAMED, name_constant(fs, member->name), -1,
                 member->loc);
        }
    }
}

/* function(self): the parent's defaults, then this class's, set raw. */
static void compile_defaults(FuncState *fs, const LiraClassStmt *cls,
                             LiraLoc loc) {
    FuncState child;
    const LiraClassMember *member;
    size_t skip;
    size_t slot;
    if (!open_helper(fs, &child, 0, loc)) {
        return;
    }
    load_name(&child, "(inherited)", loc);
    skip = emit(&child, OP_JUMPIFNOT, 0, -1, loc);
    slot = child.depth;
    load_name(&child, "(inherited)", loc);
    emit(&child, OP_GETLOCAL, 0, 1, loc);
    call_local(&child, slot, 1, 0, loc);
    patch_here(&child, skip);
    emit(&child, OP_GETLOCAL, 0, 1, loc);
    emit(&child, OP_CHECKTABLE, 0, 0, loc);
    for (member = cls->members; member; member = member->next) {
        if (member->value) {
            compile_expr(&child, member->value);
            emit(&child, OP_SETNAMED, name_constant(&child, member->name), -1,
                 member->loc);
        }
    }
    emit(&child, OP_POP, 1u, -1, loc);
    close_function(fs, &child, loc);
}

/* function(self, ...): field defaults, then init(self, ...). */
static void compile_construct(FuncState *fs, LiraLoc loc) {
    FuncState child;
    size_t skip;
    size_t slot;
    size_t at;
    if (!open_helper(fs, &child, 1, loc)) {
        return;
    }
    slot = child.depth;
    load_name(&child, "(defaults)", loc);
    emit(&child, OP_GETLOCAL, 0, 1, loc);
    call_local(&child, slot, 1, 0, loc);
    load_name(&child, "(class)", loc);
    emit(&child, OP_GETFIELD, name_constant(&child, "init"), 0, loc);
    declare_local(&child, "(init)");
    emit(&child, OP_GETLOCAL, 1u, 1, loc);
    skip = emit(&child, OP_JUMPIFNOT, 0, -1, loc);
    slot = child.depth;
    emit(&child, OP_GETLOCAL, 1u, 1, loc);
    emit(&child, OP_GETLOCAL, 0, 1, loc);
    at = emit(&child, OP_VARARG, child.depth, 0, loc);
    set_bc(&child, at, 0u, 0u);
    set_depth(&child, child.depth + 1u);
    call_local(&child, slot, 0, 1, loc);
    patch_here(&child, skip);
    close_function(fs, &child, loc);
}

static void compile_class(FuncState *fs, const LiraStmt *stmt) {
    const LiraClassStmt *cls = &stmt->as.class_stmt;
    const LiraClassMember *member;
    LiraLoc loc = stmt->loc;
    size_t name_slot = fs->local_count;
    size_t base;
    size_t class_slot;
    int has_fields = 0;

    for (member = cls->members; member; member = member->next) {
        has_fields |= member->value != NULL;
    }
    if (cls->is_local) { /* named only after the parent is evaluated */
        emit(fs, OP_NIL, 0, 1, loc);
        declare_local(fs, NULL);
    }
    base = fs->local_count;
    if (cls->parent) {
        compile_expr(fs, cls->parent);
    } else {
        emit(fs, OP_NIL, 0, 1, loc);
    }
    declare_local(fs, "super");
    if (*fs->failed) {
        return;
    }
    fs->locals[base].super_kind = cls->parent ? SUPER_PARENT : SUPER_NONE;
    if (cls->is_local) {
        fs->locals[name_slot].name = cls->name;
    }
    class_slot = fs->local_count;
    emit(fs, OP_CLASS, cls->parent ? 1u : 0u, 1, loc);
    declare_local(fs, "(class)");
    emit(fs, OP_GETLOCAL, class_slot, 1, loc);
    store_name(fs, cls->name, loc);

    if (has_fields || cls->parent) {
        size_t defaults_slot;
        size_t at;
        if (cls->parent) {
            emit(fs, OP_GETLOCAL, base, 1, loc);
            emit(fs, OP_DEFAULTSOF, 0, 0, loc);
        } else {
            emit(fs, OP_NIL, 0, 1, loc);
        }
        declare_local(fs, "(inherited)");
        defaults_slot = fs->local_count;
        if (has_fields) {
            compile_defaults(fs, cls, loc);
        } else {
            load_name(fs, "(inherited)", loc);
        }
        declare_local(fs, "(defaults)");
        compile_construct(fs, loc);
        compile_constants(fs, cls, loc);
        at = emit(fs, OP_CLASSINIT, class_slot, -2, loc);
        set_bc(fs, at, defaults_slot, 0u);
    }
    for (member = cls->members; member; member = member->next) {
        if (member->method) {
            compile_function(fs, member->method, member->name, member->loc);
            emit(fs, OP_GETLOCAL, class_slot, 1, member->loc);
            emit(fs, OP_SETFIELD, name_constant(fs, member->name), -2,
                 member->loc);
        }
    }
    leave_scope(fs, base, loc);
}

static void compile_stmt(FuncState *fs, const LiraStmt *stmt) {
    if (*fs->failed) {
        return;
    }
    switch (stmt->kind) {
        case LIRA_STMT_LOCAL: {
            const LiraNameList *name;
            size_t count = 0;
            for (name = stmt->as.local.names; name; name = name->next) {
                count++;
            }
            compile_list(fs, stmt->as.local.values, (int)count, stmt->loc);
            for (name = stmt->as.local.names; name; name = name->next) {
                declare_local(fs, name->name);
            }
            return;
        }
        case LIRA_STMT_LOCAL_FUNCTION: {
            size_t slot = fs->local_count;
            emit(fs, OP_NIL, 0, 1, stmt->loc);
            declare_local(fs, stmt->as.local_function.name);
            compile_function(fs, stmt->as.local_function.function,
                             stmt->as.local_function.name, stmt->loc);
            emit(fs, OP_SETLOCAL, slot, -1, stmt->loc);
            return;
        }
        case LIRA_STMT_ASSIGN:
            compile_assign(fs, stmt);
            return;
        case LIRA_STMT_CALL: {
            size_t depth = fs->depth;
            compile_call(fs, stmt->as.call.call, 0);
            set_depth(fs, depth);
            return;
        }
        case LIRA_STMT_DO:
            compile_block(fs, stmt->as.do_block.body);
            return;
        case LIRA_STMT_IF:
            compile_if(fs, stmt);
            return;
        case LIRA_STMT_WHILE: {
            size_t head = fs->proto->count;
            size_t exit_jump;
            Loop loop;
            compile_expr(fs, stmt->as.while_stmt.condition);
            exit_jump = emit(fs, OP_JUMPIFNOT, 0, -1, stmt->loc);
            enter_loop(fs, &loop);
            compile_block(fs, stmt->as.while_stmt.body);
            emit(fs, OP_JUMP, head, 0, stmt->loc);
            patch_continues(fs, &loop, head);
            patch_here(fs, exit_jump);
            exit_loop(fs, &loop);
            return;
        }
        case LIRA_STMT_REPEAT: {
            /* The condition sees the body's locals, so both ways out of an
             * iteration drop them separately. */
            size_t head = fs->proto->count;
            size_t base = fs->local_count;
            size_t done;
            size_t depth;
            size_t i;
            int captured = 0;
            Loop loop;
            enter_loop(fs, &loop);
            loop.no_continue = 1;
            compile_statements(fs, stmt->as.repeat_stmt.body);
            compile_expr(fs, stmt->as.repeat_stmt.condition);
            done = emit(fs, OP_JUMPIF, 0, -1, stmt->loc);
            depth = fs->depth;
            for (i = base; i < fs->local_count; i++) {
                captured |= fs->locals[i].captured;
            }
            if (captured) {
                emit(fs, OP_CLOSE, base, 0, stmt->loc);
            } else if (depth > base) {
                emit(fs, OP_POP, depth - base, 0, stmt->loc);
            }
            emit(fs, OP_JUMP, head, 0, stmt->loc);
            patch_here(fs, done);
            leave_scope(fs, base, stmt->loc);
            exit_loop(fs, &loop);
            return;
        }
        case LIRA_STMT_NUM_FOR:
            compile_num_for(fs, stmt);
            return;
        case LIRA_STMT_FUNCTION: {
            const LiraFunctionStmt *f = &stmt->as.function_stmt;
            const LiraNameList *name = f->path;
            const char *last = NULL;
            const LiraNameList *it;
            for (it = f->path; it; it = it->next) {
                last = it->name;
            }
            compile_function(fs, f->function, last, stmt->loc);
            if (!name->next) {
                store_name(fs, name->name, stmt->loc);
                return;
            }
            load_name(fs, name->name, stmt->loc);
            for (name = name->next; name->next; name = name->next) {
                emit(fs, OP_GETFIELD, name_constant(fs, name->name), 0,
                     stmt->loc);
            }
            emit(fs, OP_SETFIELD, name_constant(fs, name->name), -2,
                 stmt->loc);
            return;
        }
        case LIRA_STMT_RETURN: {
            size_t depth = fs->depth;
            int open =
                compile_list(fs, stmt->as.return_stmt.values, -1, stmt->loc);
            size_t count = fs->depth - depth;
            size_t at = emit(fs, OP_RETURN, depth, 0, stmt->loc);
            set_bc(fs, at, open ? 0u : count + 1u, 0u);
            fs->depth = depth; /* code after return is unreachable */
            return;
        }
        case LIRA_STMT_BREAK: {
            Loop *loop = fs->loop;
            if (!loop) {
                fail(fs, stmt->loc, "break outside loop");
                return;
            }
            /* OP_CLOSE both drops and closes; the fall-through depth of the
             * surrounding code is unchanged. */
            emit(fs, OP_CLOSE, loop->base, 0, stmt->loc);
            if (grow(fs, (void **)&loop->breaks, &loop->capacity,
                     loop->count + 1u, sizeof *loop->breaks)) {
                loop->breaks[loop->count++] =
                    emit(fs, OP_JUMP, 0, 0, stmt->loc);
            }
            return;
        }
        case LIRA_STMT_GEN_FOR:
            compile_gen_for(fs, stmt);
            return;
        case LIRA_STMT_COMPOUND:
            compile_compound(fs, stmt);
            return;
        case LIRA_STMT_CLASS:
            compile_class(fs, stmt);
            return;
        case LIRA_STMT_CONTINUE: {
            Loop *loop = fs->loop;
            if (!loop || loop->no_continue) {
                fail(fs, stmt->loc,
                     loop ? "continue is not supported in repeat-until"
                          : "continue outside loop");
                return;
            }
            emit(fs, OP_CLOSE, loop->body_base, 0, stmt->loc);
            if (grow(fs, (void **)&loop->continues, &loop->continue_capacity,
                     loop->continue_count + 1u, sizeof *loop->continues)) {
                loop->continues[loop->continue_count++] =
                    emit(fs, OP_JUMP, 0, 0, stmt->loc);
            }
            return;
        }
    }
}

static void compile_statements(FuncState *fs, const LiraBlock *block) {
    const LiraStmtList *item;
    for (item = block->statements; item; item = item->next) {
        compile_stmt(fs, item->stmt);
    }
}

/* ---- functions ----------------------------------------------------------- */

static void finish(FuncState *fs) {
    free(fs->locals);
    free(fs->upvalue_names);
}

/* Adds a child prototype to the current function and starts compiling it. */
static int open_function(FuncState *fs, FuncState *child, const char *name,
                         LiraLoc loc) {
    LiraProto *p = fs->proto;
    memset(child, 0, sizeof *child);
    child->parent = fs;
    child->interp = fs->interp;
    child->failed = fs->failed;
    child->error = fs->error;
    child->proto = (LiraProto *)calloc(1u, sizeof(LiraProto));
    if (!child->proto ||
        !grow(fs, (void **)&p->children, &p->child_capacity,
              p->child_count + 1u, sizeof *p->children)) {
        free(child->proto);
        fail(fs, loc, "out of memory");
        return 0;
    }
    p->children[p->child_count] = child->proto; /* parent owns it from here */
    child->proto->source = p->source;
    if (name) {
        child->proto->name = copy_text(name, strlen(name));
        if (!child->proto->name) {
            fail(fs, loc, "out of memory");
        }
    }
    return 1;
}

/* Ends the child and pushes its closure in the parent. */
static void close_function(FuncState *fs, FuncState *child, LiraLoc loc) {
    set_bc(child, emit(child, OP_RETURN, 0, 0, loc), 1u, 0u);
    finish(child);
    emit(fs, OP_CLOSURE, fs->proto->child_count++, 1, loc);
}

static void compile_function(FuncState *fs, const LiraFunctionExpr *fn,
                             const char *name, LiraLoc loc) {
    FuncState child;
    const LiraNameList *param;
    if (!open_function(fs, &child, name, loc)) {
        return;
    }
    for (param = fn->params; param; param = param->next) {
        declare_local(&child, param->name);
        adjust(&child, 1);
        child.proto->param_count++;
    }
    child.proto->is_vararg = fn->is_vararg;
    compile_statements(&child, fn->body);
    close_function(fs, &child, loc);
}

static LiraProto *compile_chunk(LiraInterpreter *interp,
                                const LiraBlock *chunk, const char *source,
                                LiraError *error) {
    FuncState fs;
    int failed = 0;
    memset(&fs, 0, sizeof fs);
    fs.interp = interp;
    fs.failed = &failed;
    fs.error = error;
    fs.proto = (LiraProto *)calloc(1u, sizeof(LiraProto));
    if (!fs.proto) {
        lira_error_set(error, 0, 0, "out of memory");
        return NULL;
    }
    fs.proto->source = source;
    fs.proto->is_vararg = source != NULL;
    compile_statements(&fs, chunk);
    set_bc(&fs, emit(&fs, OP_RETURN, 0, 0, chunk->loc), 1u, 0u);
    finish(&fs);
    if (failed) {
        lira_proto_free(fs.proto);
        return NULL;
    }
    return fs.proto;
}

LiraProto *lira_compile(LiraInterpreter *interp, const LiraBlock *chunk,
                        LiraError *error) {
    return compile_chunk(interp, chunk, NULL, error);
}

LiraProto *lira_compile_module(LiraInterpreter *interp, const LiraBlock *chunk,
                               const char *source, LiraError *error) {
    return compile_chunk(interp, chunk, source, error);
}
