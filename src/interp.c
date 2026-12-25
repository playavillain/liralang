#include <time.h>

#include "interp_internal.h"
#include "lexer.h"
#include "parser.h"
#include "jit.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc.h"
#include "object.h"
#include "value.h"

/* Bounds the recursion of eval_expr/exec_stmt (the C stack), independently of
 * the Lira call depth: deeply nested expressions inside recursive calls would
 * otherwise overflow the native stack before LIRA_MAX_CALL_DEPTH is reached. */
#define LIRA_MAX_C_DEPTH 1200

typedef enum {
    FLOW_OK = 0,
    FLOW_BREAK,
    FLOW_RETURN,
    FLOW_ERROR
} Flow;

static LiraGC *value_gc(LiraValue value) {
    switch (value.type) {
        case LIRA_VAL_STRING:
            return &value.as.string->gc;
        case LIRA_VAL_TABLE:
            return value.as.table ? &value.as.table->gc : NULL;
        case LIRA_VAL_CLOSURE:
            return value.as.closure ? &value.as.closure->gc : NULL;
        default:
            return NULL;
    }
}

static void root_push_object(LiraInterpreter *interp, LiraRoot *node,
                             LiraGC *object) {
    node->object = object;
    node->prev = interp->roots;
    interp->roots = node;
}

static void root_push_value(LiraInterpreter *interp, LiraRoot *node,
                            LiraValue value) {
    root_push_object(interp, node, value_gc(value));
}

/* ------------------------------------------------------------------------- */
/* Environments                                                              */
/* ------------------------------------------------------------------------- */

static int env_lookup(LiraEnv *env, const char *name, LiraEnv **owner,
                      size_t *index) {
    LiraEnv *current;
    for (current = env; current; current = current->parent) {
        size_t i = current->count;
        while (i > 0) {
            i--;
            if (strcmp(current->bindings[i].name, name) == 0) {
                if (owner) {
                    *owner = current;
                }
                if (index) {
                    *index = i;
                }
                return 1;
            }
        }
    }
    return 0;
}

static int env_get(const LiraEnv *env, const char *name, LiraValue *out) {
    const LiraEnv *current;
    for (current = env; current; current = current->parent) {
        size_t i = current->count;
        while (i > 0) {
            i--;
            if (strcmp(current->bindings[i].name, name) == 0) {
                *out = current->bindings[i].value;
                return 1;
            }
        }
    }
    return 0;
}

static int env_assign(LiraGCState *gc, LiraEnv *env, const char *name,
                      LiraValue value) {
    LiraEnv *owner = NULL;
    size_t index = 0;
    LiraEnv *root;
    if (env_lookup(env, name, &owner, &index) && owner) {
        owner->bindings[index].value = value;
        return 1;
    }
    root = env;
    while (root->parent) {
        root = root->parent;
    }
    return lira_env_add(gc, root, name, value);
}

/* ------------------------------------------------------------------------- */
/* Errors                                                                    */
/* ------------------------------------------------------------------------- */

static void interp_verror(LiraInterpreter *interp, LiraLoc loc,
                          const char *fmt, va_list args) {
    if (!interp->error || interp->error->message[0] != '\0') {
        return;
    }
    interp->error->line = loc.line;
    interp->error->column = loc.column;
    vsnprintf(interp->error->message, sizeof interp->error->message, fmt, args);
    interp->error->message[sizeof interp->error->message - 1u] = '\0';
    lira_vm_error_source(interp);
}

static void interp_error(LiraInterpreter *interp, LiraLoc loc,
                         const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    interp_verror(interp, loc, fmt, args);
    va_end(args);
}

void lira_interp_error_at(LiraInterpreter *interp, LiraLoc loc,
                          const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    interp_verror(interp, loc, fmt, args);
    va_end(args);
}

static int unsupported(LiraInterpreter *interp, LiraLoc loc,
                       const char *message) {
    interp_error(interp, loc, "%s", message);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Built-in functions                                                        */
/* ------------------------------------------------------------------------- */


/* ------------------------------------------------------------------------- */
/* Garbage collector roots and lifecycle                                     */
/* ------------------------------------------------------------------------- */

static void mark_roots(void *ctx) {
    LiraInterpreter *interp = (LiraInterpreter *)ctx;
    LiraRoot *root;
    if (interp->globals) {
        lira_gc_mark_object(&interp->gc, &interp->globals->gc);
    }
    for (root = interp->roots; root; root = root->prev) {
        if (root->object) {
            lira_gc_mark_object(&interp->gc, root->object);
        }
    }
    lira_gc_mark_value(&interp->gc, interp->return_value);
    {
        size_t i;
        LiraUpvalue *upvalue;
        for (i = 0; i < interp->sp; i++) {
            lira_gc_mark_value(&interp->gc, interp->stack[i]);
        }
        for (upvalue = interp->open; upvalue; upvalue = upvalue->next_open) {
            lira_gc_mark_object(&interp->gc, &upvalue->gc);
        }
        lira_gc_mark_value(&interp->gc, interp->err_value);
        if (interp->loaded) {
            lira_gc_mark_value(&interp->gc, lira_value_table(interp->loaded));
        }
        if (interp->buffer_lib) {
            lira_gc_mark_value(&interp->gc,
                               lira_value_table(interp->buffer_lib));
        }
        if (interp->library_lib) {
            lira_gc_mark_value(&interp->gc,
                               lira_value_table(interp->library_lib));
        }
        if (interp->string_lib) {
            lira_gc_mark_value(&interp->gc,
                               lira_value_table(interp->string_lib));
        }
    }
}

LiraInterpreter *lira_interp_new(LiraArena *arena, FILE *out) {
    LiraInterpreter *interp =
        (LiraInterpreter *)malloc(sizeof(LiraInterpreter));
    if (!interp) {
        return NULL;
    }
    interp->arena = arena;
    interp->out = out ? out : stdout;
    interp->error = NULL;
    interp->globals = NULL;
    interp->roots = NULL;
    interp->return_value = lira_value_nil();
    interp->call_depth = 0;
    interp->c_depth = 0;
    interp->mode = LIRA_EXEC_VM;
    interp->stack = NULL;
    interp->frames = NULL;
    interp->nframes = 0;
    interp->native_depth = 0;
    interp->err_value = lira_value_nil();
    interp->has_err_value = 0;
    interp->string_lib = NULL;
    interp->buffer_lib = NULL;
    interp->library_lib = NULL;
    interp->script_dir = NULL;
    interp->loaded = NULL;
    interp->loading = NULL;
    interp->random_state = (uint64_t)time(NULL) * 2654435761u + 1u;
    interp->sp = 0;
    interp->open = NULL;
    interp->protos = NULL;
    interp->names = NULL;
    interp->jit_enabled = 1;
    interp->jit_threshold = LIRA_JIT_THRESHOLD;
    interp->jit_compiled = 0;
    lira_gc_init(&interp->gc, mark_roots, interp);
    interp->stack =
        (LiraValue *)malloc(LIRA_STACK_SIZE * sizeof(LiraValue));
    interp->frames = (LiraFrame *)malloc((LIRA_VM_MAX_DEPTH + 1) *
                                         sizeof(LiraFrame));
    interp->globals = lira_env_new(&interp->gc, NULL, 8u);
    if (!interp->stack || !interp->frames || !interp->globals ||
        !lira_open_libs(interp)) {
        lira_interp_free(interp);
        return NULL;
    }
    return interp;
}

void lira_interp_free(LiraInterpreter *interp) {
    if (!interp) {
        return;
    }
    lira_gc_free_all(&interp->gc);
    while (interp->protos) {
        LiraProto *next = interp->protos->next;
        lira_proto_free(interp->protos);
        interp->protos = next;
    }
    while (interp->names) {
        LiraName *next = interp->names->next;
        free(interp->names);
        interp->names = next;
    }
    free(interp->script_dir);
    free(interp->stack);
    free(interp->frames);
    free(interp);
}

void lira_interp_set_mode(LiraInterpreter *interp, LiraExecMode mode) {
    if (interp) {
        interp->mode = mode;
    }
}

void lira_interp_set_jit(LiraInterpreter *interp, int enabled,
                         unsigned threshold) {
    if (interp) {
        interp->jit_enabled = enabled;
        interp->jit_threshold = threshold;
    }
}

size_t lira_interp_jit_compiled(const LiraInterpreter *interp) {
    return interp ? interp->jit_compiled : 0u;
}

void lira_interp_collect_garbage(LiraInterpreter *interp) {
    if (interp) {
        lira_gc_collect(&interp->gc);
    }
}

size_t lira_interp_live_objects(const LiraInterpreter *interp) {
    return interp ? interp->gc.object_count : 0u;
}

size_t lira_interp_gc_bytes(const LiraInterpreter *interp) {
    return interp ? interp->gc.bytes : 0u;
}

/* ------------------------------------------------------------------------- */
/* Semantic validation                                                       */
/* ------------------------------------------------------------------------- */

static int validate_stmt(LiraInterpreter *interp, const LiraStmt *stmt,
                         int loop_depth);
static int validate_expr(LiraInterpreter *interp, const LiraExpr *expr);

static int validate_expr_list(LiraInterpreter *interp,
                              const LiraExprList *list) {
    for (const LiraExprList *item = list; item; item = item->next) {
        if (!validate_expr(interp, item->expr)) {
            return 0;
        }
    }
    return 1;
}

static int validate_block(LiraInterpreter *interp, const LiraBlock *block,
                          int loop_depth) {
    for (const LiraStmtList *item = block->statements; item;
         item = item->next) {
        if (!validate_stmt(interp, item->stmt, loop_depth)) {
            return 0;
        }
    }
    return 1;
}

static int needs_vm(LiraInterpreter *interp, LiraLoc loc, const char *what) {
    if (interp->mode == LIRA_EXEC_VM) {
        return 1;
    }
    interp_error(interp, loc, "%s are not supported yet by --tree", what);
    return 0;
}

static int validate_function(LiraInterpreter *interp,
                             const LiraFunctionExpr *fn) {
    if (fn->is_vararg && !needs_vm(interp, fn->loc, "vararg parameters")) {
        return 0;
    }
    return validate_block(interp, fn->body, 0);
}

static int validate_expr(LiraInterpreter *interp, const LiraExpr *expr) {
    switch (expr->kind) {
        case LIRA_EXPR_NIL:
        case LIRA_EXPR_BOOL:
        case LIRA_EXPR_NUMBER:
        case LIRA_EXPR_STRING:
        case LIRA_EXPR_NAME:
            return 1;
        case LIRA_EXPR_VARARG:
            return needs_vm(interp, expr->loc, "vararg expressions");
        case LIRA_EXPR_PAREN:
            return validate_expr(interp, expr->as.paren.inner);
        case LIRA_EXPR_UNARY:
            return validate_expr(interp, expr->as.unary.operand);
        case LIRA_EXPR_BINARY:
            return validate_expr(interp, expr->as.binary.left) &&
                   validate_expr(interp, expr->as.binary.right);
        case LIRA_EXPR_CALL:
            return validate_expr(interp, expr->as.call.callee) &&
                   validate_expr_list(interp, expr->as.call.args);
        case LIRA_EXPR_METHOD_CALL:
            return validate_expr(interp, expr->as.method_call.object) &&
                   validate_expr_list(interp, expr->as.method_call.args);
        case LIRA_EXPR_INDEX:
            return validate_expr(interp, expr->as.index.object) &&
                   validate_expr(interp, expr->as.index.key);
        case LIRA_EXPR_TABLE:
            for (const LiraTableField *field = expr->as.table_fields; field;
                 field = field->next) {
                if (field->kind == LIRA_FIELD_INDEX &&
                    !validate_expr(interp, field->key)) {
                    return 0;
                }
                if (!validate_expr(interp, field->value)) {
                    return 0;
                }
            }
            return 1;
        case LIRA_EXPR_FUNCTION:
            return validate_function(interp, expr->as.function);
    }
    interp_error(interp, expr->loc, "internal error: unknown expression");
    return 0;
}

static int validate_stmt(LiraInterpreter *interp, const LiraStmt *stmt,
                         int loop_depth) {
    switch (stmt->kind) {
        case LIRA_STMT_LOCAL:
            return validate_expr_list(interp, stmt->as.local.values);
        case LIRA_STMT_LOCAL_FUNCTION:
            return validate_function(interp,
                                     stmt->as.local_function.function);
        case LIRA_STMT_ASSIGN:
            return validate_expr_list(interp, stmt->as.assign.targets) &&
                   validate_expr_list(interp, stmt->as.assign.values);
        case LIRA_STMT_CALL:
            return validate_expr(interp, stmt->as.call.call);
        case LIRA_STMT_DO:
            return validate_block(interp, stmt->as.do_block.body, loop_depth);
        case LIRA_STMT_IF:
            for (const LiraIfBranch *branch = stmt->as.if_stmt.branches;
                 branch; branch = branch->next) {
                if (!validate_expr(interp, branch->condition) ||
                    !validate_block(interp, branch->body, loop_depth)) {
                    return 0;
                }
            }
            if (stmt->as.if_stmt.else_block) {
                return validate_block(interp, stmt->as.if_stmt.else_block,
                                      loop_depth);
            }
            return 1;
        case LIRA_STMT_WHILE:
            return validate_expr(interp, stmt->as.while_stmt.condition) &&
                   validate_block(interp, stmt->as.while_stmt.body,
                                  loop_depth + 1);
        case LIRA_STMT_REPEAT:
            return validate_block(interp, stmt->as.repeat_stmt.body,
                                  loop_depth + 1) &&
                   validate_expr(interp, stmt->as.repeat_stmt.condition);
        case LIRA_STMT_NUM_FOR:
            return validate_expr(interp, stmt->as.num_for.start) &&
                   validate_expr(interp, stmt->as.num_for.limit) &&
                   validate_expr(interp, stmt->as.num_for.step) &&
                   validate_block(interp, stmt->as.num_for.body,
                                  loop_depth + 1);
        case LIRA_STMT_GEN_FOR:
            return needs_vm(interp, stmt->loc, "generic for loops") &&
                   validate_expr_list(interp, stmt->as.gen_for.iterators) &&
                   validate_block(interp, stmt->as.gen_for.body,
                                  loop_depth + 1);
        case LIRA_STMT_COMPOUND:
            return needs_vm(interp, stmt->loc, "compound assignments") &&
                   validate_expr(interp, stmt->as.compound.target) &&
                   validate_expr(interp, stmt->as.compound.value);
        case LIRA_STMT_CONTINUE:
            if (loop_depth == 0) {
                interp_error(interp, stmt->loc, "continue outside loop");
                return 0;
            }
            return needs_vm(interp, stmt->loc, "continue statements");
        case LIRA_STMT_FUNCTION:
            return validate_function(interp, stmt->as.function_stmt.function);
        case LIRA_STMT_RETURN:
            return validate_expr_list(interp, stmt->as.return_stmt.values);
        case LIRA_STMT_BREAK:
            if (loop_depth == 0) {
                interp_error(interp, stmt->loc, "break outside loop");
                return 0;
            }
            return 1;
    }
    interp_error(interp, stmt->loc, "internal error: unknown statement");
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Expressions                                                               */
/* ------------------------------------------------------------------------- */

static int eval_expr(LiraInterpreter *interp, const LiraExpr *expr,
                     LiraEnv *env, LiraValue *out);
static Flow exec_statements(LiraInterpreter *interp,
                            const LiraStmtList *statements, LiraEnv **env);
static Flow exec_stmt(LiraInterpreter *interp, const LiraStmt *stmt,
                      LiraEnv **env);

static int string_compare(LiraValue left, LiraValue right) {
    size_t left_length = left.as.string->length;
    size_t right_length = right.as.string->length;
    size_t min_length = left_length < right_length ? left_length : right_length;
    int cmp = 0;
    if (min_length > 0) {
        cmp = memcmp(left.as.string->data, right.as.string->data, min_length);
    }
    if (cmp != 0) {
        return cmp < 0 ? -1 : 1;
    }
    if (left_length < right_length) {
        return -1;
    }
    if (left_length > right_length) {
        return 1;
    }
    return 0;
}

int lira_op_compare(LiraInterpreter *interp, LiraBinaryOp op,
                           LiraValue left, LiraValue right, LiraLoc loc,
                           LiraValue *out) {
    if (left.type == LIRA_VAL_NUMBER && right.type == LIRA_VAL_NUMBER) {
        double a = left.as.number;
        double b = right.as.number;
        int result = 0;
        switch (op) {
            case LIRA_BINOP_LT: result = a < b; break;
            case LIRA_BINOP_LE: result = a <= b; break;
            case LIRA_BINOP_GT: result = a > b; break;
            case LIRA_BINOP_GE: result = a >= b; break;
            default: break;
        }
        *out = lira_value_bool(result);
        return 1;
    }
    if (left.type == LIRA_VAL_STRING && right.type == LIRA_VAL_STRING) {
        int cmp = string_compare(left, right);
        int result = 0;
        switch (op) {
            case LIRA_BINOP_LT: result = cmp < 0; break;
            case LIRA_BINOP_LE: result = cmp <= 0; break;
            case LIRA_BINOP_GT: result = cmp > 0; break;
            case LIRA_BINOP_GE: result = cmp >= 0; break;
            default: break;
        }
        *out = lira_value_bool(result);
        return 1;
    }
    interp_error(interp, loc, "attempt to compare %s with %s",
                 lira_value_type_name(left.type),
                 lira_value_type_name(right.type));
    return 0;
}

static int eval_arithmetic(LiraInterpreter *interp, LiraBinaryOp op,
                           LiraValue left, LiraValue right, LiraLoc loc,
                           LiraValue *out) {
    double a;
    double b;
    double result;
    if (left.type != LIRA_VAL_NUMBER || right.type != LIRA_VAL_NUMBER) {
        LiraValue bad = left.type != LIRA_VAL_NUMBER ? left : right;
        interp_error(interp, loc, "attempt to perform arithmetic on a %s value",
                     lira_value_type_name(bad.type));
        return 0;
    }
    a = left.as.number;
    b = right.as.number;
    switch (op) {
        case LIRA_BINOP_ADD: result = a + b; break;
        case LIRA_BINOP_SUB: result = a - b; break;
        case LIRA_BINOP_MUL: result = a * b; break;
        case LIRA_BINOP_DIV: result = a / b; break;
        case LIRA_BINOP_IDIV: result = floor(a / b); break;
        case LIRA_BINOP_MOD: {
            double remainder = fmod(a, b);
            if (remainder != 0.0 && ((remainder < 0.0) != (b < 0.0))) {
                remainder += b;
            }
            result = remainder;
            break;
        }
        case LIRA_BINOP_POW: result = pow(a, b); break;
        default:
            interp_error(interp, loc,
                         "internal error: unsupported arithmetic operator");
            return 0;
    }
    *out = lira_value_number(result);
    return 1;
}

static int check_table_key(LiraInterpreter *interp, LiraValue key,
                           LiraLoc loc) {
    if (key.type == LIRA_VAL_NIL) {
        interp_error(interp, loc, "table index is nil");
        return 0;
    }
    if (key.type == LIRA_VAL_NUMBER && key.as.number != key.as.number) {
        interp_error(interp, loc, "table index is NaN");
        return 0;
    }
    return 1;
}

static LiraValue table_get_or_nil(const LiraTable *table, LiraValue key) {
    LiraValue value;
    if (lira_table_get(table, key, &value)) {
        return value;
    }
    return lira_value_nil();
}

static LiraValue table_get_name(const LiraTable *table, const char *name) {
    LiraValue value;
    if (lira_table_get_str(table, name, strlen(name), &value)) {
        return value;
    }
    return lira_value_nil();
}

static int concat_bytes(LiraValue value, char buffer[64], const char **data,
                        size_t *length) {
    if (value.type == LIRA_VAL_STRING) {
        *data = value.as.string->data;
        *length = value.as.string->length;
        return 1;
    }
    if (value.type == LIRA_VAL_NUMBER) {
        int written = snprintf(buffer, 64u, "%.14g", value.as.number);
        if (written < 0) {
            return 0;
        }
        *data = buffer;
        *length = (size_t)written < 64u ? (size_t)written : 63u;
        return 1;
    }
    return 0;
}

int lira_op_concat(LiraInterpreter *interp, LiraValue left,
                       LiraValue right, LiraLoc loc, LiraValue *out) {
    char left_buffer[64];
    char right_buffer[64];
    const char *left_data = NULL;
    const char *right_data = NULL;
    size_t left_length = 0;
    size_t right_length = 0;
    size_t total;
    LiraString *string;

    if (!concat_bytes(left, left_buffer, &left_data, &left_length)) {
        interp_error(interp, loc, "attempt to concatenate a %s value",
                     lira_value_type_name(left.type));
        return 0;
    }
    if (!concat_bytes(right, right_buffer, &right_data, &right_length)) {
        interp_error(interp, loc, "attempt to concatenate a %s value",
                     lira_value_type_name(right.type));
        return 0;
    }
    if (left_length > ((size_t)-1) - right_length - 1u) {
        interp_error(interp, loc, "string too long");
        return 0;
    }
    total = left_length + right_length;
    if (total <= LIRA_SHORT_STRING) {
        char bytes[LIRA_SHORT_STRING];
        memcpy(bytes, left_data, left_length);
        memcpy(bytes + left_length, right_data, right_length);
        string = lira_string_new(&interp->gc, bytes, total);
    } else {
        /* Filled in place; the operands are rooted and do not move. */
        string = lira_string_alloc(&interp->gc, total);
        if (string) {
            memcpy(string->data, left_data, left_length);
            memcpy(string->data + left_length, right_data, right_length);
        }
    }
    if (!string) {
        interp_error(interp, loc, "out of memory");
        return 0;
    }
    *out = lira_value_string(string);
    return 1;
}

static int call_closure(LiraInterpreter *interp, LiraClosure *closure,
                        size_t argc, const LiraValue *argv, LiraLoc loc,
                        LiraValue *out) {
    const LiraFunctionExpr *fn = closure->fn;
    const LiraNameList *param;
    size_t param_count = 0;
    size_t arg_index = 0;
    LiraEnv *call_env;
    LiraEnv *current;
    Flow flow;

    if (!fn) {
        interp_error(interp, loc, "attempt to call a function value");
        return 0;
    }
    if (interp->call_depth >= LIRA_MAX_CALL_DEPTH) {
        interp_error(interp, loc, "stack overflow");
        return 0;
    }
    for (param = fn->params; param; param = param->next) {
        param_count++;
    }
    /* Method syntax is desugared by the parser: an implicit `self` parameter
     * is prepended to fn->params, so method calls work through the regular
     * parameter binding below. */
    call_env = lira_env_new(&interp->gc, closure->env, param_count);
    if (!call_env) {
        interp_error(interp, loc, "out of memory");
        return 0;
    }
    for (param = fn->params; param; param = param->next) {
        LiraValue value =
            arg_index < argc ? argv[arg_index] : lira_value_nil();
        arg_index++;
        if (!lira_env_add(&interp->gc, call_env, param->name, value)) {
            interp_error(interp, loc, "out of memory");
            return 0;
        }
    }
    interp->call_depth++;
    current = call_env;
    flow = exec_statements(interp, fn->body->statements, &current);
    interp->call_depth--;
    if (flow == FLOW_ERROR) {
        interp->return_value = lira_value_nil();
        return 0;
    }
    if (flow == FLOW_BREAK) {
        interp->return_value = lira_value_nil();
        interp_error(interp, loc, "break outside loop");
        return 0;
    }
    if (flow == FLOW_RETURN) {
        *out = interp->return_value;
    } else {
        *out = lira_value_nil();
    }
    /* The caller now owns the result; do not keep it rooted here. */
    interp->return_value = lira_value_nil();
    return 1;
}

static int call_value(LiraInterpreter *interp, LiraValue callee, size_t argc,
                      const LiraValue *argv, LiraLoc loc, LiraValue *out) {
    if (callee.type == LIRA_VAL_NATIVE) {
        /* Builtins take their arguments on the value stack. */
        size_t base = interp->sp;
        size_t i;
        int results;
        if (base + argc + LIRA_STACK_MARGIN > LIRA_STACK_SIZE) {
            interp_error(interp, loc, "stack overflow");
            return 0;
        }
        for (i = 0; i < argc; i++) {
            interp->stack[base + i] = argv[i];
        }
        interp->sp = base + argc;
        results = callee.as.native->fn(interp, (int)argc,
                                       interp->stack + base);
        if (results < 0) {
            if (interp->error->line == 0) {
                interp->error->line = loc.line;
                interp->error->column = loc.column;
            }
            interp->sp = base;
            return 0;
        }
        *out = results > 0 ? interp->stack[base] : lira_value_nil();
        interp->sp = base;
        return 1;
    }
    if (callee.type == LIRA_VAL_CLOSURE && callee.as.closure) {
        return call_closure(interp, callee.as.closure, argc, argv, loc, out);
    }
    interp_error(interp, loc, "attempt to call a %s value",
                 lira_value_type_name(callee.type));
    return 0;
}

static int eval_call_expr(LiraInterpreter *interp, const LiraExpr *expr,
                          LiraEnv *env, LiraValue *out) {
    LiraValue callee;
    LiraValue *argv = NULL;
    LiraRoot *arg_roots = NULL;
    LiraRoot callee_root;
    LiraRoot *saved = interp->roots;
    size_t argc = 0;
    size_t index = 0;
    int ok = 1;

    for (const LiraExprList *item = expr->as.call.args; item;
         item = item->next) {
        argc++;
    }
    if (!eval_expr(interp, expr->as.call.callee, env, &callee)) {
        return 0;
    }
    root_push_value(interp, &callee_root, callee);
    if (argc > 0) {
        if (argc > ((size_t)-1) / sizeof(LiraValue) ||
            argc > ((size_t)-1) / sizeof(LiraRoot)) {
            interp_error(interp, expr->loc, "out of memory");
            interp->roots = saved;
            return 0;
        }
        argv = (LiraValue *)malloc(argc * sizeof(LiraValue));
        arg_roots = (LiraRoot *)malloc(argc * sizeof(LiraRoot));
        if (!argv || !arg_roots) {
            free(argv);
            free(arg_roots);
            interp_error(interp, expr->loc, "out of memory");
            interp->roots = saved;
            return 0;
        }
    }
    for (const LiraExprList *item = expr->as.call.args; item;
         item = item->next) {
        if (!eval_expr(interp, item->expr, env, &argv[index])) {
            ok = 0;
            break;
        }
        arg_roots[index].object = value_gc(argv[index]);
        arg_roots[index].prev = interp->roots;
        interp->roots = &arg_roots[index];
        index++;
    }
    if (ok) {
        ok = call_value(interp, callee, argc, argv, expr->loc, out);
    }
    interp->roots = saved;
    free(argv);
    free(arg_roots);
    return ok;
}

static int eval_method_call_expr(LiraInterpreter *interp,
                                 const LiraExpr *expr, LiraEnv *env,
                                 LiraValue *out) {
    LiraValue object;
    LiraValue method;
    LiraValue *argv = NULL;
    LiraRoot *arg_roots = NULL;
    LiraRoot object_root;
    LiraRoot method_root;
    LiraRoot *saved = interp->roots;
    size_t arg_count = 0;
    size_t argc;
    size_t index = 1;
    int ok = 1;

    for (const LiraExprList *item = expr->as.method_call.args; item;
         item = item->next) {
        arg_count++;
    }
    if (!eval_expr(interp, expr->as.method_call.object, env, &object)) {
        return 0;
    }
    root_push_value(interp, &object_root, object);
    if (object.type != LIRA_VAL_TABLE || !object.as.table) {
        interp_error(interp, expr->loc, "attempt to index a %s value",
                     lira_value_type_name(object.type));
        interp->roots = saved;
        return 0;
    }
    method = table_get_name(object.as.table, expr->as.method_call.method);
    root_push_value(interp, &method_root, method);
    argc = arg_count + 1u;
    if (argc > ((size_t)-1) / sizeof(LiraValue) ||
        argc > ((size_t)-1) / sizeof(LiraRoot)) {
        interp_error(interp, expr->loc, "out of memory");
        interp->roots = saved;
        return 0;
    }
    argv = (LiraValue *)malloc(argc * sizeof(LiraValue));
    arg_roots = (LiraRoot *)malloc(argc * sizeof(LiraRoot));
    if (!argv || !arg_roots) {
        free(argv);
        free(arg_roots);
        interp_error(interp, expr->loc, "out of memory");
        interp->roots = saved;
        return 0;
    }
    argv[0] = object;
    arg_roots[0].object = value_gc(object);
    arg_roots[0].prev = interp->roots;
    interp->roots = &arg_roots[0];
    for (const LiraExprList *item = expr->as.method_call.args; item;
         item = item->next) {
        if (!eval_expr(interp, item->expr, env, &argv[index])) {
            ok = 0;
            break;
        }
        arg_roots[index].object = value_gc(argv[index]);
        arg_roots[index].prev = interp->roots;
        interp->roots = &arg_roots[index];
        index++;
    }
    if (ok) {
        ok = call_value(interp, method, argc, argv, expr->loc, out);
    }
    interp->roots = saved;
    free(argv);
    free(arg_roots);
    return ok;
}

static int eval_table_expr(LiraInterpreter *interp, const LiraExpr *expr,
                           LiraEnv *env, LiraValue *out) {
    LiraTable *table = lira_table_new(&interp->gc);
    LiraRoot table_root;
    LiraRoot *saved;
    size_t array_index = 0;
    int ok = 1;

    if (!table) {
        interp_error(interp, expr->loc, "out of memory");
        return 0;
    }
    saved = interp->roots;
    root_push_object(interp, &table_root, &table->gc);
    for (const LiraTableField *field = expr->as.table_fields; field;
         field = field->next) {
        LiraValue key = lira_value_nil();
        LiraValue value;
        LiraRoot key_root;
        LiraRoot value_root;
        LiraRoot *field_saved = interp->roots;

        if (field->kind == LIRA_FIELD_ARRAY) {
            array_index++;
            key = lira_value_number((double)array_index);
        } else if (field->kind == LIRA_FIELD_NAMED) {
            key = lira_value_string(lira_string_new(
                &interp->gc, field->name, strlen(field->name)));
            if (key.type == LIRA_VAL_NIL) {
                interp_error(interp, field->loc, "out of memory");
                ok = 0;
                break;
            }
            root_push_value(interp, &key_root, key);
        } else {
            if (!eval_expr(interp, field->key, env, &key)) {
                ok = 0;
                break;
            }
            root_push_value(interp, &key_root, key);
        }
        if (!eval_expr(interp, field->value, env, &value)) {
            interp->roots = field_saved;
            ok = 0;
            break;
        }
        root_push_value(interp, &value_root, value);
        if (check_table_key(interp, key, field->loc)) {
            if (!lira_table_set(&interp->gc, table, key, value)) {
                interp_error(interp, field->loc, "out of memory");
                ok = 0;
            }
        } else {
            ok = 0;
        }
        interp->roots = field_saved;
        if (!ok) {
            break;
        }
    }
    if (ok) {
        *out = lira_value_table(table);
    }
    interp->roots = saved;
    return ok;
}

static int eval_expr_inner(LiraInterpreter *interp, const LiraExpr *expr,
                           LiraEnv *env, LiraValue *out) {
    switch (expr->kind) {
        case LIRA_EXPR_NIL:
            *out = lira_value_nil();
            return 1;
        case LIRA_EXPR_BOOL:
            *out = lira_value_bool(expr->as.boolean);
            return 1;
        case LIRA_EXPR_NUMBER:
            *out = lira_value_number(expr->as.number);
            return 1;
        case LIRA_EXPR_STRING: {
            LiraString *string = lira_string_new(&interp->gc,
                                                 expr->as.string.data,
                                                 expr->as.string.length);
            if (!string) {
                interp_error(interp, expr->loc, "out of memory");
                return 0;
            }
            *out = lira_value_string(string);
            return 1;
        }
        case LIRA_EXPR_NAME: {
            LiraValue value;
            if (env_get(env, expr->as.name, &value)) {
                *out = value;
            } else {
                *out = lira_value_nil();
            }
            return 1;
        }
        case LIRA_EXPR_PAREN:
            return eval_expr(interp, expr->as.paren.inner, env, out);
        case LIRA_EXPR_VARARG:
            return unsupported(interp, expr->loc,
                               "vararg expressions are not supported yet");
        case LIRA_EXPR_UNARY: {
            LiraValue operand;
            if (!eval_expr(interp, expr->as.unary.operand, env, &operand)) {
                return 0;
            }
            switch (expr->as.unary.op) {
                case LIRA_UNOP_NEG:
                    if (operand.type != LIRA_VAL_NUMBER) {
                        interp_error(
                            interp, expr->loc,
                            "attempt to perform arithmetic on a %s value",
                            lira_value_type_name(operand.type));
                        return 0;
                    }
                    *out = lira_value_number(-operand.as.number);
                    return 1;
                case LIRA_UNOP_NOT:
                    *out = lira_value_bool(!lira_value_is_truthy(operand));
                    return 1;
                case LIRA_UNOP_LEN:
                    if (operand.type == LIRA_VAL_BUFFER) {
                        *out = lira_value_number(
                            (double)operand.as.buffer->length);
                        return 1;
                    }
                    if (operand.type == LIRA_VAL_STRING) {
                        *out = lira_value_number(
                            (double)operand.as.string->length);
                        return 1;
                    }
                    if (operand.type == LIRA_VAL_TABLE && operand.as.table) {
                        *out = lira_value_number(
                            (double)operand.as.table->array_len);
                        return 1;
                    }
                    interp_error(interp, expr->loc,
                                 "attempt to get length of a %s value",
                                 lira_value_type_name(operand.type));
                    return 0;
            }
            interp_error(interp, expr->loc,
                         "internal error: unknown unary operator");
            return 0;
        }
        case LIRA_EXPR_BINARY: {
            LiraBinaryOp op = expr->as.binary.op;
            LiraValue left;
            LiraValue right;
            if (op == LIRA_BINOP_AND || op == LIRA_BINOP_OR) {
                int truthy;
                if (!eval_expr(interp, expr->as.binary.left, env, &left)) {
                    return 0;
                }
                truthy = lira_value_is_truthy(left);
                if ((op == LIRA_BINOP_AND) ? !truthy : truthy) {
                    *out = left;
                    return 1;
                }
                return eval_expr(interp, expr->as.binary.right, env, out);
            }
            {
                LiraRoot left_root;
                LiraRoot right_root;
                LiraRoot *saved = interp->roots;
                int ok = 0;
                if (!eval_expr(interp, expr->as.binary.left, env, &left)) {
                    return 0;
                }
                root_push_value(interp, &left_root, left);
                if (!eval_expr(interp, expr->as.binary.right, env, &right)) {
                    interp->roots = saved;
                    return 0;
                }
                root_push_value(interp, &right_root, right);
                switch (op) {
                    case LIRA_BINOP_EQ:
                        *out = lira_value_bool(lira_value_equal(left, right));
                        ok = 1;
                        break;
                    case LIRA_BINOP_NE:
                        *out =
                            lira_value_bool(!lira_value_equal(left, right));
                        ok = 1;
                        break;
                    case LIRA_BINOP_LT:
                    case LIRA_BINOP_LE:
                    case LIRA_BINOP_GT:
                    case LIRA_BINOP_GE:
                        ok = lira_op_compare(interp, op, left, right,
                                             expr->loc, out);
                        break;
                    case LIRA_BINOP_ADD:
                    case LIRA_BINOP_SUB:
                    case LIRA_BINOP_MUL:
                    case LIRA_BINOP_DIV:
                    case LIRA_BINOP_IDIV:
                    case LIRA_BINOP_MOD:
                    case LIRA_BINOP_POW:
                        ok = eval_arithmetic(interp, op, left, right,
                                             expr->loc, out);
                        break;
                    case LIRA_BINOP_CONCAT:
                        ok = lira_op_concat(interp, left, right, expr->loc, out);
                        break;
                    case LIRA_BINOP_AND:
                    case LIRA_BINOP_OR:
                        break;
                }
                interp->roots = saved;
                return ok;
            }
        }
        case LIRA_EXPR_CALL:
            return eval_call_expr(interp, expr, env, out);
        case LIRA_EXPR_METHOD_CALL:
            return eval_method_call_expr(interp, expr, env, out);
        case LIRA_EXPR_INDEX: {
            LiraValue object;
            LiraValue key;
            LiraRoot object_root;
            LiraRoot key_root;
            LiraRoot *saved = interp->roots;
            if (!eval_expr(interp, expr->as.index.object, env, &object)) {
                return 0;
            }
            root_push_value(interp, &object_root, object);
            if (object.type != LIRA_VAL_TABLE || !object.as.table) {
                interp_error(interp, expr->loc, "attempt to index a %s value",
                             lira_value_type_name(object.type));
                interp->roots = saved;
                return 0;
            }
            if (!eval_expr(interp, expr->as.index.key, env, &key)) {
                interp->roots = saved;
                return 0;
            }
            root_push_value(interp, &key_root, key);
            *out = table_get_or_nil(object.as.table, key);
            interp->roots = saved;
            return 1;
        }
        case LIRA_EXPR_TABLE:
            return eval_table_expr(interp, expr, env, out);
        case LIRA_EXPR_FUNCTION: {
            LiraClosure *closure = lira_closure_new(
                &interp->gc, expr->as.function, env, NULL, 0);
            if (!closure) {
                interp_error(interp, expr->loc, "out of memory");
                return 0;
            }
            *out = lira_value_closure(closure);
            return 1;
        }
    }
    interp_error(interp, expr->loc, "internal error: unknown expression");
    return 0;
}

static int eval_expr(LiraInterpreter *interp, const LiraExpr *expr,
                     LiraEnv *env, LiraValue *out) {
    int ok;
    if (interp->c_depth >= LIRA_MAX_C_DEPTH) {
        interp_error(interp, expr->loc, "stack overflow");
        return 0;
    }
    interp->c_depth++;
    ok = eval_expr_inner(interp, expr, env, out);
    interp->c_depth--;
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Statements                                                                */
/* ------------------------------------------------------------------------- */

static Flow exec_statements(LiraInterpreter *interp,
                            const LiraStmtList *statements, LiraEnv **env) {
    LiraRoot env_root;
    LiraRoot *saved = interp->roots;
    Flow flow = FLOW_OK;
    root_push_object(interp, &env_root, &(*env)->gc);
    for (const LiraStmtList *item = statements; item; item = item->next) {
        flow = exec_stmt(interp, item->stmt, env);
        env_root.object = &(*env)->gc;
        if (flow != FLOW_OK) {
            break;
        }
    }
    interp->roots = saved;
    return flow;
}

static Flow exec_scoped_block(LiraInterpreter *interp,
                              const LiraBlock *block, LiraEnv *parent) {
    LiraEnv *env = lira_env_new(&interp->gc, parent, 0);
    if (!env) {
        interp_error(interp, block->loc, "out of memory");
        return FLOW_ERROR;
    }
    return exec_statements(interp, block->statements, &env);
}

static Flow exec_local(LiraInterpreter *interp, const LiraStmt *stmt,
                       LiraEnv **env) {
    LiraEnv *old_env = *env;
    LiraEnv *new_env;
    LiraRoot env_root;
    LiraRoot *saved = interp->roots;
    size_t count = 0;
    size_t index = 0;

    for (const LiraNameList *name = stmt->as.local.names; name;
         name = name->next) {
        count++;
    }
    new_env = lira_env_new(&interp->gc, old_env, count);
    if (!new_env) {
        interp_error(interp, stmt->loc, "out of memory");
        return FLOW_ERROR;
    }
    root_push_object(interp, &env_root, &new_env->gc);
    for (const LiraNameList *name = stmt->as.local.names; name;
         name = name->next) {
        if (!lira_env_add(&interp->gc, new_env, name->name,
                          lira_value_nil())) {
            interp_error(interp, stmt->loc, "out of memory");
            interp->roots = saved;
            return FLOW_ERROR;
        }
    }
    for (const LiraExprList *item = stmt->as.local.values; item;
         item = item->next, index++) {
        LiraValue value;
        if (!eval_expr(interp, item->expr, old_env, &value)) {
            interp->roots = saved;
            return FLOW_ERROR;
        }
        if (index < count) {
            new_env->bindings[index].value = value;
        }
    }
    *env = new_env;
    interp->roots = saved;
    return FLOW_OK;
}

static Flow exec_local_function(LiraInterpreter *interp,
                                const LiraStmt *stmt, LiraEnv **env) {
    const LiraLocalFunctionStmt *lf = &stmt->as.local_function;
    LiraEnv *new_env;
    LiraClosure *closure;
    LiraRoot env_root;
    LiraRoot *saved = interp->roots;

    new_env = lira_env_new(&interp->gc, *env, 1u);
    if (!new_env) {
        interp_error(interp, stmt->loc, "out of memory");
        return FLOW_ERROR;
    }
    root_push_object(interp, &env_root, &new_env->gc);
    if (!lira_env_add(&interp->gc, new_env, lf->name, lira_value_nil())) {
        interp_error(interp, stmt->loc, "out of memory");
        interp->roots = saved;
        return FLOW_ERROR;
    }
    closure = lira_closure_new(&interp->gc, lf->function, new_env, lf->name,
                               0);
    if (!closure) {
        interp_error(interp, stmt->loc, "out of memory");
        interp->roots = saved;
        return FLOW_ERROR;
    }
    new_env->bindings[0].value = lira_value_closure(closure);
    *env = new_env;
    interp->roots = saved;
    return FLOW_OK;
}

static const char *path_last_name(const LiraNameList *path) {
    const char *name = NULL;
    for (; path; path = path->next) {
        name = path->name;
    }
    return name;
}

static Flow exec_function_stmt(LiraInterpreter *interp,
                               const LiraStmt *stmt, LiraEnv **env) {
    const LiraFunctionStmt *fs = &stmt->as.function_stmt;
    LiraClosure *closure;
    LiraValue closure_value;
    LiraRoot closure_root;
    LiraRoot *saved = interp->roots;
    const LiraNameList *name;
    LiraValue target;
    LiraRoot target_root;

    if (!fs->path) {
        interp_error(interp, stmt->loc, "internal error: empty function name");
        return FLOW_ERROR;
    }
    closure = lira_closure_new(&interp->gc, fs->function, *env,
                               path_last_name(fs->path), fs->is_method);
    if (!closure) {
        interp_error(interp, stmt->loc, "out of memory");
        return FLOW_ERROR;
    }
    closure_value = lira_value_closure(closure);
    root_push_value(interp, &closure_root, closure_value);
    if (!fs->path->next) {
        if (!env_assign(&interp->gc, *env, fs->path->name, closure_value)) {
            interp_error(interp, stmt->loc, "out of memory");
            interp->roots = saved;
            return FLOW_ERROR;
        }
        interp->roots = saved;
        return FLOW_OK;
    }
    if (!env_get(*env, fs->path->name, &target)) {
        target = lira_value_nil();
    }
    root_push_value(interp, &target_root, target);
    for (name = fs->path->next; name; name = name->next) {
        if (target.type != LIRA_VAL_TABLE || !target.as.table) {
            interp_error(interp, stmt->loc, "attempt to index a %s value",
                         lira_value_type_name(target.type));
            interp->roots = saved;
            return FLOW_ERROR;
        }
        if (!name->next) {
            if (!lira_table_set_str(&interp->gc, target.as.table, name->name,
                                    strlen(name->name), closure_value)) {
                interp_error(interp, stmt->loc, "out of memory");
                interp->roots = saved;
                return FLOW_ERROR;
            }
        } else {
            target = table_get_name(target.as.table, name->name);
            target_root.object = value_gc(target);
        }
    }
    interp->roots = saved;
    return FLOW_OK;
}

typedef struct {
    const LiraExpr *expr;
    LiraValue object;
    LiraValue key;
} AssignTarget;

static Flow exec_assign(LiraInterpreter *interp, const LiraStmt *stmt,
                        LiraEnv **env) {
    size_t value_count = 0;
    size_t target_count = 0;
    size_t index = 0;
    LiraValue *values = NULL;
    LiraRoot *value_roots = NULL;
    AssignTarget *targets = NULL;
    LiraRoot *target_roots = NULL;
    LiraRoot *saved = interp->roots;
    Flow flow = FLOW_OK;

    for (const LiraExprList *item = stmt->as.assign.values; item;
         item = item->next) {
        value_count++;
    }
    for (const LiraExprList *item = stmt->as.assign.targets; item;
         item = item->next) {
        target_count++;
    }
    if (value_count > ((size_t)-1) / sizeof(LiraValue) ||
        value_count > ((size_t)-1) / sizeof(LiraRoot) ||
        target_count > ((size_t)-1) / sizeof(AssignTarget) ||
        target_count > ((size_t)-1) / (2u * sizeof(LiraRoot))) {
        interp_error(interp, stmt->loc, "out of memory");
        return FLOW_ERROR;
    }
    if (value_count > 0) {
        values = (LiraValue *)malloc(value_count * sizeof(LiraValue));
        value_roots = (LiraRoot *)malloc(value_count * sizeof(LiraRoot));
    }
    if (target_count > 0) {
        targets = (AssignTarget *)calloc(target_count, sizeof(AssignTarget));
        target_roots = (LiraRoot *)malloc(2u * target_count * sizeof(LiraRoot));
    }
    if ((value_count > 0 && (!values || !value_roots)) ||
        (target_count > 0 && (!targets || !target_roots))) {
        free(values);
        free(value_roots);
        free(targets);
        free(target_roots);
        interp_error(interp, stmt->loc, "out of memory");
        return FLOW_ERROR;
    }

    /* Evaluate every right-hand side first and keep all results rooted. */
    index = 0;
    for (const LiraExprList *item = stmt->as.assign.values; item;
         item = item->next, index++) {
        if (!eval_expr(interp, item->expr, *env, &values[index])) {
            flow = FLOW_ERROR;
            break;
        }
        value_roots[index].object = value_gc(values[index]);
        value_roots[index].prev = interp->roots;
        interp->roots = &value_roots[index];
    }

    /* Evaluate all table/key expressions for indexed targets before writing
     * anything, so earlier writes cannot change later target indices. */
    if (flow == FLOW_OK) {
        size_t root_index = 0;
        index = 0;
        for (const LiraExprList *item = stmt->as.assign.targets; item;
             item = item->next, index++) {
            const LiraExpr *target = item->expr;
            targets[index].expr = target;
            targets[index].object = lira_value_nil();
            targets[index].key = lira_value_nil();
            if (target->kind == LIRA_EXPR_NAME) {
                continue;
            }
            if (target->kind != LIRA_EXPR_INDEX) {
                interp_error(interp, target->loc,
                             "internal error: invalid assignment target");
                flow = FLOW_ERROR;
                break;
            }
            {
                LiraValue object;
                LiraValue key;
                if (!eval_expr(interp, target->as.index.object, *env,
                               &object)) {
                    flow = FLOW_ERROR;
                    break;
                }
                targets[index].object = object;
                target_roots[root_index].object = value_gc(object);
                target_roots[root_index].prev = interp->roots;
                interp->roots = &target_roots[root_index];
                root_index++;
                if (object.type != LIRA_VAL_TABLE || !object.as.table) {
                    interp_error(interp, target->loc,
                                 "attempt to index a %s value",
                                 lira_value_type_name(object.type));
                    flow = FLOW_ERROR;
                    break;
                }
                if (!eval_expr(interp, target->as.index.key, *env, &key)) {
                    flow = FLOW_ERROR;
                    break;
                }
                targets[index].key = key;
                target_roots[root_index].object = value_gc(key);
                target_roots[root_index].prev = interp->roots;
                interp->roots = &target_roots[root_index];
                root_index++;
            }
        }
    }

    /* Now perform the writes; all values, objects and keys are rooted. */
    if (flow == FLOW_OK) {
        for (index = 0; index < target_count; index++) {
            LiraValue value = index < value_count ? values[index]
                                                  : lira_value_nil();
            const LiraExpr *target = targets[index].expr;
            if (target->kind == LIRA_EXPR_NAME) {
                if (!env_assign(&interp->gc, *env, target->as.name, value)) {
                    interp_error(interp, stmt->loc, "out of memory");
                    flow = FLOW_ERROR;
                    break;
                }
            } else {
                if (!check_table_key(interp, targets[index].key,
                                     target->loc)) {
                    flow = FLOW_ERROR;
                    break;
                }
                if (!lira_table_set(&interp->gc,
                                    targets[index].object.as.table,
                                    targets[index].key, value)) {
                    interp_error(interp, target->loc, "out of memory");
                    flow = FLOW_ERROR;
                    break;
                }
            }
        }
    }
    interp->roots = saved;
    free(values);
    free(value_roots);
    free(targets);
    free(target_roots);
    return flow;
}

static Flow exec_num_for(LiraInterpreter *interp, const LiraStmt *stmt,
                         LiraEnv *env) {
    LiraValue start_value;
    LiraValue limit_value;
    LiraValue step_value;
    double current;
    double limit;
    double step;

    if (!eval_expr(interp, stmt->as.num_for.start, env, &start_value) ||
        !eval_expr(interp, stmt->as.num_for.limit, env, &limit_value) ||
        !eval_expr(interp, stmt->as.num_for.step, env, &step_value)) {
        return FLOW_ERROR;
    }
    if (start_value.type != LIRA_VAL_NUMBER) {
        interp_error(interp, stmt->as.num_for.start->loc,
                     "'for' initial value must be a number");
        return FLOW_ERROR;
    }
    if (limit_value.type != LIRA_VAL_NUMBER) {
        interp_error(interp, stmt->as.num_for.limit->loc,
                     "'for' limit must be a number");
        return FLOW_ERROR;
    }
    if (step_value.type != LIRA_VAL_NUMBER) {
        interp_error(interp, stmt->as.num_for.step->loc,
                     "'for' step must be a number");
        return FLOW_ERROR;
    }
    if (step_value.as.number == 0.0) {
        interp_error(interp, stmt->as.num_for.step->loc, "'for' step is zero");
        return FLOW_ERROR;
    }

    current = start_value.as.number;
    limit = limit_value.as.number;
    step = step_value.as.number;

    for (;;) {
        int in_range = step > 0.0 ? (current <= limit) : (current >= limit);
        LiraEnv *iteration;
        LiraEnv *current_env;
        Flow flow;
        double next;
        if (!in_range) {
            break;
        }
        iteration = lira_env_new(&interp->gc, env, 1u);
        if (!iteration) {
            interp_error(interp, stmt->loc, "out of memory");
            return FLOW_ERROR;
        }
        if (!lira_env_add(&interp->gc, iteration, stmt->as.num_for.name,
                          lira_value_number(current))) {
            interp_error(interp, stmt->loc, "out of memory");
            return FLOW_ERROR;
        }
        current_env = iteration;
        flow = exec_statements(interp, stmt->as.num_for.body->statements,
                               &current_env);
        if (flow == FLOW_BREAK) {
            return FLOW_OK;
        }
        if (flow != FLOW_OK) {
            return flow;
        }
        next = current + step;
        if (next == current) {
            break;
        }
        current = next;
    }
    return FLOW_OK;
}

static Flow exec_repeat(LiraInterpreter *interp, const LiraStmt *stmt,
                        LiraEnv *env) {
    for (;;) {
        LiraEnv *iteration = lira_env_new(&interp->gc, env, 0);
        LiraEnv *current;
        LiraRoot iteration_root;
        LiraRoot *saved = interp->roots;
        Flow flow;
        LiraValue condition;
        int ok;
        int done;

        if (!iteration) {
            interp_error(interp, stmt->loc, "out of memory");
            return FLOW_ERROR;
        }
        root_push_object(interp, &iteration_root, &iteration->gc);
        current = iteration;
        flow = exec_statements(interp, stmt->as.repeat_stmt.body->statements,
                               &current);
        if (flow == FLOW_BREAK) {
            interp->roots = saved;
            return FLOW_OK;
        }
        if (flow != FLOW_OK) {
            interp->roots = saved;
            return flow;
        }
        iteration_root.object = &current->gc;
        ok = eval_expr(interp, stmt->as.repeat_stmt.condition, current,
                       &condition);
        done = ok ? lira_value_is_truthy(condition) : 0;
        interp->roots = saved;
        if (!ok) {
            return FLOW_ERROR;
        }
        if (done) {
            return FLOW_OK;
        }
    }
}

static Flow exec_stmt_inner(LiraInterpreter *interp, const LiraStmt *stmt,
                            LiraEnv **env) {
    switch (stmt->kind) {
        case LIRA_STMT_LOCAL:
            return exec_local(interp, stmt, env);
        case LIRA_STMT_LOCAL_FUNCTION:
            return exec_local_function(interp, stmt, env);
        case LIRA_STMT_ASSIGN:
            return exec_assign(interp, stmt, env);
        case LIRA_STMT_CALL: {
            LiraValue ignored;
            if (!eval_expr(interp, stmt->as.call.call, *env, &ignored)) {
                return FLOW_ERROR;
            }
            return FLOW_OK;
        }
        case LIRA_STMT_DO:
            return exec_scoped_block(interp, stmt->as.do_block.body, *env);
        case LIRA_STMT_IF:
            for (const LiraIfBranch *branch = stmt->as.if_stmt.branches;
                 branch; branch = branch->next) {
                LiraValue condition;
                if (!eval_expr(interp, branch->condition, *env,
                               &condition)) {
                    return FLOW_ERROR;
                }
                if (lira_value_is_truthy(condition)) {
                    return exec_scoped_block(interp, branch->body, *env);
                }
            }
            if (stmt->as.if_stmt.else_block) {
                return exec_scoped_block(interp, stmt->as.if_stmt.else_block,
                                         *env);
            }
            return FLOW_OK;
        case LIRA_STMT_WHILE:
            for (;;) {
                LiraValue condition;
                Flow flow;
                if (!eval_expr(interp, stmt->as.while_stmt.condition, *env,
                               &condition)) {
                    return FLOW_ERROR;
                }
                if (!lira_value_is_truthy(condition)) {
                    return FLOW_OK;
                }
                flow = exec_scoped_block(interp, stmt->as.while_stmt.body,
                                         *env);
                if (flow == FLOW_BREAK) {
                    return FLOW_OK;
                }
                if (flow != FLOW_OK) {
                    return flow;
                }
            }
        case LIRA_STMT_REPEAT:
            return exec_repeat(interp, stmt, *env);
        case LIRA_STMT_NUM_FOR:
            return exec_num_for(interp, stmt, *env);
        case LIRA_STMT_GEN_FOR:
            interp_error(interp, stmt->loc,
                         "generic for is not supported yet");
            return FLOW_ERROR;
        case LIRA_STMT_FUNCTION:
            return exec_function_stmt(interp, stmt, env);
        case LIRA_STMT_RETURN: {
            const LiraExprList *item = stmt->as.return_stmt.values;
            LiraValue value;
            LiraRoot value_root;
            LiraRoot *saved = interp->roots;
            if (!item) {
                interp->return_value = lira_value_nil();
                return FLOW_RETURN;
            }
            if (!eval_expr(interp, item->expr, *env, &value)) {
                return FLOW_ERROR;
            }
            /* Extra expressions are evaluated (for side effects) and
             * discarded until multiple returns exist in the runtime. Keep the
             * first value rooted while they run, and publish it only after
             * every expression succeeded so nested calls cannot clobber it. */
            root_push_value(interp, &value_root, value);
            for (item = item->next; item; item = item->next) {
                LiraValue ignored;
                if (!eval_expr(interp, item->expr, *env, &ignored)) {
                    interp->roots = saved;
                    return FLOW_ERROR;
                }
            }
            interp->return_value = value;
            interp->roots = saved;
            return FLOW_RETURN;
        }
        case LIRA_STMT_BREAK:
            return FLOW_BREAK;
        case LIRA_STMT_CONTINUE:
        case LIRA_STMT_COMPOUND:
            break; /* rejected by validation */
    }
    interp_error(interp, stmt->loc, "internal error: unknown statement");
    return FLOW_ERROR;
}

static Flow exec_stmt(LiraInterpreter *interp, const LiraStmt *stmt,
                      LiraEnv **env) {
    Flow flow;
    if (interp->c_depth >= LIRA_MAX_C_DEPTH) {
        interp_error(interp, stmt->loc, "stack overflow");
        return FLOW_ERROR;
    }
    interp->c_depth++;
    flow = exec_stmt_inner(interp, stmt, env);
    interp->c_depth--;
    return flow;
}

/* ------------------------------------------------------------------------- */
/* Public execution entry point                                              */
/* ------------------------------------------------------------------------- */

void lira_interp_set_script(LiraInterpreter *interp, const char *path) {
    size_t n;
    if (!interp || !path) {
        return;
    }
    for (n = strlen(path); n > 0; n--) {
        if (path[n - 1u] == '/' || path[n - 1u] == '\\') {
            break;
        }
    }
    free(interp->script_dir);
    interp->script_dir = (char *)malloc(n + 1u);
    if (interp->script_dir) {
        memcpy(interp->script_dir, path, n);
        interp->script_dir[n] = '\0';
    }
}

LiraProto *lira_interp_load_module(LiraInterpreter *interp, const char *source,
                                   const char *path, LiraError *error) {
    LiraToken *tokens = NULL;
    size_t count = 0;
    LiraBlock *chunk;
    LiraProto *proto;
    LiraError *outer = interp->error;
    int valid;
    lira_error_clear(error);
    if (!lira_lex_all(source, path, interp->arena, &tokens, &count, error)) {
        return NULL;
    }
    chunk = lira_parse_tokens(tokens, count, path, interp->arena, error);
    if (!chunk) {
        return NULL;
    }
    interp->error = error;
    valid = validate_block(interp, chunk, 0);
    interp->error = outer;
    error->source[0] = '\0'; /* the caller names the module itself */
    if (!valid) {
        return NULL;
    }
    proto = lira_compile_module(interp, chunk, path, error);
    if (proto) {
        proto->next = interp->protos;
        interp->protos = proto;
    }
    return proto;
}

int lira_interp_run(LiraInterpreter *interp, const LiraBlock *chunk,
                    LiraError *error) {
    LiraEnv *scope;
    Flow flow;
    if (!interp || !chunk || !error) {
        return 0;
    }
    lira_error_clear(error);
    interp->error = error;
    interp->call_depth = 0;
    interp->c_depth = 0;
    interp->return_value = lira_value_nil();
    if (!validate_block(interp, chunk, 0)) {
        interp->error = NULL;
        return 0;
    }
    if (interp->mode == LIRA_EXEC_VM) {
        LiraProto *proto = lira_compile(interp, chunk, error);
        interp->error = NULL;
        if (!proto) {
            return 0;
        }
        proto->next = interp->protos;
        interp->protos = proto;
        return lira_vm_run(interp, proto, error);
    }
    scope = lira_env_new(&interp->gc, interp->globals, 0);
    if (!scope) {
        lira_error_set(error, 0, 0, "out of memory");
        interp->error = NULL;
        return 0;
    }
    flow = exec_statements(interp, chunk->statements, &scope);
    interp->roots = NULL;
    interp->return_value = lira_value_nil();
    interp->error = NULL;
    return flow != FLOW_ERROR;
}
