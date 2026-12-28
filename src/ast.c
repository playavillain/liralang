#include "ast.h"

#include <string.h>

const char *lira_expr_kind_name(LiraExprKind kind) {
    switch (kind) {
        case LIRA_EXPR_NIL: return "nil";
        case LIRA_EXPR_BOOL: return "bool";
        case LIRA_EXPR_NUMBER: return "number";
        case LIRA_EXPR_STRING: return "string";
        case LIRA_EXPR_NAME: return "name";
        case LIRA_EXPR_VARARG: return "vararg";
        case LIRA_EXPR_PAREN: return "paren";
        case LIRA_EXPR_UNARY: return "unary";
        case LIRA_EXPR_BINARY: return "binary";
        case LIRA_EXPR_CALL: return "call";
        case LIRA_EXPR_METHOD_CALL: return "method-call";
        case LIRA_EXPR_INDEX: return "index";
        case LIRA_EXPR_TABLE: return "table";
        case LIRA_EXPR_FUNCTION: return "function";
    }
    return "?";
}

const char *lira_stmt_kind_name(LiraStmtKind kind) {
    switch (kind) {
        case LIRA_STMT_LOCAL: return "local";
        case LIRA_STMT_LOCAL_FUNCTION: return "local-function";
        case LIRA_STMT_ASSIGN: return "assign";
        case LIRA_STMT_CALL: return "call";
        case LIRA_STMT_DO: return "do";
        case LIRA_STMT_IF: return "if";
        case LIRA_STMT_WHILE: return "while";
        case LIRA_STMT_REPEAT: return "repeat";
        case LIRA_STMT_NUM_FOR: return "for";
        case LIRA_STMT_GEN_FOR: return "for-in";
        case LIRA_STMT_FUNCTION: return "function";
        case LIRA_STMT_RETURN: return "return";
        case LIRA_STMT_BREAK: return "break";
        case LIRA_STMT_CONTINUE: return "continue";
        case LIRA_STMT_COMPOUND: return "compound";
        case LIRA_STMT_CLASS: return "class";
    }
    return "?";
}

const char *lira_unary_op_symbol(LiraUnaryOp op) {
    switch (op) {
        case LIRA_UNOP_NEG: return "-";
        case LIRA_UNOP_NOT: return "not";
        case LIRA_UNOP_LEN: return "#";
    }
    return "?";
}

const char *lira_binary_op_symbol(LiraBinaryOp op) {
    switch (op) {
        case LIRA_BINOP_OR: return "or";
        case LIRA_BINOP_AND: return "and";
        case LIRA_BINOP_EQ: return "==";
        case LIRA_BINOP_NE: return "~=";
        case LIRA_BINOP_LT: return "<";
        case LIRA_BINOP_LE: return "<=";
        case LIRA_BINOP_GT: return ">";
        case LIRA_BINOP_GE: return ">=";
        case LIRA_BINOP_CONCAT: return "..";
        case LIRA_BINOP_ADD: return "+";
        case LIRA_BINOP_SUB: return "-";
        case LIRA_BINOP_MUL: return "*";
        case LIRA_BINOP_DIV: return "/";
        case LIRA_BINOP_IDIV: return "//";
        case LIRA_BINOP_MOD: return "%";
        case LIRA_BINOP_POW: return "^";
    }
    return "?";
}

/* ------------------------------------------------------------------------- */
/* Inline S-expression dump for expressions                                  */
/* ------------------------------------------------------------------------- */

static void dump_string(FILE *out, const char *data, size_t length) {
    fputc('"', out);
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)data[i];
        switch (c) {
            case '\\': fputs("\\\\", out); break;
            case '"': fputs("\\\"", out); break;
            case '\n': fputs("\\n", out); break;
            case '\r': fputs("\\r", out); break;
            case '\t': fputs("\\t", out); break;
            default:
                if (c < 0x20u || c == 0x7Fu) {
                    fprintf(out, "\\x%02x", (unsigned)c);
                } else {
                    fputc((int)c, out);
                }
                break;
        }
    }
    fputc('"', out);
}

static void dump_string_expr(FILE *out, const char *data, size_t length) {
    fputs("(string ", out);
    dump_string(out, data, length);
    fputc(')', out);
}

static void dump_name_list(FILE *out, const char *label,
                           const LiraNameList *list) {
    fprintf(out, "(%s", label);
    for (const LiraNameList *it = list; it; it = it->next) {
        fprintf(out, " %s", it->name);
    }
    fputc(')', out);
}

static void dump_expr_list(FILE *out, const char *label,
                           const LiraExprList *list);

static void dump_expr(FILE *out, const LiraExpr *expr);
static void dump_inline_block(FILE *out, const LiraBlock *block);

static void dump_function_name(FILE *out, const LiraNameList *path,
                               int is_method) {
    const LiraNameList *it = path;
    int first = 1;
    while (it) {
        if (!first) {
            fputc((is_method && it->next == NULL) ? ':' : '.', out);
        }
        fputs(it->name, out);
        first = 0;
        it = it->next;
    }
}

static const char *vararg_word(int is_vararg) {
    return is_vararg ? "yes" : "no";
}

static void dump_expr(FILE *out, const LiraExpr *expr) {
    if (!expr) {
        fputs("(null)", out);
        return;
    }
    switch (expr->kind) {
        case LIRA_EXPR_NIL:
            fputs("(nil)", out);
            break;
        case LIRA_EXPR_BOOL:
            fprintf(out, "(boolean %s)", expr->as.boolean ? "true" : "false");
            break;
        case LIRA_EXPR_NUMBER:
            fprintf(out, "(number %.14g)", expr->as.number);
            break;
        case LIRA_EXPR_STRING:
            dump_string_expr(out, expr->as.string.data, expr->as.string.length);
            break;
        case LIRA_EXPR_NAME:
            fprintf(out, "(name %s)", expr->as.name);
            break;
        case LIRA_EXPR_VARARG:
            fputs("(vararg)", out);
            break;
        case LIRA_EXPR_PAREN:
            fputs("(paren ", out);
            dump_expr(out, expr->as.paren.inner);
            fputc(')', out);
            break;
        case LIRA_EXPR_UNARY:
            fprintf(out, "(unary %s ", lira_unary_op_symbol(expr->as.unary.op));
            dump_expr(out, expr->as.unary.operand);
            fputc(')', out);
            break;
        case LIRA_EXPR_BINARY:
            fprintf(out, "(binary %s ", lira_binary_op_symbol(expr->as.binary.op));
            dump_expr(out, expr->as.binary.left);
            fputc(' ', out);
            dump_expr(out, expr->as.binary.right);
            fputc(')', out);
            break;
        case LIRA_EXPR_CALL:
            fputs("(call ", out);
            dump_expr(out, expr->as.call.callee);
            fputc(' ', out);
            dump_expr_list(out, "args", expr->as.call.args);
            fputc(')', out);
            break;
        case LIRA_EXPR_METHOD_CALL:
            fputs("(method-call ", out);
            dump_expr(out, expr->as.method_call.object);
            fprintf(out, " :%s ", expr->as.method_call.method);
            dump_expr_list(out, "args", expr->as.method_call.args);
            fputc(')', out);
            break;
        case LIRA_EXPR_INDEX:
            fputs("(index ", out);
            dump_expr(out, expr->as.index.object);
            fputc(' ', out);
            dump_expr(out, expr->as.index.key);
            fputc(')', out);
            break;
        case LIRA_EXPR_TABLE:
            fputs("(table", out);
            for (const LiraTableField *f = expr->as.table_fields; f; f = f->next) {
                switch (f->kind) {
                    case LIRA_FIELD_ARRAY:
                        fputs(" (array ", out);
                        dump_expr(out, f->value);
                        fputc(')', out);
                        break;
                    case LIRA_FIELD_NAMED:
                        fprintf(out, " (named %s ", f->name);
                        dump_expr(out, f->value);
                        fputc(')', out);
                        break;
                    case LIRA_FIELD_INDEX:
                        fputs(" (indexed ", out);
                        dump_expr(out, f->key);
                        fputc(' ', out);
                        dump_expr(out, f->value);
                        fputc(')', out);
                        break;
                }
            }
            fputc(')', out);
            break;
        case LIRA_EXPR_FUNCTION:
            fputs("(function ", out);
            dump_name_list(out, "params", expr->as.function->params);
            fprintf(out, " (vararg %s) ", vararg_word(expr->as.function->is_vararg));
            dump_inline_block(out, expr->as.function->body);
            fputc(')', out);
            break;
    }
}

static void dump_expr_list(FILE *out, const char *label,
                           const LiraExprList *list) {
    fprintf(out, "(%s", label);
    for (const LiraExprList *it = list; it; it = it->next) {
        fputc(' ', out);
        dump_expr(out, it->expr);
    }
    fputc(')', out);
}

static void dump_stmt_inline(FILE *out, const LiraStmt *stmt) {
    if (!stmt) {
        fputs("(null)", out);
        return;
    }
    switch (stmt->kind) {
        case LIRA_STMT_LOCAL:
            fputs("(local ", out);
            dump_name_list(out, "names", stmt->as.local.names);
            fputc(' ', out);
            dump_expr_list(out, "values", stmt->as.local.values);
            fputc(')', out);
            break;
        case LIRA_STMT_LOCAL_FUNCTION:
            fprintf(out, "(local-function %s ", stmt->as.local_function.name);
            dump_name_list(out, "params", stmt->as.local_function.function->params);
            fprintf(out, " (vararg %s) ",
                    vararg_word(stmt->as.local_function.function->is_vararg));
            dump_inline_block(out, stmt->as.local_function.function->body);
            fputc(')', out);
            break;
        case LIRA_STMT_ASSIGN:
            fputs("(assign ", out);
            dump_expr_list(out, "targets", stmt->as.assign.targets);
            fputc(' ', out);
            dump_expr_list(out, "values", stmt->as.assign.values);
            fputc(')', out);
            break;
        case LIRA_STMT_CALL:
            dump_expr(out, stmt->as.call.call);
            break;
        case LIRA_STMT_DO:
            fputs("(do ", out);
            dump_inline_block(out, stmt->as.do_block.body);
            fputc(')', out);
            break;
        case LIRA_STMT_IF: {
            const LiraIfBranch *b = stmt->as.if_stmt.branches;
            fputs("(if ", out);
            dump_expr(out, b->condition);
            fputs(" (then ", out);
            dump_inline_block(out, b->body);
            fputc(')', out);
            for (b = b->next; b; b = b->next) {
                fputs(" (elseif ", out);
                dump_expr(out, b->condition);
                fputs(" (then ", out);
                dump_inline_block(out, b->body);
                fputs("))", out);
            }
            if (stmt->as.if_stmt.else_block) {
                fputs(" (else ", out);
                dump_inline_block(out, stmt->as.if_stmt.else_block);
                fputc(')', out);
            }
            fputc(')', out);
            break;
        }
        case LIRA_STMT_WHILE:
            fputs("(while ", out);
            dump_expr(out, stmt->as.while_stmt.condition);
            fputc(' ', out);
            dump_inline_block(out, stmt->as.while_stmt.body);
            fputc(')', out);
            break;
        case LIRA_STMT_REPEAT:
            fputs("(repeat ", out);
            dump_inline_block(out, stmt->as.repeat_stmt.body);
            fputs(" (until ", out);
            dump_expr(out, stmt->as.repeat_stmt.condition);
            fputs("))", out);
            break;
        case LIRA_STMT_NUM_FOR:
            fprintf(out, "(for %s (start ", stmt->as.num_for.name);
            dump_expr(out, stmt->as.num_for.start);
            fputs(") (limit ", out);
            dump_expr(out, stmt->as.num_for.limit);
            fputs(") (step ", out);
            dump_expr(out, stmt->as.num_for.step);
            fputs(") ", out);
            dump_inline_block(out, stmt->as.num_for.body);
            fputc(')', out);
            break;
        case LIRA_STMT_GEN_FOR:
            fputs("(for-in ", out);
            dump_name_list(out, "names", stmt->as.gen_for.names);
            fputc(' ', out);
            dump_expr_list(out, "iter", stmt->as.gen_for.iterators);
            fputc(' ', out);
            dump_inline_block(out, stmt->as.gen_for.body);
            fputc(')', out);
            break;
        case LIRA_STMT_FUNCTION:
            fputs("(function ", out);
            dump_function_name(out, stmt->as.function_stmt.path,
                               stmt->as.function_stmt.is_method);
            fputc(' ', out);
            dump_name_list(out, "params", stmt->as.function_stmt.function->params);
            fprintf(out, " (vararg %s) ",
                    vararg_word(stmt->as.function_stmt.function->is_vararg));
            dump_inline_block(out, stmt->as.function_stmt.function->body);
            fputc(')', out);
            break;
        case LIRA_STMT_RETURN:
            fputs("(return ", out);
            dump_expr_list(out, "values", stmt->as.return_stmt.values);
            fputc(')', out);
            break;
        case LIRA_STMT_BREAK:
            fputs("(break)", out);
            break;
        case LIRA_STMT_CONTINUE:
            fputs("(continue)", out);
            break;
        case LIRA_STMT_COMPOUND:
            fprintf(out, "(compound %s ",
                    lira_binary_op_symbol(stmt->as.compound.op));
            dump_expr(out, stmt->as.compound.target);
            fputc(' ', out);
            dump_expr(out, stmt->as.compound.value);
            fputc(')', out);
            break;
        case LIRA_STMT_CLASS: {
            const LiraClassMember *m;
            fprintf(out, "(%s %s", stmt->as.class_stmt.is_local
                                       ? "local-class" : "class",
                    stmt->as.class_stmt.name);
            if (stmt->as.class_stmt.parent) {
                fputs(" (parent ", out);
                dump_expr(out, stmt->as.class_stmt.parent);
                fputc(')', out);
            }
            for (m = stmt->as.class_stmt.members; m; m = m->next) {
                if (m->method) {
                    fprintf(out, " (method %s ", m->name);
                    dump_name_list(out, "params", m->method->params);
                    fprintf(out, " (vararg %s) ",
                            vararg_word(m->method->is_vararg));
                    dump_inline_block(out, m->method->body);
                } else {
                    fprintf(out, " (field %s ", m->name);
                    dump_expr(out, m->value);
                }
                fputc(')', out);
            }
            fputc(')', out);
            break;
        }
    }
}

static void dump_inline_block(FILE *out, const LiraBlock *block) {
    fputs("(block", out);
    if (block) {
        for (const LiraStmtList *it = block->statements; it; it = it->next) {
            fputc(' ', out);
            dump_stmt_inline(out, it->stmt);
        }
    }
    fputc(')', out);
}

/* ------------------------------------------------------------------------- */
/* Multi-line S-expression dump for statements                               */
/* ------------------------------------------------------------------------- */

static void print_indent(FILE *out, int indent) {
    for (int i = 0; i < indent; i++) {
        fputc(' ', out);
    }
}

static void dump_stmt(FILE *out, const LiraStmt *stmt, int indent);

/* "(" and a label such as "(then" have already been written. Prints the
 * statements at close_indent + 2, then closes the parenthesis at close_indent. */
static void dump_block_after_open(FILE *out, const LiraBlock *body,
                                  int close_indent) {
    if (body) {
        for (const LiraStmtList *it = body->statements; it; it = it->next) {
            fputc('\n', out);
            dump_stmt(out, it->stmt, close_indent + 2);
        }
    }
    if (body && body->statements) {
        fputc('\n', out);
        print_indent(out, close_indent);
    }
    fputc(')', out);
}

static void dump_stmt(FILE *out, const LiraStmt *stmt, int indent) {
    if (!stmt) {
        return;
    }
    switch (stmt->kind) {
        case LIRA_STMT_LOCAL:
        case LIRA_STMT_ASSIGN:
        case LIRA_STMT_CALL:
        case LIRA_STMT_RETURN:
        case LIRA_STMT_BREAK:
        case LIRA_STMT_CONTINUE:
        case LIRA_STMT_COMPOUND:
        case LIRA_STMT_CLASS:
            print_indent(out, indent);
            dump_stmt_inline(out, stmt);
            break;

        case LIRA_STMT_LOCAL_FUNCTION: {
            const LiraFunctionExpr *fn = stmt->as.local_function.function;
            print_indent(out, indent);
            fprintf(out, "(local-function %s ", stmt->as.local_function.name);
            dump_name_list(out, "params", fn->params);
            fprintf(out, " (vararg %s)\n", vararg_word(fn->is_vararg));
            print_indent(out, indent + 2);
            fputs("(body", out);
            dump_block_after_open(out, fn->body, indent + 2);
            fputc('\n', out);
            print_indent(out, indent);
            fputc(')', out);
            break;
        }

        case LIRA_STMT_FUNCTION: {
            const LiraFunctionExpr *fn = stmt->as.function_stmt.function;
            print_indent(out, indent);
            fputs("(function ", out);
            dump_function_name(out, stmt->as.function_stmt.path,
                               stmt->as.function_stmt.is_method);
            fputc(' ', out);
            dump_name_list(out, "params", fn->params);
            fprintf(out, " (vararg %s)\n", vararg_word(fn->is_vararg));
            print_indent(out, indent + 2);
            fputs("(body", out);
            dump_block_after_open(out, fn->body, indent + 2);
            fputc('\n', out);
            print_indent(out, indent);
            fputc(')', out);
            break;
        }

        case LIRA_STMT_DO:
            print_indent(out, indent);
            fputs("(do", out);
            dump_block_after_open(out, stmt->as.do_block.body, indent);
            break;

        case LIRA_STMT_IF: {
            const LiraIfBranch *b = stmt->as.if_stmt.branches;
            print_indent(out, indent);
            fputs("(if ", out);
            dump_expr(out, b->condition);
            fputc('\n', out);
            print_indent(out, indent + 2);
            fputs("(then", out);
            dump_block_after_open(out, b->body, indent + 2);
            for (b = b->next; b; b = b->next) {
                fputc('\n', out);
                print_indent(out, indent + 2);
                fputs("(elseif ", out);
                dump_expr(out, b->condition);
                fputc('\n', out);
                print_indent(out, indent + 4);
                fputs("(then", out);
                dump_block_after_open(out, b->body, indent + 4);
                fputc('\n', out);
                print_indent(out, indent + 2);
                fputc(')', out);
            }
            if (stmt->as.if_stmt.else_block) {
                fputc('\n', out);
                print_indent(out, indent + 2);
                fputs("(else", out);
                dump_block_after_open(out, stmt->as.if_stmt.else_block,
                                      indent + 2);
            }
            fputc('\n', out);
            print_indent(out, indent);
            fputc(')', out);
            break;
        }

        case LIRA_STMT_WHILE:
            print_indent(out, indent);
            fputs("(while ", out);
            dump_expr(out, stmt->as.while_stmt.condition);
            fputc('\n', out);
            print_indent(out, indent + 2);
            fputs("(body", out);
            dump_block_after_open(out, stmt->as.while_stmt.body, indent + 2);
            fputc('\n', out);
            print_indent(out, indent);
            fputc(')', out);
            break;

        case LIRA_STMT_REPEAT:
            print_indent(out, indent);
            fputs("(repeat", out);
            if (stmt->as.repeat_stmt.body) {
                for (const LiraStmtList *it =
                         stmt->as.repeat_stmt.body->statements;
                     it; it = it->next) {
                    fputc('\n', out);
                    dump_stmt(out, it->stmt, indent + 2);
                }
            }
            fputc('\n', out);
            print_indent(out, indent + 2);
            fputs("(until ", out);
            dump_expr(out, stmt->as.repeat_stmt.condition);
            fputc(')', out);
            fputc('\n', out);
            print_indent(out, indent);
            fputc(')', out);
            break;

        case LIRA_STMT_NUM_FOR:
            print_indent(out, indent);
            fprintf(out, "(for %s (start ", stmt->as.num_for.name);
            dump_expr(out, stmt->as.num_for.start);
            fputs(") (limit ", out);
            dump_expr(out, stmt->as.num_for.limit);
            fputs(") (step ", out);
            dump_expr(out, stmt->as.num_for.step);
            fputs(")\n", out);
            print_indent(out, indent + 2);
            fputs("(body", out);
            dump_block_after_open(out, stmt->as.num_for.body, indent + 2);
            fputc('\n', out);
            print_indent(out, indent);
            fputc(')', out);
            break;

        case LIRA_STMT_GEN_FOR:
            print_indent(out, indent);
            fputs("(for-in ", out);
            dump_name_list(out, "names", stmt->as.gen_for.names);
            fputc(' ', out);
            dump_expr_list(out, "iter", stmt->as.gen_for.iterators);
            fputc('\n', out);
            print_indent(out, indent + 2);
            fputs("(body", out);
            dump_block_after_open(out, stmt->as.gen_for.body, indent + 2);
            fputc('\n', out);
            print_indent(out, indent);
            fputc(')', out);
            break;
    }
}

void lira_ast_dump_chunk(const LiraBlock *chunk, FILE *out) {
    if (!out) {
        return;
    }
    fputs("(chunk", out);
    if (chunk) {
        for (const LiraStmtList *it = chunk->statements; it; it = it->next) {
            fputc('\n', out);
            dump_stmt(out, it->stmt, 2);
        }
        if (chunk->statements) {
            fputc('\n', out);
        }
    }
    fputs(")\n", out);
}

void lira_ast_dump_expr(const LiraExpr *expr, FILE *out) {
    if (!out) {
        return;
    }
    dump_expr(out, expr);
    fputc('\n', out);
}
