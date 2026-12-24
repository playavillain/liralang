#ifndef LIRA_LEXER_H
#define LIRA_LEXER_H

#include <stddef.h>

#include "arena.h"
#include "error.h"

typedef enum {
    TOK_EOF = 0,
    TOK_IDENT,
    TOK_NUMBER,
    TOK_STRING,

    /* keywords */
    TOK_AND,
    TOK_BREAK,
    TOK_DO,
    TOK_ELSE,
    TOK_ELSEIF,
    TOK_END,
    TOK_FALSE,
    TOK_FOR,
    TOK_FUNCTION,
    TOK_IF,
    TOK_IN,
    TOK_LOCAL,
    TOK_NIL,
    TOK_NOT,
    TOK_OR,
    TOK_REPEAT,
    TOK_RETURN,
    TOK_THEN,
    TOK_TRUE,
    TOK_UNTIL,
    TOK_WHILE,

    /* operators and punctuation */
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,
    TOK_IDIV,
    TOK_PERCENT,
    TOK_CARET,
    TOK_HASH,
    TOK_EQ,
    TOK_NE,
    TOK_LT,
    TOK_LE,
    TOK_GT,
    TOK_GE,
    TOK_ASSIGN,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_SEMI,
    TOK_COLON,
    TOK_COMMA,
    TOK_DOT,
    TOK_CONCAT,
    TOK_VARARG,

    /* compound assignment */
    TOK_PLUS_ASSIGN,
    TOK_MINUS_ASSIGN,
    TOK_STAR_ASSIGN,
    TOK_SLASH_ASSIGN,
    TOK_IDIV_ASSIGN,
    TOK_PERCENT_ASSIGN,
    TOK_CARET_ASSIGN,
    TOK_CONCAT_ASSIGN,

    TOK_ERROR
} LiraTokenType;

typedef struct {
    LiraTokenType type;
    const char *start;
    size_t length;
    int line;
    int column;
    double number;          /* valid for TOK_NUMBER */
    const char *string;     /* decoded, NUL-terminated, valid for TOK_STRING */
    size_t string_length;   /* decoded length, may contain embedded NUL */
} LiraToken;

typedef struct {
    const char *source;
    const char *filename;
    size_t length;
    size_t pos;
    int line;
    int column;
    LiraArena *arena;
    LiraError error;
    int failed;
} LiraLexer;

void lira_lexer_init(LiraLexer *lexer, const char *source, const char *filename,
                     LiraArena *arena);
LiraToken lira_lexer_next(LiraLexer *lexer);

/* Tokenizes the whole source. On success returns 1 and stores an
 * arena-allocated array (ending with TOK_EOF) in *tokens / *count. */
int lira_lex_all(const char *source, const char *filename, LiraArena *arena,
                 LiraToken **tokens, size_t *count, LiraError *error);

const char *lira_token_type_name(LiraTokenType type);
const char *lira_token_type_symbol(LiraTokenType type);

#endif
