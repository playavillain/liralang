#ifndef LIRA_AST_H
#define LIRA_AST_H

#include <stddef.h>
#include <stdio.h>

typedef struct LiraExpr LiraExpr;
typedef struct LiraStmt LiraStmt;
typedef struct LiraBlock LiraBlock;
typedef struct LiraExprList LiraExprList;
typedef struct LiraStmtList LiraStmtList;
typedef struct LiraNameList LiraNameList;
typedef struct LiraTableField LiraTableField;
typedef struct LiraIfBranch LiraIfBranch;
typedef struct LiraFunctionExpr LiraFunctionExpr;
typedef struct LiraClassMember LiraClassMember;

typedef struct {
    int line;
    int column;
} LiraLoc;

typedef enum {
    LIRA_EXPR_NIL,
    LIRA_EXPR_BOOL,
    LIRA_EXPR_NUMBER,
    LIRA_EXPR_STRING,
    LIRA_EXPR_NAME,
    LIRA_EXPR_VARARG,
    LIRA_EXPR_PAREN,
    LIRA_EXPR_UNARY,
    LIRA_EXPR_BINARY,
    LIRA_EXPR_CALL,
    LIRA_EXPR_METHOD_CALL,
    LIRA_EXPR_INDEX,
    LIRA_EXPR_TABLE,
    LIRA_EXPR_FUNCTION
} LiraExprKind;

typedef enum {
    LIRA_UNOP_NEG,
    LIRA_UNOP_NOT,
    LIRA_UNOP_LEN
} LiraUnaryOp;

typedef enum {
    LIRA_BINOP_OR,
    LIRA_BINOP_AND,
    LIRA_BINOP_EQ,
    LIRA_BINOP_NE,
    LIRA_BINOP_LT,
    LIRA_BINOP_LE,
    LIRA_BINOP_GT,
    LIRA_BINOP_GE,
    LIRA_BINOP_CONCAT,
    LIRA_BINOP_ADD,
    LIRA_BINOP_SUB,
    LIRA_BINOP_MUL,
    LIRA_BINOP_DIV,
    LIRA_BINOP_IDIV,
    LIRA_BINOP_MOD,
    LIRA_BINOP_POW
} LiraBinaryOp;

typedef enum {
    LIRA_FIELD_ARRAY,
    LIRA_FIELD_NAMED,
    LIRA_FIELD_INDEX
} LiraTableFieldKind;

typedef enum {
    LIRA_STMT_LOCAL,
    LIRA_STMT_LOCAL_FUNCTION,
    LIRA_STMT_ASSIGN,
    LIRA_STMT_CALL,
    LIRA_STMT_DO,
    LIRA_STMT_IF,
    LIRA_STMT_WHILE,
    LIRA_STMT_REPEAT,
    LIRA_STMT_NUM_FOR,
    LIRA_STMT_GEN_FOR,
    LIRA_STMT_FUNCTION,
    LIRA_STMT_RETURN,
    LIRA_STMT_BREAK,
    LIRA_STMT_CONTINUE,
    LIRA_STMT_COMPOUND,
    LIRA_STMT_CLASS
} LiraStmtKind;

typedef struct {
    const char *data;
    size_t length;
} LiraStringLit;

typedef struct {
    LiraExpr *inner;
} LiraParenExpr;

typedef struct {
    LiraUnaryOp op;
    LiraExpr *operand;
} LiraUnaryExpr;

typedef struct {
    LiraBinaryOp op;
    LiraExpr *left;
    LiraExpr *right;
} LiraBinaryExpr;

typedef struct {
    LiraExpr *callee;
    LiraExprList *args;
} LiraCallExpr;

typedef struct {
    LiraExpr *object;
    const char *method;
    LiraExprList *args;
} LiraMethodCallExpr;

typedef struct {
    LiraExpr *object;
    LiraExpr *key;
} LiraIndexExpr;

struct LiraExprList {
    LiraExpr *expr;
    LiraExprList *next;
};

struct LiraNameList {
    const char *name;
    LiraNameList *next;
};

struct LiraTableField {
    LiraTableFieldKind kind;
    const char *name;   /* LIRA_FIELD_NAMED */
    LiraExpr *key;      /* LIRA_FIELD_INDEX */
    LiraExpr *value;
    LiraLoc loc;
    LiraTableField *next;
};

struct LiraFunctionExpr {
    LiraNameList *params;
    int is_vararg;
    LiraBlock *body;
    LiraLoc loc;
};

struct LiraExpr {
    LiraExprKind kind;
    LiraLoc loc;
    union {
        int boolean;
        double number;
        LiraStringLit string;
        const char *name;
        LiraParenExpr paren;
        LiraUnaryExpr unary;
        LiraBinaryExpr binary;
        LiraCallExpr call;
        LiraMethodCallExpr method_call;
        LiraIndexExpr index;
        LiraTableField *table_fields;
        LiraFunctionExpr *function;
    } as;
};

struct LiraStmtList {
    LiraStmt *stmt;
    LiraStmtList *next;
};

struct LiraBlock {
    LiraStmtList *statements;
    LiraLoc loc;
};

struct LiraIfBranch {
    LiraExpr *condition;
    LiraBlock *body;
    LiraLoc loc;
    LiraIfBranch *next;
};

typedef struct {
    LiraNameList *names;
    LiraExprList *values;
} LiraLocalStmt;

typedef struct {
    const char *name;
    LiraFunctionExpr *function;
} LiraLocalFunctionStmt;

typedef struct {
    LiraExprList *targets;
    LiraExprList *values;
} LiraAssignStmt;

typedef struct {
    LiraExpr *call;
} LiraCallStmt;

typedef struct {
    LiraBlock *body;
} LiraDoStmt;

typedef struct {
    LiraIfBranch *branches;
    LiraBlock *else_block;
} LiraIfStmt;

typedef struct {
    LiraExpr *condition;
    LiraBlock *body;
} LiraWhileStmt;

typedef struct {
    LiraBlock *body;
    LiraExpr *condition;
} LiraRepeatStmt;

typedef struct {
    const char *name;
    LiraExpr *start;
    LiraExpr *limit;
    LiraExpr *step;
    LiraBlock *body;
} LiraNumForStmt;

typedef struct {
    LiraNameList *names;
    LiraExprList *iterators;
    LiraBlock *body;
} LiraGenForStmt;

typedef struct {
    LiraNameList *path;
    int is_method;
    LiraFunctionExpr *function;
} LiraFunctionStmt;

typedef struct {
    LiraExprList *values;
} LiraReturnStmt;

typedef struct {
    LiraExpr *target; /* name or index expression */
    LiraExpr *value;
    LiraBinaryOp op;
} LiraCompoundStmt;

/* A method or a field default in a class body: exactly one of the two is set.
 * Methods already have `self` as their first parameter. */
struct LiraClassMember {
    const char *name;
    LiraFunctionExpr *method;
    LiraExpr *value;
    LiraLoc loc;
    LiraClassMember *next;
};

typedef struct {
    const char *name;
    LiraExpr *parent; /* NULL when the class has none */
    LiraClassMember *members;
    int is_local;
} LiraClassStmt;

struct LiraStmt {
    LiraStmtKind kind;
    LiraLoc loc;
    union {
        LiraLocalStmt local;
        LiraLocalFunctionStmt local_function;
        LiraAssignStmt assign;
        LiraCallStmt call;
        LiraDoStmt do_block;
        LiraIfStmt if_stmt;
        LiraWhileStmt while_stmt;
        LiraRepeatStmt repeat_stmt;
        LiraNumForStmt num_for;
        LiraGenForStmt gen_for;
        LiraFunctionStmt function_stmt;
        LiraReturnStmt return_stmt;
        LiraCompoundStmt compound;
        LiraClassStmt class_stmt;
    } as;
};

const char *lira_expr_kind_name(LiraExprKind kind);
const char *lira_stmt_kind_name(LiraStmtKind kind);
const char *lira_unary_op_symbol(LiraUnaryOp op);
const char *lira_binary_op_symbol(LiraBinaryOp op);

void lira_ast_dump_chunk(const LiraBlock *chunk, FILE *out);
void lira_ast_dump_expr(const LiraExpr *expr, FILE *out);

#endif
