#include "parser.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const LiraToken *tokens;
    size_t count;
    size_t pos;
    LiraArena *arena;
    LiraError *error;
    int failed;
    int depth;
} Parser;

#define LIRA_UNARY_PRIORITY 12
/* Limits syntactic nesting (and left-associative chains, which become nested
 * AST nodes) so that the recursive parser, validator, evaluator and AST dumper
 * cannot overflow the C stack on hostile input. */
#define LIRA_MAX_NESTING 200

/* ------------------------------------------------------------------------- */
/* Token access and diagnostics                                              */
/* ------------------------------------------------------------------------- */

static const LiraToken *peek_token(Parser *p) {
    return &p->tokens[p->pos];
}

static const LiraToken *peek_token_at(Parser *p, size_t offset) {
    size_t index = p->pos + offset;
    if (index >= p->count) {
        index = p->count - 1u;
    }
    return &p->tokens[index];
}

static const LiraToken *advance_token(Parser *p) {
    const LiraToken *token = &p->tokens[p->pos];
    if (p->pos + 1u < p->count) {
        p->pos++;
    }
    return token;
}

static int check_token(Parser *p, LiraTokenType type) {
    return peek_token(p)->type == type;
}

static int match_token(Parser *p, LiraTokenType type) {
    if (!check_token(p, type)) {
        return 0;
    }
    advance_token(p);
    return 1;
}

static LiraLoc token_loc(const LiraToken *token) {
    LiraLoc loc;
    loc.line = token->line;
    loc.column = token->column;
    return loc;
}

static void describe_token(const LiraToken *token, char *buf, size_t size) {
    if (token->type == TOK_EOF) {
        snprintf(buf, size, "end of file");
        return;
    }
    if (token->type == TOK_IDENT) {
        int n = token->length > 32u ? 32 : (int)token->length;
        snprintf(buf, size, "identifier '%.*s'", n, token->start);
        return;
    }
    if (token->type == TOK_NUMBER) {
        int n = token->length > 32u ? 32 : (int)token->length;
        snprintf(buf, size, "number '%.*s'", n, token->start);
        return;
    }
    if (token->type == TOK_STRING) {
        snprintf(buf, size, "string");
        return;
    }
    if (token->type == TOK_ERROR) {
        snprintf(buf, size, "invalid token");
        return;
    }
    snprintf(buf, size, "'%s'", lira_token_type_symbol(token->type));
}

static void error_v(Parser *p, int line, int column, const char *fmt,
                    va_list args) {
    if (p->failed) {
        return;
    }
    p->failed = 1;
    if (p->error) {
        p->error->line = line;
        p->error->column = column;
        vsnprintf(p->error->message, sizeof(p->error->message), fmt, args);
        p->error->message[sizeof(p->error->message) - 1u] = '\0';
    }
}

static void error_at(Parser *p, const LiraToken *token, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    error_v(p, token->line, token->column, fmt, args);
    va_end(args);
}

static void error_at_loc(Parser *p, LiraLoc loc, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    error_v(p, loc.line, loc.column, fmt, args);
    va_end(args);
}

static int enter_level(Parser *p) {
    if (p->failed) {
        return 0;
    }
    if (p->depth >= LIRA_MAX_NESTING) {
        error_at(p, peek_token(p), "too many nested levels (limit is %d)",
                 LIRA_MAX_NESTING);
        return 0;
    }
    p->depth++;
    return 1;
}

static const LiraToken *expect_token(Parser *p, LiraTokenType type,
                                     const char *expected) {
    if (p->failed) {
        return NULL;
    }
    if (check_token(p, type)) {
        return advance_token(p);
    }
    char got[96];
    describe_token(peek_token(p), got, sizeof(got));
    error_at(p, peek_token(p), "expected %s, got %s", expected, got);
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* AST allocation helpers                                                    */
/* ------------------------------------------------------------------------- */

static LiraExpr *new_expr(Parser *p, LiraExprKind kind, LiraLoc loc) {
    LiraExpr *expr = (LiraExpr *)lira_arena_calloc(p->arena, 1u, sizeof(LiraExpr));
    expr->kind = kind;
    expr->loc = loc;
    return expr;
}

static LiraStmt *new_stmt(Parser *p, LiraStmtKind kind, LiraLoc loc) {
    LiraStmt *stmt = (LiraStmt *)lira_arena_calloc(p->arena, 1u, sizeof(LiraStmt));
    stmt->kind = kind;
    stmt->loc = loc;
    return stmt;
}

static LiraBlock *new_block(Parser *p, LiraLoc loc) {
    LiraBlock *block = (LiraBlock *)lira_arena_calloc(p->arena, 1u, sizeof(LiraBlock));
    block->loc = loc;
    return block;
}

static const char *copy_token_text(Parser *p, const LiraToken *token) {
    return lira_arena_strndup(p->arena, token->start, token->length);
}

static const char *copy_token_string(Parser *p, const LiraToken *token) {
    return lira_arena_strndup(p->arena,
                              token->string ? token->string : "",
                              token->string_length);
}

static LiraExpr *new_number_expr(Parser *p, double value, LiraLoc loc) {
    LiraExpr *expr = new_expr(p, LIRA_EXPR_NUMBER, loc);
    expr->as.number = value;
    return expr;
}

static void append_name(Parser *p, LiraNameList **head, LiraNameList **tail,
                        const char *name) {
    LiraNameList *node =
        (LiraNameList *)lira_arena_calloc(p->arena, 1u, sizeof(LiraNameList));
    node->name = name;
    if (*tail) {
        (*tail)->next = node;
    } else {
        *head = node;
    }
    *tail = node;
}

static void append_name_token(Parser *p, LiraNameList **head,
                              LiraNameList **tail, const LiraToken *token) {
    append_name(p, head, tail, copy_token_text(p, token));
}

static void append_expr_node(Parser *p, LiraExprList **head, LiraExprList **tail,
                             LiraExpr *expr) {
    LiraExprList *node =
        (LiraExprList *)lira_arena_calloc(p->arena, 1u, sizeof(LiraExprList));
    node->expr = expr;
    if (*tail) {
        (*tail)->next = node;
    } else {
        *head = node;
    }
    *tail = node;
}

static void append_stmt_node(Parser *p, LiraStmtList **head, LiraStmtList **tail,
                             LiraStmt *stmt) {
    LiraStmtList *node =
        (LiraStmtList *)lira_arena_calloc(p->arena, 1u, sizeof(LiraStmtList));
    node->stmt = stmt;
    if (*tail) {
        (*tail)->next = node;
    } else {
        *head = node;
    }
    *tail = node;
}

/* ------------------------------------------------------------------------- */
/* Forward declarations                                                      */
/* ------------------------------------------------------------------------- */

static LiraExpr *parse_expr(Parser *p);
static LiraExpr *parse_subexpr(Parser *p, int limit);
static LiraExpr *parse_simple_expr(Parser *p);
static LiraExpr *parse_suffixed_expr(Parser *p);
static LiraExpr *parse_table(Parser *p);
static LiraExprList *parse_expr_list(Parser *p);
static LiraExprList *parse_call_args(Parser *p);
static LiraBlock *parse_block(Parser *p);
static LiraFunctionExpr *parse_function_body(Parser *p, LiraLoc loc);

/* ------------------------------------------------------------------------- */
/* Expressions                                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    LiraBinaryOp op;
    int left;
    int right;
} BinOpInfo;

static int get_binop(LiraTokenType type, BinOpInfo *info) {
    switch (type) {
        case TOK_OR:       info->op = LIRA_BINOP_OR;      info->left = 1;  info->right = 1;  return 1;
        case TOK_AND:      info->op = LIRA_BINOP_AND;     info->left = 2;  info->right = 2;  return 1;
        case TOK_EQ:       info->op = LIRA_BINOP_EQ;      info->left = 3;  info->right = 3;  return 1;
        case TOK_NE:       info->op = LIRA_BINOP_NE;      info->left = 3;  info->right = 3;  return 1;
        case TOK_LT:       info->op = LIRA_BINOP_LT;      info->left = 3;  info->right = 3;  return 1;
        case TOK_LE:       info->op = LIRA_BINOP_LE;      info->left = 3;  info->right = 3;  return 1;
        case TOK_GT:       info->op = LIRA_BINOP_GT;      info->left = 3;  info->right = 3;  return 1;
        case TOK_GE:       info->op = LIRA_BINOP_GE;      info->left = 3;  info->right = 3;  return 1;
        case TOK_CONCAT:   info->op = LIRA_BINOP_CONCAT;  info->left = 9;  info->right = 8;  return 1;
        case TOK_PLUS:     info->op = LIRA_BINOP_ADD;     info->left = 10; info->right = 10; return 1;
        case TOK_MINUS:    info->op = LIRA_BINOP_SUB;     info->left = 10; info->right = 10; return 1;
        case TOK_STAR:     info->op = LIRA_BINOP_MUL;     info->left = 11; info->right = 11; return 1;
        case TOK_SLASH:    info->op = LIRA_BINOP_DIV;     info->left = 11; info->right = 11; return 1;
        case TOK_IDIV:     info->op = LIRA_BINOP_IDIV;    info->left = 11; info->right = 11; return 1;
        case TOK_PERCENT:  info->op = LIRA_BINOP_MOD;     info->left = 11; info->right = 11; return 1;
        case TOK_CARET:    info->op = LIRA_BINOP_POW;     info->left = 14; info->right = 13; return 1;
        default:
            return 0;
    }
}

static int get_unop(LiraTokenType type, LiraUnaryOp *op) {
    switch (type) {
        case TOK_MINUS: *op = LIRA_UNOP_NEG; return 1;
        case TOK_NOT:   *op = LIRA_UNOP_NOT; return 1;
        case TOK_HASH:  *op = LIRA_UNOP_LEN; return 1;
        default: return 0;
    }
}

static LiraExprList *parse_expr_list(Parser *p) {
    LiraExprList *head = NULL;
    LiraExprList *tail = NULL;
    LiraExpr *expr = parse_expr(p);
    if (!expr) {
        return NULL;
    }
    append_expr_node(p, &head, &tail, expr);
    while (!p->failed && match_token(p, TOK_COMMA)) {
        expr = parse_expr(p);
        if (!expr) {
            return NULL;
        }
        append_expr_node(p, &head, &tail, expr);
    }
    return p->failed ? NULL : head;
}

static LiraExprList *parse_call_args(Parser *p) {
    if (p->failed) {
        return NULL;
    }
    if (match_token(p, TOK_LPAREN)) {
        LiraExprList *args = NULL;
        if (!check_token(p, TOK_RPAREN)) {
            args = parse_expr_list(p);
            if (!args) {
                return NULL;
            }
        }
        if (!expect_token(p, TOK_RPAREN, "')'")) {
            return NULL;
        }
        return args;
    }
    if (check_token(p, TOK_LBRACE)) {
        LiraExpr *table = parse_table(p);
        if (!table) {
            return NULL;
        }
        LiraExprList *node =
            (LiraExprList *)lira_arena_calloc(p->arena, 1u, sizeof(LiraExprList));
        node->expr = table;
        return node;
    }
    if (check_token(p, TOK_STRING)) {
        const LiraToken *token = advance_token(p);
        LiraExpr *string = new_expr(p, LIRA_EXPR_STRING, token_loc(token));
        string->as.string.data = copy_token_string(p, token);
        string->as.string.length = token->string_length;
        LiraExprList *node =
            (LiraExprList *)lira_arena_calloc(p->arena, 1u, sizeof(LiraExprList));
        node->expr = string;
        return node;
    }
    char got[96];
    describe_token(peek_token(p), got, sizeof(got));
    error_at(p, peek_token(p), "expected function arguments, got %s", got);
    return NULL;
}

static LiraExpr *parse_table(Parser *p) {
    const LiraToken *open = expect_token(p, TOK_LBRACE, "'{'");
    if (!open) {
        return NULL;
    }
    LiraExpr *table = new_expr(p, LIRA_EXPR_TABLE, token_loc(open));
    LiraTableField *head = NULL;
    LiraTableField *tail = NULL;

    while (!p->failed && !check_token(p, TOK_RBRACE)) {
        const LiraToken *field_tok = peek_token(p);
        LiraTableField *field =
            (LiraTableField *)lira_arena_calloc(p->arena, 1u, sizeof(LiraTableField));
        field->loc = token_loc(field_tok);

        if (match_token(p, TOK_LBRACKET)) {
            field->kind = LIRA_FIELD_INDEX;
            field->key = parse_expr(p);
            if (!field->key || !expect_token(p, TOK_RBRACKET, "']'") ||
                !expect_token(p, TOK_ASSIGN, "'='")) {
                return NULL;
            }
            field->value = parse_expr(p);
            if (!field->value) {
                return NULL;
            }
        } else if (check_token(p, TOK_IDENT) &&
                   peek_token_at(p, 1u)->type == TOK_ASSIGN) {
            const LiraToken *name = advance_token(p);
            advance_token(p); /* '=' */
            field->kind = LIRA_FIELD_NAMED;
            field->name = copy_token_text(p, name);
            field->value = parse_expr(p);
            if (!field->value) {
                return NULL;
            }
        } else {
            field->kind = LIRA_FIELD_ARRAY;
            field->value = parse_expr(p);
            if (!field->value) {
                return NULL;
            }
        }

        if (tail) {
            tail->next = field;
        } else {
            head = field;
        }
        tail = field;

        if (match_token(p, TOK_COMMA) || match_token(p, TOK_SEMI)) {
            continue;
        }
        break;
    }

    if (!expect_token(p, TOK_RBRACE, "'}'")) {
        return NULL;
    }
    table->as.table_fields = head;
    return table;
}

static LiraExpr *parse_suffixed_expr_inner(Parser *p, int *levels) {
    const LiraToken *start = peek_token(p);
    LiraExpr *expr = NULL;

    if (start->type == TOK_IDENT) {
        advance_token(p);
        expr = new_expr(p, LIRA_EXPR_NAME, token_loc(start));
        expr->as.name = copy_token_text(p, start);
    } else if (start->type == TOK_LPAREN) {
        advance_token(p);
        LiraExpr *inner = parse_expr(p);
        if (!inner || !expect_token(p, TOK_RPAREN, "')'")) {
            return NULL;
        }
        expr = new_expr(p, LIRA_EXPR_PAREN, token_loc(start));
        expr->as.paren.inner = inner;
    } else {
        char got[96];
        describe_token(start, got, sizeof(got));
        error_at(p, start, "expected identifier or '(', got %s", got);
        return NULL;
    }

    for (;;) {
        if (check_token(p, TOK_DOT) || check_token(p, TOK_LBRACKET) ||
            check_token(p, TOK_COLON) || check_token(p, TOK_LPAREN) ||
            check_token(p, TOK_LBRACE) || check_token(p, TOK_STRING)) {
            if (!enter_level(p)) {
                return NULL;
            }
            (*levels)++;
        }
        if (check_token(p, TOK_DOT)) {
            const LiraToken *dot = advance_token(p);
            const LiraToken *name = expect_token(p, TOK_IDENT, "identifier after '.'");
            if (!name) {
                return NULL;
            }
            LiraExpr *key = new_expr(p, LIRA_EXPR_STRING, token_loc(name));
            key->as.string.data = copy_token_text(p, name);
            key->as.string.length = name->length;
            LiraExpr *index = new_expr(p, LIRA_EXPR_INDEX, token_loc(dot));
            index->as.index.object = expr;
            index->as.index.key = key;
            expr = index;
        } else if (check_token(p, TOK_LBRACKET)) {
            const LiraToken *bracket = advance_token(p);
            LiraExpr *key = parse_expr(p);
            if (!key || !expect_token(p, TOK_RBRACKET, "']'")) {
                return NULL;
            }
            LiraExpr *index = new_expr(p, LIRA_EXPR_INDEX, token_loc(bracket));
            index->as.index.object = expr;
            index->as.index.key = key;
            expr = index;
        } else if (check_token(p, TOK_COLON)) {
            const LiraToken *colon = advance_token(p);
            const LiraToken *name = expect_token(p, TOK_IDENT, "method name after ':'");
            if (!name) {
                return NULL;
            }
            LiraExprList *args = parse_call_args(p);
            if (p->failed) {
                return NULL;
            }
            LiraExpr *call = new_expr(p, LIRA_EXPR_METHOD_CALL, token_loc(colon));
            call->as.method_call.object = expr;
            call->as.method_call.method = copy_token_text(p, name);
            call->as.method_call.args = args;
            expr = call;
        } else if (check_token(p, TOK_LPAREN) || check_token(p, TOK_LBRACE) ||
                   check_token(p, TOK_STRING)) {
            LiraLoc loc = token_loc(peek_token(p));
            LiraExprList *args = parse_call_args(p);
            if (p->failed) {
                return NULL;
            }
            LiraExpr *call = new_expr(p, LIRA_EXPR_CALL, loc);
            call->as.call.callee = expr;
            call->as.call.args = args;
            expr = call;
        } else {
            break;
        }
    }
    return expr;
}

static LiraExpr *parse_suffixed_expr(Parser *p) {
    int levels = 0;
    LiraExpr *expr = parse_suffixed_expr_inner(p, &levels);
    p->depth -= levels;
    return expr;
}

static LiraExpr *parse_simple_expr(Parser *p) {
    const LiraToken *token = peek_token(p);
    LiraExpr *expr = NULL;

    switch (token->type) {
        case TOK_NIL:
            advance_token(p);
            return new_expr(p, LIRA_EXPR_NIL, token_loc(token));
        case TOK_TRUE:
            advance_token(p);
            expr = new_expr(p, LIRA_EXPR_BOOL, token_loc(token));
            expr->as.boolean = 1;
            return expr;
        case TOK_FALSE:
            advance_token(p);
            expr = new_expr(p, LIRA_EXPR_BOOL, token_loc(token));
            expr->as.boolean = 0;
            return expr;
        case TOK_NUMBER:
            advance_token(p);
            return new_number_expr(p, token->number, token_loc(token));
        case TOK_STRING:
            advance_token(p);
            expr = new_expr(p, LIRA_EXPR_STRING, token_loc(token));
            expr->as.string.data = copy_token_string(p, token);
            expr->as.string.length = token->string_length;
            return expr;
        case TOK_VARARG:
            advance_token(p);
            return new_expr(p, LIRA_EXPR_VARARG, token_loc(token));
        case TOK_FUNCTION: {
            advance_token(p);
            LiraFunctionExpr *fn = parse_function_body(p, token_loc(token));
            if (!fn) {
                return NULL;
            }
            expr = new_expr(p, LIRA_EXPR_FUNCTION, token_loc(token));
            expr->as.function = fn;
            return expr;
        }
        case TOK_LBRACE:
            return parse_table(p);
        case TOK_IDENT:
        case TOK_LPAREN:
            return parse_suffixed_expr(p);
        default: {
            char got[96];
            describe_token(token, got, sizeof(got));
            error_at(p, token, "expected expression, got %s", got);
            return NULL;
        }
    }
}

static LiraExpr *parse_subexpr_inner(Parser *p, int limit, int *levels) {
    LiraExpr *expr = NULL;
    LiraUnaryOp unop;
    if (get_unop(peek_token(p)->type, &unop)) {
        const LiraToken *op = advance_token(p);
        LiraExpr *operand = parse_subexpr(p, LIRA_UNARY_PRIORITY);
        if (!operand) {
            return NULL;
        }
        expr = new_expr(p, LIRA_EXPR_UNARY, token_loc(op));
        expr->as.unary.op = unop;
        expr->as.unary.operand = operand;
    } else {
        expr = parse_simple_expr(p);
        if (!expr) {
            return NULL;
        }
    }

    while (!p->failed) {
        BinOpInfo info;
        if (!get_binop(peek_token(p)->type, &info) || info.left <= limit) {
            break;
        }
        if (!enter_level(p)) {
            return NULL;
        }
        (*levels)++;
        const LiraToken *op = advance_token(p);
        LiraExpr *right = parse_subexpr(p, info.right);
        if (!right) {
            return NULL;
        }
        LiraExpr *binary = new_expr(p, LIRA_EXPR_BINARY, token_loc(op));
        binary->as.binary.op = info.op;
        binary->as.binary.left = expr;
        binary->as.binary.right = right;
        expr = binary;
    }
    return expr;
}

static LiraExpr *parse_subexpr(Parser *p, int limit) {
    int levels = 0;
    LiraExpr *expr;
    if (!enter_level(p)) {
        return NULL;
    }
    expr = parse_subexpr_inner(p, limit, &levels);
    p->depth -= levels + 1;
    return expr;
}

static LiraExpr *parse_expr(Parser *p) {
    return parse_subexpr(p, 0);
}

static LiraFunctionExpr *parse_function_body(Parser *p, LiraLoc loc) {
    LiraFunctionExpr *fn =
        (LiraFunctionExpr *)lira_arena_calloc(p->arena, 1u, sizeof(LiraFunctionExpr));
    fn->loc = loc;
    if (!expect_token(p, TOK_LPAREN, "'('")) {
        return NULL;
    }

    LiraNameList *params = NULL;
    LiraNameList *params_tail = NULL;
    if (!check_token(p, TOK_RPAREN)) {
        if (match_token(p, TOK_VARARG)) {
            fn->is_vararg = 1;
        } else {
            const LiraToken *name = expect_token(p, TOK_IDENT, "parameter name");
            if (!name) {
                return NULL;
            }
            append_name_token(p, &params, &params_tail, name);
            while (match_token(p, TOK_COMMA)) {
                if (match_token(p, TOK_VARARG)) {
                    fn->is_vararg = 1;
                    break;
                }
                name = expect_token(p, TOK_IDENT, "parameter name");
                if (!name) {
                    return NULL;
                }
                append_name_token(p, &params, &params_tail, name);
            }
        }
    }
    if (!expect_token(p, TOK_RPAREN, "')'")) {
        return NULL;
    }
    fn->params = params;
    fn->body = parse_block(p);
    if (!fn->body) {
        return NULL;
    }
    if (!expect_token(p, TOK_END, "'end'")) {
        return NULL;
    }
    return fn;
}

/* ------------------------------------------------------------------------- */
/* Statements                                                                */
/* ------------------------------------------------------------------------- */

static int is_block_end(LiraTokenType type) {
    return type == TOK_EOF || type == TOK_END || type == TOK_ELSE ||
           type == TOK_ELSEIF || type == TOK_UNTIL;
}

static int is_assignable(const LiraExpr *expr) {
    return expr->kind == LIRA_EXPR_NAME || expr->kind == LIRA_EXPR_INDEX;
}

static LiraNameList *parse_name_list(Parser *p) {
    LiraNameList *head = NULL;
    LiraNameList *tail = NULL;
    const LiraToken *name = expect_token(p, TOK_IDENT, "identifier");
    if (!name) {
        return NULL;
    }
    append_name_token(p, &head, &tail, name);
    while (match_token(p, TOK_COMMA)) {
        name = expect_token(p, TOK_IDENT, "identifier");
        if (!name) {
            return NULL;
        }
        append_name_token(p, &head, &tail, name);
    }
    return p->failed ? NULL : head;
}

/* `class` is not reserved: it starts a class only before a name, which was
 * never valid before. */
static int is_class_statement(Parser *p) {
    const LiraToken *token = peek_token(p);
    return token->type == TOK_IDENT && token->length == 5u &&
           memcmp(token->start, "class", 5u) == 0 &&
           peek_token_at(p, 1u)->type == TOK_IDENT;
}

static LiraStmt *parse_class_statement(Parser *p, int is_local);

static LiraStmt *parse_local_statement(Parser *p) {
    const LiraToken *local_tok = advance_token(p);
    if (is_class_statement(p)) {
        return parse_class_statement(p, 1);
    }
    if (match_token(p, TOK_FUNCTION)) {
        const LiraToken *name = expect_token(p, TOK_IDENT, "function name");
        if (!name) {
            return NULL;
        }
        LiraFunctionExpr *fn = parse_function_body(p, token_loc(local_tok));
        if (!fn) {
            return NULL;
        }
        LiraStmt *stmt = new_stmt(p, LIRA_STMT_LOCAL_FUNCTION, token_loc(local_tok));
        stmt->as.local_function.name = copy_token_text(p, name);
        stmt->as.local_function.function = fn;
        return stmt;
    }

    LiraNameList *names = parse_name_list(p);
    if (!names) {
        return NULL;
    }
    LiraExprList *values = NULL;
    if (match_token(p, TOK_ASSIGN)) {
        values = parse_expr_list(p);
        if (!values) {
            return NULL;
        }
    }
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_LOCAL, token_loc(local_tok));
    stmt->as.local.names = names;
    stmt->as.local.values = values;
    return stmt;
}

static void prepend_param(Parser *p, LiraFunctionExpr *fn, const char *name) {
    LiraNameList *node =
        (LiraNameList *)lira_arena_calloc(p->arena, 1u, sizeof(LiraNameList));
    node->name = lira_arena_strdup(p->arena, name);
    node->next = fn->params;
    fn->params = node;
}

static LiraStmt *parse_function_statement(Parser *p) {
    const LiraToken *fn_tok = advance_token(p);
    const LiraToken *first = expect_token(p, TOK_IDENT, "function name");
    if (!first) {
        return NULL;
    }
    LiraNameList *path = NULL;
    LiraNameList *path_tail = NULL;
    append_name_token(p, &path, &path_tail, first);
    while (match_token(p, TOK_DOT)) {
        const LiraToken *part = expect_token(p, TOK_IDENT, "name after '.'");
        if (!part) {
            return NULL;
        }
        append_name_token(p, &path, &path_tail, part);
    }
    int is_method = 0;
    if (match_token(p, TOK_COLON)) {
        const LiraToken *part = expect_token(p, TOK_IDENT, "method name after ':'");
        if (!part) {
            return NULL;
        }
        append_name_token(p, &path, &path_tail, part);
        is_method = 1;
    }
    LiraFunctionExpr *fn = parse_function_body(p, token_loc(fn_tok));
    if (!fn) {
        return NULL;
    }
    if (is_method) {
        prepend_param(p, fn, "self");
    }
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_FUNCTION, token_loc(fn_tok));
    stmt->as.function_stmt.path = path;
    stmt->as.function_stmt.is_method = is_method;
    stmt->as.function_stmt.function = fn;
    return stmt;
}

static LiraExpr *parse_class_parent(Parser *p) {
    const LiraToken *name = expect_token(p, TOK_IDENT, "parent class name");
    LiraExpr *expr;
    int levels = 0;
    if (!name) {
        return NULL;
    }
    expr = new_expr(p, LIRA_EXPR_NAME, token_loc(name));
    expr->as.name = copy_token_text(p, name);
    while (check_token(p, TOK_DOT)) {
        const LiraToken *dot = advance_token(p);
        LiraExpr *key;
        LiraExpr *index;
        name = expect_token(p, TOK_IDENT, "name after '.'");
        if (!name || !enter_level(p)) {
            return NULL;
        }
        levels++;
        key = new_expr(p, LIRA_EXPR_STRING, token_loc(name));
        key->as.string.data = copy_token_text(p, name);
        key->as.string.length = name->length;
        index = new_expr(p, LIRA_EXPR_INDEX, token_loc(dot));
        index->as.index.object = expr;
        index->as.index.key = key;
        expr = index;
    }
    p->depth -= levels;
    return expr;
}

/* One method or field default; NULL after reporting an error. */
static LiraClassMember *parse_class_member(Parser *p) {
    LiraClassMember *member = (LiraClassMember *)lira_arena_calloc(
        p->arena, 1u, sizeof(LiraClassMember));
    const LiraToken *start = peek_token(p);
    const LiraToken *name;
    member->loc = token_loc(start);
    if (match_token(p, TOK_FUNCTION)) {
        const LiraNameList *param;
        name = expect_token(p, TOK_IDENT, "method name");
        if (!name) {
            return NULL;
        }
        member->name = copy_token_text(p, name);
        if (strcmp(member->name, "__index") == 0) {
            error_at(p, name, "a class manages '__index' itself");
            return NULL;
        }
        member->method = parse_function_body(p, token_loc(start));
        if (!member->method) {
            return NULL;
        }
        for (param = member->method->params; param; param = param->next) {
            if (strcmp(param->name, "self") == 0) {
                error_at(p, name, "methods receive 'self' automatically");
                return NULL;
            }
        }
        prepend_param(p, member->method, "self");
        return member;
    }
    if (check_token(p, TOK_IDENT) &&
        peek_token_at(p, 1u)->type == TOK_ASSIGN) {
        name = advance_token(p);
        advance_token(p); /* '=' */
        member->name = copy_token_text(p, name);
        if (strncmp(member->name, "__", 2u) == 0) {
            error_at(p, name, "declare metamethods with 'function'");
            return NULL;
        }
        member->value = parse_expr(p);
        return member->value ? member : NULL;
    }
    {
        char got[96];
        describe_token(start, got, sizeof(got));
        error_at(p, start,
                 "expected 'function', a field or 'end' in class body, got %s",
                 got);
    }
    return NULL;
}

static LiraStmt *parse_class_statement(Parser *p, int is_local) {
    const LiraToken *class_tok = advance_token(p);
    const LiraToken *name = advance_token(p);
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_CLASS, token_loc(class_tok));
    LiraClassMember *tail = NULL;
    stmt->as.class_stmt.name = copy_token_text(p, name);
    stmt->as.class_stmt.is_local = is_local;
    if (match_token(p, TOK_COLON)) {
        stmt->as.class_stmt.parent = parse_class_parent(p);
        if (!stmt->as.class_stmt.parent) {
            return NULL;
        }
    }
    while (!p->failed && !match_token(p, TOK_END)) {
        const LiraClassMember *other;
        const LiraToken *start = peek_token(p);
        LiraClassMember *member;
        if (match_token(p, TOK_SEMI)) {
            continue;
        }
        member = parse_class_member(p);
        if (!member) {
            return NULL;
        }
        for (other = stmt->as.class_stmt.members; other; other = other->next) {
            if (strcmp(other->name, member->name) == 0) {
                error_at(p, start, "'%s' is declared twice in class '%s'",
                         member->name, stmt->as.class_stmt.name);
                return NULL;
            }
        }
        if (tail) {
            tail->next = member;
        } else {
            stmt->as.class_stmt.members = member;
        }
        tail = member;
    }
    return p->failed ? NULL : stmt;
}

static LiraStmt *parse_if_statement(Parser *p) {
    const LiraToken *if_tok = advance_token(p);
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_IF, token_loc(if_tok));
    LiraIfBranch *head = NULL;
    LiraIfBranch *tail = NULL;

    for (;;) {
        const LiraToken *branch_tok = peek_token(p);
        LiraExpr *condition = parse_expr(p);
        if (!condition || !expect_token(p, TOK_THEN, "'then'")) {
            return NULL;
        }
        LiraBlock *body = parse_block(p);
        if (!body) {
            return NULL;
        }
        LiraIfBranch *branch =
            (LiraIfBranch *)lira_arena_calloc(p->arena, 1u, sizeof(LiraIfBranch));
        branch->condition = condition;
        branch->body = body;
        branch->loc = token_loc(branch_tok);
        if (tail) {
            tail->next = branch;
        } else {
            head = branch;
        }
        tail = branch;
        if (!match_token(p, TOK_ELSEIF)) {
            break;
        }
    }

    LiraBlock *else_block = NULL;
    if (match_token(p, TOK_ELSE)) {
        else_block = parse_block(p);
        if (!else_block) {
            return NULL;
        }
    }
    if (!expect_token(p, TOK_END, "'end'")) {
        return NULL;
    }
    stmt->as.if_stmt.branches = head;
    stmt->as.if_stmt.else_block = else_block;
    return stmt;
}

static LiraStmt *parse_while_statement(Parser *p) {
    const LiraToken *while_tok = advance_token(p);
    LiraExpr *condition = parse_expr(p);
    if (!condition || !expect_token(p, TOK_DO, "'do'")) {
        return NULL;
    }
    LiraBlock *body = parse_block(p);
    if (!body || !expect_token(p, TOK_END, "'end'")) {
        return NULL;
    }
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_WHILE, token_loc(while_tok));
    stmt->as.while_stmt.condition = condition;
    stmt->as.while_stmt.body = body;
    return stmt;
}

static LiraStmt *parse_repeat_statement(Parser *p) {
    const LiraToken *repeat_tok = advance_token(p);
    LiraBlock *body = parse_block(p);
    if (!body || !expect_token(p, TOK_UNTIL, "'until'")) {
        return NULL;
    }
    LiraExpr *condition = parse_expr(p);
    if (!condition) {
        return NULL;
    }
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_REPEAT, token_loc(repeat_tok));
    stmt->as.repeat_stmt.body = body;
    stmt->as.repeat_stmt.condition = condition;
    return stmt;
}

static LiraStmt *parse_do_statement(Parser *p) {
    const LiraToken *do_tok = advance_token(p);
    LiraBlock *body = parse_block(p);
    if (!body || !expect_token(p, TOK_END, "'end'")) {
        return NULL;
    }
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_DO, token_loc(do_tok));
    stmt->as.do_block.body = body;
    return stmt;
}

static LiraStmt *parse_for_statement(Parser *p) {
    const LiraToken *for_tok = advance_token(p);
    const LiraToken *first = expect_token(p, TOK_IDENT, "loop variable name");
    if (!first) {
        return NULL;
    }

    if (match_token(p, TOK_ASSIGN)) {
        LiraExpr *start = parse_expr(p);
        if (!start || !expect_token(p, TOK_COMMA, "','")) {
            return NULL;
        }
        LiraExpr *limit = parse_expr(p);
        if (!limit) {
            return NULL;
        }
        LiraExpr *step = NULL;
        if (match_token(p, TOK_COMMA)) {
            step = parse_expr(p);
            if (!step) {
                return NULL;
            }
        } else {
            step = new_number_expr(p, 1.0, token_loc(for_tok));
        }
        if (!expect_token(p, TOK_DO, "'do'")) {
            return NULL;
        }
        LiraBlock *body = parse_block(p);
        if (!body || !expect_token(p, TOK_END, "'end'")) {
            return NULL;
        }
        LiraStmt *stmt = new_stmt(p, LIRA_STMT_NUM_FOR, token_loc(for_tok));
        stmt->as.num_for.name = copy_token_text(p, first);
        stmt->as.num_for.start = start;
        stmt->as.num_for.limit = limit;
        stmt->as.num_for.step = step;
        stmt->as.num_for.body = body;
        return stmt;
    }

    LiraNameList *names = NULL;
    LiraNameList *names_tail = NULL;
    append_name_token(p, &names, &names_tail, first);
    while (match_token(p, TOK_COMMA)) {
        const LiraToken *name = expect_token(p, TOK_IDENT, "loop variable name");
        if (!name) {
            return NULL;
        }
        append_name_token(p, &names, &names_tail, name);
    }
    if (!expect_token(p, TOK_IN, "'in'")) {
        return NULL;
    }
    LiraExprList *iterators = parse_expr_list(p);
    if (!iterators || !expect_token(p, TOK_DO, "'do'")) {
        return NULL;
    }
    LiraBlock *body = parse_block(p);
    if (!body || !expect_token(p, TOK_END, "'end'")) {
        return NULL;
    }
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_GEN_FOR, token_loc(for_tok));
    stmt->as.gen_for.names = names;
    stmt->as.gen_for.iterators = iterators;
    stmt->as.gen_for.body = body;
    return stmt;
}

static LiraStmt *parse_return_statement(Parser *p) {
    const LiraToken *ret_tok = advance_token(p);
    LiraExprList *values = NULL;
    LiraTokenType next = peek_token(p)->type;
    if (!is_block_end(next) && next != TOK_SEMI) {
        values = parse_expr_list(p);
        if (!values) {
            return NULL;
        }
    }
    match_token(p, TOK_SEMI); /* optional trailing ';' */
    LiraStmt *stmt = new_stmt(p, LIRA_STMT_RETURN, token_loc(ret_tok));
    stmt->as.return_stmt.values = values;
    return stmt;
}

static LiraStmt *parse_break_statement(Parser *p) {
    const LiraToken *tok = advance_token(p);
    return new_stmt(p, LIRA_STMT_BREAK, token_loc(tok));
}

static int compound_op(LiraTokenType type, LiraBinaryOp *op) {
    switch (type) {
        case TOK_PLUS_ASSIGN: *op = LIRA_BINOP_ADD; return 1;
        case TOK_MINUS_ASSIGN: *op = LIRA_BINOP_SUB; return 1;
        case TOK_STAR_ASSIGN: *op = LIRA_BINOP_MUL; return 1;
        case TOK_SLASH_ASSIGN: *op = LIRA_BINOP_DIV; return 1;
        case TOK_IDIV_ASSIGN: *op = LIRA_BINOP_IDIV; return 1;
        case TOK_PERCENT_ASSIGN: *op = LIRA_BINOP_MOD; return 1;
        case TOK_CARET_ASSIGN: *op = LIRA_BINOP_POW; return 1;
        case TOK_CONCAT_ASSIGN: *op = LIRA_BINOP_CONCAT; return 1;
        default: return 0;
    }
}

/* `continue` is not reserved, so old code using it as a name still parses. */
static int is_continue_statement(Parser *p) {
    const LiraToken *token = peek_token(p);
    LiraTokenType next;
    LiraBinaryOp op;
    if (token->type != TOK_IDENT || token->length != 8u ||
        memcmp(token->start, "continue", 8u) != 0) {
        return 0;
    }
    next = peek_token_at(p, 1u)->type;
    return next != TOK_LPAREN && next != TOK_DOT && next != TOK_LBRACKET &&
           next != TOK_COLON && next != TOK_LBRACE && next != TOK_STRING &&
           next != TOK_ASSIGN && next != TOK_COMMA && !compound_op(next, &op);
}

static LiraStmt *parse_expr_statement(Parser *p) {
    const LiraToken *start = peek_token(p);
    LiraExpr *expr = parse_suffixed_expr(p);
    if (!expr) {
        return NULL;
    }

    LiraBinaryOp op;
    if (compound_op(peek_token(p)->type, &op)) {
        const LiraToken *op_token;
        LiraExpr *value;
        if (!is_assignable(expr)) {
            error_at_loc(p, expr->loc, "invalid assignment target");
            return NULL;
        }
        op_token = advance_token(p);
        value = parse_expr(p);
        if (!value) {
            return NULL;
        }
        LiraStmt *stmt = new_stmt(p, LIRA_STMT_COMPOUND, token_loc(op_token));
        stmt->as.compound.target = expr;
        stmt->as.compound.value = value;
        stmt->as.compound.op = op;
        return stmt;
    }

    if (check_token(p, TOK_COMMA) || check_token(p, TOK_ASSIGN)) {
        LiraExprList *targets = NULL;
        LiraExprList *tail = NULL;
        if (!is_assignable(expr)) {
            error_at_loc(p, expr->loc, "invalid assignment target");
            return NULL;
        }
        append_expr_node(p, &targets, &tail, expr);
        while (match_token(p, TOK_COMMA)) {
            LiraExpr *target = parse_suffixed_expr(p);
            if (!target) {
                return NULL;
            }
            if (!is_assignable(target)) {
                error_at_loc(p, target->loc, "invalid assignment target");
                return NULL;
            }
            append_expr_node(p, &targets, &tail, target);
        }
        if (!expect_token(p, TOK_ASSIGN, "'='")) {
            return NULL;
        }
        LiraExprList *values = parse_expr_list(p);
        if (!values) {
            return NULL;
        }
        LiraStmt *stmt = new_stmt(p, LIRA_STMT_ASSIGN, token_loc(start));
        stmt->as.assign.targets = targets;
        stmt->as.assign.values = values;
        return stmt;
    }

    if (expr->kind == LIRA_EXPR_CALL || expr->kind == LIRA_EXPR_METHOD_CALL) {
        LiraStmt *stmt = new_stmt(p, LIRA_STMT_CALL, token_loc(start));
        stmt->as.call.call = expr;
        return stmt;
    }

    char got[96];
    describe_token(peek_token(p), got, sizeof(got));
    error_at(p, peek_token(p), "expected '=' or a function call, got %s", got);
    return NULL;
}

static LiraStmt *parse_statement(Parser *p) {
    switch (peek_token(p)->type) {
        case TOK_LOCAL: return parse_local_statement(p);
        case TOK_FUNCTION: return parse_function_statement(p);
        case TOK_IF: return parse_if_statement(p);
        case TOK_WHILE: return parse_while_statement(p);
        case TOK_REPEAT: return parse_repeat_statement(p);
        case TOK_FOR: return parse_for_statement(p);
        case TOK_DO: return parse_do_statement(p);
        case TOK_RETURN: return parse_return_statement(p);
        case TOK_BREAK: return parse_break_statement(p);
        default:
            if (is_continue_statement(p)) {
                const LiraToken *tok = advance_token(p);
                return new_stmt(p, LIRA_STMT_CONTINUE, token_loc(tok));
            }
            if (is_class_statement(p)) {
                return parse_class_statement(p, 0);
            }
            return parse_expr_statement(p);
    }
}

static LiraBlock *parse_block_inner(Parser *p) {
    LiraBlock *block = new_block(p, token_loc(peek_token(p)));
    LiraStmtList *head = NULL;
    LiraStmtList *tail = NULL;

    while (!p->failed && !is_block_end(peek_token(p)->type)) {
        if (match_token(p, TOK_SEMI)) {
            continue;
        }
        int is_return = check_token(p, TOK_RETURN);
        LiraStmt *stmt = parse_statement(p);
        if (!stmt) {
            break;
        }
        append_stmt_node(p, &head, &tail, stmt);
        if (is_return) {
            if (!is_block_end(peek_token(p)->type)) {
                char got[96];
                describe_token(peek_token(p), got, sizeof(got));
                error_at(p, peek_token(p),
                         "return must be the last statement in a block, got %s",
                         got);
            }
            break;
        }
    }

    if (p->failed) {
        return NULL;
    }
    block->statements = head;
    return block;
}

static LiraBlock *parse_block(Parser *p) {
    LiraBlock *block;
    if (!enter_level(p)) {
        return NULL;
    }
    block = parse_block_inner(p);
    p->depth--;
    return block;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

LiraBlock *lira_parse_tokens(const LiraToken *tokens, size_t count,
                             const char *filename, LiraArena *arena,
                             LiraError *error) {
    (void)filename;
    if (error) {
        lira_error_clear(error);
    }
    if (!tokens || count == 0) {
        if (error) {
            lira_error_set(error, 0, 0, "empty token stream");
        }
        return NULL;
    }
    if (tokens[count - 1u].type != TOK_EOF) {
        if (error) {
            lira_error_set(error, 0, 0, "token stream does not end with end of file");
        }
        return NULL;
    }

    Parser parser;
    memset(&parser, 0, sizeof(parser));
    parser.tokens = tokens;
    parser.count = count;
    parser.pos = 0;
    parser.arena = arena;
    parser.error = error;

    LiraBlock *chunk = parse_block(&parser);
    if (!chunk) {
        return NULL;
    }
    if (!check_token(&parser, TOK_EOF)) {
        char got[96];
        describe_token(peek_token(&parser), got, sizeof(got));
        error_at(&parser, peek_token(&parser), "expected end of file, got %s", got);
        return NULL;
    }
    return chunk;
}

LiraBlock *lira_parse(const char *source, const char *filename, LiraArena *arena,
                      LiraError *error) {
    LiraToken *tokens = NULL;
    size_t count = 0;
    LiraError lex_error;
    lira_error_clear(&lex_error);
    if (!lira_lex_all(source, filename, arena, &tokens, &count, &lex_error)) {
        if (error) {
            *error = lex_error;
        }
        return NULL;
    }
    return lira_parse_tokens(tokens, count, filename, arena, error);
}
