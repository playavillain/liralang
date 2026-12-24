#ifndef LIRA_PARSER_H
#define LIRA_PARSER_H

#include <stddef.h>

#include "arena.h"
#include "ast.h"
#include "error.h"
#include "lexer.h"

/* Lexes and parses source into an arena-allocated AST chunk.
 * Returns NULL on error and fills *error. */
LiraBlock *lira_parse(const char *source, const char *filename, LiraArena *arena,
                      LiraError *error);

/* Parses a token array ending with TOK_EOF. The resulting AST is fully
 * arena-owned and does not reference the token array after parsing. */
LiraBlock *lira_parse_tokens(const LiraToken *tokens, size_t count,
                             const char *filename, LiraArena *arena,
                             LiraError *error);

#endif
