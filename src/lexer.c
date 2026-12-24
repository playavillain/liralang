#include "lexer.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Character helpers (ASCII only, locale-independent)                        */
/* ------------------------------------------------------------------------- */

static int is_alpha_(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_digit_(unsigned char c) {
    return c >= '0' && c <= '9';
}

static int is_alnum_(unsigned char c) {
    return is_alpha_(c) || is_digit_(c);
}

static int is_hex_(unsigned char c) {
    return is_digit_(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int is_space_(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
           c == '\f';
}

static int hex_value(unsigned char c) {
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a') + 10;
    }
    return (int)(c - 'A') + 10;
}

/* ------------------------------------------------------------------------- */
/* Growable byte buffer used while decoding strings                          */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} StrBuf;

static void sb_init(StrBuf *buf) {
    buf->data = NULL;
    buf->length = 0;
    buf->capacity = 0;
}

static void sb_reserve(StrBuf *buf, size_t extra) {
    if (buf->length + extra + 1u <= buf->capacity) {
        return;
    }
    size_t capacity = buf->capacity ? buf->capacity : 32u;
    while (capacity < buf->length + extra + 1u) {
        if (capacity > ((size_t)-1) / 2u) {
            capacity = buf->length + extra + 1u;
            break;
        }
        capacity *= 2u;
    }
    char *data = (char *)realloc(buf->data, capacity);
    if (!data) {
        fprintf(stderr, "lira: out of memory\n");
        exit(1);
    }
    buf->data = data;
    buf->capacity = capacity;
}

static void sb_push(StrBuf *buf, unsigned char c) {
    sb_reserve(buf, 1u);
    buf->data[buf->length++] = (char)c;
}

static const char *sb_cstr(StrBuf *buf) {
    sb_reserve(buf, 1u);
    buf->data[buf->length] = '\0';
    return buf->data;
}

static void sb_free(StrBuf *buf) {
    free(buf->data);
    buf->data = NULL;
    buf->length = 0;
    buf->capacity = 0;
}

/* ------------------------------------------------------------------------- */
/* Lexer primitives                                                          */
/* ------------------------------------------------------------------------- */

static unsigned char peek_at(const LiraLexer *lexer, size_t offset) {
    if (offset >= lexer->length - lexer->pos) {
        return 0;
    }
    return (unsigned char)lexer->source[lexer->pos + offset];
}

static unsigned char peek(const LiraLexer *lexer) {
    return peek_at(lexer, 0);
}

static unsigned char advance_char(LiraLexer *lexer) {
    unsigned char c = (unsigned char)lexer->source[lexer->pos++];
    if (c == '\r') {
        lexer->line++;
        lexer->column = 1;
    } else if (c == '\n') {
        int after_cr = lexer->pos >= 2u && lexer->source[lexer->pos - 2u] == '\r';
        if (!after_cr) {
            lexer->line++;
            lexer->column = 1;
        }
    } else {
        lexer->column++;
    }
    return c;
}

static LiraToken empty_token(LiraTokenType type, const LiraLexer *lexer,
                             int line, int column) {
    LiraToken token;
    memset(&token, 0, sizeof(token));
    token.type = type;
    token.start = lexer->source + lexer->pos;
    token.line = line;
    token.column = column;
    return token;
}

static LiraToken fail_token(LiraLexer *lexer, int line, int column) {
    lexer->failed = 1;
    return empty_token(TOK_ERROR, lexer, line, column);
}

static LiraToken failf(LiraLexer *lexer, int line, int column, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    if (lexer->error.message[0] == '\0') {
        lexer->error.line = line;
        lexer->error.column = column;
        vsnprintf(lexer->error.message, sizeof(lexer->error.message), fmt, args);
        lexer->error.message[sizeof(lexer->error.message) - 1u] = '\0';
    }
    va_end(args);
    return fail_token(lexer, line, column);
}

/* ------------------------------------------------------------------------- */
/* Long brackets: [[ ... ]], [=[ ... ]=], ...                                */
/* ------------------------------------------------------------------------- */

/* Current position must be at '['. Returns level (number of '='), or -1. */
static int long_bracket_level(const LiraLexer *lexer) {
    if (peek(lexer) != '[') {
        return -1;
    }
    size_t i = 1u;
    while (peek_at(lexer, i) == '=') {
        i++;
    }
    if (peek_at(lexer, i) != '[') {
        return -1;
    }
    return (int)(i - 1u);
}

static int is_long_close(const LiraLexer *lexer, int level) {
    if (peek(lexer) != ']') {
        return 0;
    }
    for (int i = 1; i <= level; i++) {
        if (peek_at(lexer, (size_t)i) != '=') {
            return 0;
        }
    }
    return peek_at(lexer, (size_t)level + 1u) == ']';
}

/* Consumes a long bracket starting at '['. If out != NULL, its normalized
 * contents are appended to out. Reports an error using open_line/open_col. */
static int consume_long_bracket(LiraLexer *lexer, int level, StrBuf *out,
                                const char *what, int open_line, int open_col) {
    size_t opener = (size_t)level + 2u;
    for (size_t i = 0; i < opener; i++) {
        advance_char(lexer);
    }

    /* A newline immediately after the opening bracket is skipped. */
    if (peek(lexer) == '\r') {
        advance_char(lexer);
        if (peek(lexer) == '\n') {
            advance_char(lexer);
        }
    } else if (peek(lexer) == '\n') {
        advance_char(lexer);
    }

    for (;;) {
        if (peek(lexer) == 0) {
            return (failf(lexer, open_line, open_col, "unfinished %s", what),
                    0);
        }
        if (is_long_close(lexer, level)) {
            size_t closer = (size_t)level + 2u;
            for (size_t i = 0; i < closer; i++) {
                advance_char(lexer);
            }
            return 1;
        }
        unsigned char c = advance_char(lexer);
        if (out) {
            if (c == '\r') {
                if (peek(lexer) == '\n') {
                    advance_char(lexer);
                }
                sb_push(out, '\n');
            } else {
                sb_push(out, c);
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Strings                                                                   */
/* ------------------------------------------------------------------------- */

static void append_utf8(StrBuf *buf, unsigned long cp) {
    if (cp <= 0x7Fu) {
        sb_push(buf, (unsigned char)cp);
    } else if (cp <= 0x7FFu) {
        sb_push(buf, (unsigned char)(0xC0u | (cp >> 6)));
        sb_push(buf, (unsigned char)(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        sb_push(buf, (unsigned char)(0xE0u | (cp >> 12)));
        sb_push(buf, (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu)));
        sb_push(buf, (unsigned char)(0x80u | (cp & 0x3Fu)));
    } else {
        sb_push(buf, (unsigned char)(0xF0u | (cp >> 18)));
        sb_push(buf, (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu)));
        sb_push(buf, (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu)));
        sb_push(buf, (unsigned char)(0x80u | (cp & 0x3Fu)));
    }
}

static LiraToken lex_short_string(LiraLexer *lexer, int quote) {
    const size_t start_pos = lexer->pos;
    const int start_line = lexer->line;
    const int start_col = lexer->column;
    StrBuf buf;
    sb_init(&buf);
    advance_char(lexer); /* opening quote */

    for (;;) {
        unsigned char c = peek(lexer);
        if (c == 0 || c == '\n' || c == '\r') {
            sb_free(&buf);
            return failf(lexer, start_line, start_col, "unfinished string");
        }
        if (c == (unsigned char)quote) {
            advance_char(lexer);
            break;
        }
        if (c != '\\') {
            sb_push(&buf, c);
            advance_char(lexer);
            continue;
        }

        int esc_line = lexer->line;
        int esc_col = lexer->column;
        advance_char(lexer); /* backslash */
        c = peek(lexer);
        switch (c) {
            case 'a': sb_push(&buf, '\a'); advance_char(lexer); break;
            case 'b': sb_push(&buf, '\b'); advance_char(lexer); break;
            case 'f': sb_push(&buf, '\f'); advance_char(lexer); break;
            case 'n': sb_push(&buf, '\n'); advance_char(lexer); break;
            case 'r': sb_push(&buf, '\r'); advance_char(lexer); break;
            case 't': sb_push(&buf, '\t'); advance_char(lexer); break;
            case 'v': sb_push(&buf, '\v'); advance_char(lexer); break;
            case '\\': sb_push(&buf, '\\'); advance_char(lexer); break;
            case '"': sb_push(&buf, '"'); advance_char(lexer); break;
            case '\'': sb_push(&buf, '\''); advance_char(lexer); break;
            case '\r':
                advance_char(lexer);
                if (peek(lexer) == '\n') {
                    advance_char(lexer);
                }
                sb_push(&buf, '\n');
                break;
            case '\n':
                advance_char(lexer);
                sb_push(&buf, '\n');
                break;
            case 'z':
                advance_char(lexer);
                while (is_space_(peek(lexer))) {
                    advance_char(lexer);
                }
                break;
            case 'x': {
                advance_char(lexer);
                if (!is_hex_(peek(lexer)) || !is_hex_(peek_at(lexer, 1u))) {
                    sb_free(&buf);
                    return failf(lexer, esc_line, esc_col,
                                 "invalid hexadecimal escape sequence");
                }
                int hi = hex_value(advance_char(lexer));
                int lo = hex_value(advance_char(lexer));
                sb_push(&buf, (unsigned char)(hi * 16 + lo));
                break;
            }
            case 'u': {
                advance_char(lexer);
                if (peek(lexer) != '{') {
                    sb_free(&buf);
                    return failf(lexer, esc_line, esc_col,
                                 "missing '{' in UTF-8 escape");
                }
                advance_char(lexer);
                if (!is_hex_(peek(lexer))) {
                    sb_free(&buf);
                    return failf(lexer, esc_line, esc_col,
                                 "hexadecimal digit expected in UTF-8 escape");
                }
                unsigned long cp = 0;
                while (is_hex_(peek(lexer))) {
                    cp = cp * 16ul + (unsigned long)hex_value(advance_char(lexer));
                    if (cp > 0x10FFFFul) {
                        sb_free(&buf);
                        return failf(lexer, esc_line, esc_col,
                                     "UTF-8 escape value too large");
                    }
                }
                if (peek(lexer) != '}') {
                    sb_free(&buf);
                    return failf(lexer, esc_line, esc_col,
                                 "missing '}' in UTF-8 escape");
                }
                advance_char(lexer);
                if (cp >= 0xD800ul && cp <= 0xDFFFul) {
                    sb_free(&buf);
                    return failf(lexer, esc_line, esc_col,
                                 "UTF-8 escape is a surrogate");
                }
                append_utf8(&buf, cp);
                break;
            }
            case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9': {
                int value = 0;
                for (int i = 0; i < 3 && is_digit_(peek(lexer)); i++) {
                    value = value * 10 + (int)(advance_char(lexer) - '0');
                }
                if (value > 255) {
                    sb_free(&buf);
                    return failf(lexer, esc_line, esc_col,
                                 "decimal escape too large");
                }
                sb_push(&buf, (unsigned char)value);
                break;
            }
            case 0:
                sb_free(&buf);
                return failf(lexer, start_line, start_col, "unfinished string");
            default:
                sb_free(&buf);
                return failf(lexer, esc_line, esc_col,
                             "invalid escape sequence '\\%c'", (char)c);
        }
    }

    const char *cstr = sb_cstr(&buf);
    LiraToken token = empty_token(TOK_STRING, lexer, start_line, start_col);
    token.start = lexer->source + start_pos;
    token.length = lexer->pos - start_pos;
    token.string = lira_arena_strndup(lexer->arena, cstr, buf.length);
    token.string_length = buf.length;
    sb_free(&buf);
    return token;
}

static LiraToken lex_long_string(LiraLexer *lexer) {
    const size_t start_pos = lexer->pos;
    const int start_line = lexer->line;
    const int start_col = lexer->column;
    int level = long_bracket_level(lexer);
    StrBuf buf;
    sb_init(&buf);
    if (!consume_long_bracket(lexer, level, &buf, "long string", start_line,
                              start_col)) {
        sb_free(&buf);
        return fail_token(lexer, start_line, start_col);
    }
    const char *cstr = sb_cstr(&buf);
    LiraToken token = empty_token(TOK_STRING, lexer, start_line, start_col);
    token.start = lexer->source + start_pos;
    token.length = lexer->pos - start_pos;
    token.string = lira_arena_strndup(lexer->arena, cstr, buf.length);
    token.string_length = buf.length;
    sb_free(&buf);
    return token;
}

/* ------------------------------------------------------------------------- */
/* Numbers                                                                   */
/* ------------------------------------------------------------------------- */

static double convert_hex_number(const char *text, size_t len) {
    size_t i = 2u; /* skip 0x */
    double value = 0.0;
    while (i < len && text[i] != '.' && text[i] != 'p' && text[i] != 'P') {
        value = value * 16.0 + (double)hex_value((unsigned char)text[i]);
        i++;
    }
    if (i < len && text[i] == '.') {
        double scale = 1.0 / 16.0;
        i++;
        while (i < len && text[i] != 'p' && text[i] != 'P') {
            value += (double)hex_value((unsigned char)text[i]) * scale;
            scale /= 16.0;
            i++;
        }
    }
    if (i < len && (text[i] == 'p' || text[i] == 'P')) {
        int negative = 0;
        long exponent = 0;
        i++;
        if (i < len && (text[i] == '+' || text[i] == '-')) {
            negative = text[i] == '-';
            i++;
        }
        while (i < len) {
            if (exponent < 100000L) {
                exponent = exponent * 10L + (long)(text[i] - '0');
            }
            i++;
        }
        if (exponent > 100000L) {
            exponent = 100000L;
        }
        value = ldexp(value, (int)(negative ? -exponent : exponent));
    }
    return value;
}

static LiraToken lex_number(LiraLexer *lexer) {
    const size_t start_pos = lexer->pos;
    const int start_line = lexer->line;
    const int start_col = lexer->column;
    int is_hex = 0;

    if (peek(lexer) == '0' && (peek_at(lexer, 1u) == 'x' ||
                               peek_at(lexer, 1u) == 'X')) {
        is_hex = 1;
        advance_char(lexer);
        advance_char(lexer);
        size_t digits = 0;
        while (is_hex_(peek(lexer))) {
            advance_char(lexer);
            digits++;
        }
        if (peek(lexer) == '.' && peek_at(lexer, 1u) != '.') {
            advance_char(lexer);
            while (is_hex_(peek(lexer))) {
                advance_char(lexer);
                digits++;
            }
        }
        if (digits == 0) {
            return failf(lexer, start_line, start_col,
                         "malformed number near '%.*s'",
                         (int)(lexer->pos - start_pos),
                         lexer->source + start_pos);
        }
        if (peek(lexer) == 'p' || peek(lexer) == 'P') {
            advance_char(lexer);
            if (peek(lexer) == '+' || peek(lexer) == '-') {
                advance_char(lexer);
            }
            if (!is_digit_(peek(lexer))) {
                return failf(lexer, start_line, start_col,
                             "malformed number near '%.*s'",
                             (int)(lexer->pos - start_pos),
                             lexer->source + start_pos);
            }
            while (is_digit_(peek(lexer))) {
                advance_char(lexer);
            }
        }
    } else {
        if (peek(lexer) == '.') {
            advance_char(lexer);
            while (is_digit_(peek(lexer))) {
                advance_char(lexer);
            }
        } else {
            while (is_digit_(peek(lexer))) {
                advance_char(lexer);
            }
            if (peek(lexer) == '.' && peek_at(lexer, 1u) != '.') {
                advance_char(lexer);
                while (is_digit_(peek(lexer))) {
                    advance_char(lexer);
                }
            }
        }
        if (peek(lexer) == 'e' || peek(lexer) == 'E') {
            advance_char(lexer);
            if (peek(lexer) == '+' || peek(lexer) == '-') {
                advance_char(lexer);
            }
            if (!is_digit_(peek(lexer))) {
                return failf(lexer, start_line, start_col,
                             "malformed number near '%.*s'",
                             (int)(lexer->pos - start_pos),
                             lexer->source + start_pos);
            }
            while (is_digit_(peek(lexer))) {
                advance_char(lexer);
            }
        }
    }

    if (is_alpha_(peek(lexer)) ||
        (peek(lexer) == '.' && peek_at(lexer, 1u) != '.')) {
        return failf(lexer, start_line, start_col,
                     "malformed number near '%.*s'",
                     (int)(lexer->pos - start_pos),
                     lexer->source + start_pos);
    }

    size_t len = lexer->pos - start_pos;
    double value = 0.0;
    if (is_hex) {
        value = convert_hex_number(lexer->source + start_pos, len);
    } else {
        char stack_buf[128];
        char *buf = stack_buf;
        if (len + 1u > sizeof(stack_buf)) {
            buf = (char *)malloc(len + 1u);
            if (!buf) {
                fprintf(stderr, "lira: out of memory\n");
                exit(1);
            }
        }
        memcpy(buf, lexer->source + start_pos, len);
        buf[len] = '\0';
        char *end = NULL;
        value = strtod(buf, &end);
        int ok = end == buf + len;
        if (buf != stack_buf) {
            free(buf);
        }
        if (!ok) {
            return failf(lexer, start_line, start_col, "malformed number");
        }
    }

    LiraToken token = empty_token(TOK_NUMBER, lexer, start_line, start_col);
    token.start = lexer->source + start_pos;
    token.length = len;
    token.number = value;
    return token;
}

/* ------------------------------------------------------------------------- */
/* Identifiers, keywords, whitespace, comments                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *text;
    LiraTokenType type;
} Keyword;

static const Keyword keyword_table[] = {
    {"and", TOK_AND},         {"break", TOK_BREAK},
    {"do", TOK_DO},           {"else", TOK_ELSE},
    {"elseif", TOK_ELSEIF},   {"end", TOK_END},
    {"false", TOK_FALSE},     {"for", TOK_FOR},
    {"function", TOK_FUNCTION}, {"if", TOK_IF},
    {"in", TOK_IN},           {"local", TOK_LOCAL},
    {"nil", TOK_NIL},         {"not", TOK_NOT},
    {"or", TOK_OR},           {"repeat", TOK_REPEAT},
    {"return", TOK_RETURN},   {"then", TOK_THEN},
    {"true", TOK_TRUE},       {"until", TOK_UNTIL},
    {"while", TOK_WHILE}
};

static LiraTokenType keyword_lookup(const char *text, size_t len) {
    size_t count = sizeof(keyword_table) / sizeof(keyword_table[0]);
    for (size_t i = 0; i < count; i++) {
        if (strlen(keyword_table[i].text) == len &&
            memcmp(keyword_table[i].text, text, len) == 0) {
            return keyword_table[i].type;
        }
    }
    return TOK_IDENT;
}

static LiraToken lex_ident(LiraLexer *lexer) {
    const size_t start_pos = lexer->pos;
    const int start_line = lexer->line;
    const int start_col = lexer->column;
    while (is_alnum_(peek(lexer))) {
        advance_char(lexer);
    }
    size_t len = lexer->pos - start_pos;
    LiraToken token = empty_token(
        keyword_lookup(lexer->source + start_pos, len), lexer, start_line,
        start_col);
    token.start = lexer->source + start_pos;
    token.length = len;
    return token;
}

static LiraToken make_token(LiraLexer *lexer, LiraTokenType type, size_t n,
                            int line, int col) {
    size_t start_pos = lexer->pos;
    for (size_t i = 0; i < n; i++) {
        advance_char(lexer);
    }
    LiraToken token = empty_token(type, lexer, line, col);
    token.start = lexer->source + start_pos;
    token.length = n;
    return token;
}

static int skip_space_and_comments(LiraLexer *lexer) {
    for (;;) {
        while (is_space_(peek(lexer))) {
            advance_char(lexer);
        }
        if (!(peek(lexer) == '-' && peek_at(lexer, 1u) == '-')) {
            return 1;
        }
        const int line = lexer->line;
        const int col = lexer->column;
        advance_char(lexer);
        advance_char(lexer);
        int level = long_bracket_level(lexer);
        if (level >= 0) {
            if (!consume_long_bracket(lexer, level, NULL, "long comment", line,
                                      col)) {
                return 0;
            }
        } else {
            while (peek(lexer) != 0 && peek(lexer) != '\n' &&
                   peek(lexer) != '\r') {
                advance_char(lexer);
            }
        }
    }
}

void lira_lexer_init(LiraLexer *lexer, const char *source, const char *filename,
                     LiraArena *arena) {
    memset(lexer, 0, sizeof(*lexer));
    lexer->source = source ? source : "";
    lexer->filename = filename ? filename : "<input>";
    lexer->length = strlen(lexer->source);
    lexer->pos = 0;
    lexer->line = 1;
    lexer->column = 1;
    lexer->arena = arena;
    lira_error_clear(&lexer->error);

    /* Skip UTF-8 BOM if present. */
    if (lexer->length >= 3u &&
        (unsigned char)lexer->source[0] == 0xEFu &&
        (unsigned char)lexer->source[1] == 0xBBu &&
        (unsigned char)lexer->source[2] == 0xBFu) {
        lexer->pos = 3u;
    }

    /* Allow a shebang line at the very beginning of a file. */
    if (peek(lexer) == '#' && peek_at(lexer, 1u) == '!') {
        while (peek(lexer) != 0 && peek(lexer) != '\n' && peek(lexer) != '\r') {
            advance_char(lexer);
        }
    }
}

LiraToken lira_lexer_next(LiraLexer *lexer) {
    if (lexer->failed) {
        return fail_token(lexer, lexer->error.line, lexer->error.column);
    }
    if (!skip_space_and_comments(lexer)) {
        return fail_token(lexer, lexer->error.line, lexer->error.column);
    }
    if (lexer->pos >= lexer->length) {
        return empty_token(TOK_EOF, lexer, lexer->line, lexer->column);
    }

    const int line = lexer->line;
    const int col = lexer->column;
    unsigned char c = peek(lexer);

    if (is_alpha_(c)) {
        return lex_ident(lexer);
    }
    if (is_digit_(c) || (c == '.' && is_digit_(peek_at(lexer, 1u)))) {
        return lex_number(lexer);
    }
    if (c == '"' || c == '\'') {
        return lex_short_string(lexer, (int)c);
    }
    if (c == '[') {
        int level = long_bracket_level(lexer);
        if (level >= 0) {
            return lex_long_string(lexer);
        }
    }

    switch (c) {
        case '+':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_PLUS_ASSIGN, 2u, line, col);
            }
            return make_token(lexer, TOK_PLUS, 1u, line, col);
        case '-':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_MINUS_ASSIGN, 2u, line, col);
            }
            return make_token(lexer, TOK_MINUS, 1u, line, col);
        case '*':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_STAR_ASSIGN, 2u, line, col);
            }
            return make_token(lexer, TOK_STAR, 1u, line, col);
        case '%':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_PERCENT_ASSIGN, 2u, line, col);
            }
            return make_token(lexer, TOK_PERCENT, 1u, line, col);
        case '^':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_CARET_ASSIGN, 2u, line, col);
            }
            return make_token(lexer, TOK_CARET, 1u, line, col);
        case '#': return make_token(lexer, TOK_HASH, 1u, line, col);
        case '&':
        case '|':
            return failf(lexer, line, col,
                         "bitwise operators are not supported; use the bit library");
        case '(': return make_token(lexer, TOK_LPAREN, 1u, line, col);
        case ')': return make_token(lexer, TOK_RPAREN, 1u, line, col);
        case '{': return make_token(lexer, TOK_LBRACE, 1u, line, col);
        case '}': return make_token(lexer, TOK_RBRACE, 1u, line, col);
        case '[': return make_token(lexer, TOK_LBRACKET, 1u, line, col);
        case ']': return make_token(lexer, TOK_RBRACKET, 1u, line, col);
        case ';': return make_token(lexer, TOK_SEMI, 1u, line, col);
        case ':': return make_token(lexer, TOK_COLON, 1u, line, col);
        case ',': return make_token(lexer, TOK_COMMA, 1u, line, col);
        case '/':
            if (peek_at(lexer, 1u) == '/') {
                if (peek_at(lexer, 2u) == '=') {
                    return make_token(lexer, TOK_IDIV_ASSIGN, 3u, line, col);
                }
                return make_token(lexer, TOK_IDIV, 2u, line, col);
            }
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_SLASH_ASSIGN, 2u, line, col);
            }
            return make_token(lexer, TOK_SLASH, 1u, line, col);
        case '~':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_NE, 2u, line, col);
            }
            return failf(lexer, line, col,
                         "bitwise operators are not supported; use the bit library");
        case '!':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_NE, 2u, line, col);
            }
            return failf(lexer, line, col, "unexpected '!' (use 'not' or '!=')");
        case '=':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_EQ, 2u, line, col);
            }
            return make_token(lexer, TOK_ASSIGN, 1u, line, col);
        case '<':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_LE, 2u, line, col);
            }
            if (peek_at(lexer, 1u) == '<') {
                return failf(lexer, line, col,
                             "bitwise operators are not supported; use the bit library");
            }
            return make_token(lexer, TOK_LT, 1u, line, col);
        case '>':
            if (peek_at(lexer, 1u) == '=') {
                return make_token(lexer, TOK_GE, 2u, line, col);
            }
            if (peek_at(lexer, 1u) == '>') {
                return failf(lexer, line, col,
                             "bitwise operators are not supported; use the bit library");
            }
            return make_token(lexer, TOK_GT, 1u, line, col);
        case '.':
            if (peek_at(lexer, 1u) == '.') {
                if (peek_at(lexer, 2u) == '.') {
                    return make_token(lexer, TOK_VARARG, 3u, line, col);
                }
                if (peek_at(lexer, 2u) == '=') {
                    return make_token(lexer, TOK_CONCAT_ASSIGN, 3u, line, col);
                }
                return make_token(lexer, TOK_CONCAT, 2u, line, col);
            }
            return make_token(lexer, TOK_DOT, 1u, line, col);
        default:
            if (c >= 32u && c < 127u) {
                return failf(lexer, line, col, "unexpected character '%c'",
                             (char)c);
            }
            return failf(lexer, line, col,
                         "unexpected byte 0x%02X in source", (unsigned)c);
    }
}

int lira_lex_all(const char *source, const char *filename, LiraArena *arena,
                 LiraToken **tokens, size_t *count, LiraError *error) {
    LiraLexer lexer;
    lira_lexer_init(&lexer, source, filename, arena);
    if (error) {
        lira_error_clear(error);
    }

    LiraToken *buffer = NULL;
    size_t length = 0;
    size_t capacity = 0;

    for (;;) {
        LiraToken token = lira_lexer_next(&lexer);
        if (token.type == TOK_ERROR) {
            free(buffer);
            if (error) {
                *error = lexer.error;
            }
            return 0;
        }
        if (length == capacity) {
            size_t next_capacity = capacity ? capacity * 2u : 64u;
            LiraToken *grown = (LiraToken *)realloc(
                buffer, next_capacity * sizeof(LiraToken));
            if (!grown) {
                fprintf(stderr, "lira: out of memory\n");
                exit(1);
            }
            buffer = grown;
            capacity = next_capacity;
        }
        buffer[length++] = token;
        if (token.type == TOK_EOF) {
            break;
        }
    }

    if (tokens) {
        *tokens = (LiraToken *)lira_arena_calloc(arena, length, sizeof(LiraToken));
        memcpy(*tokens, buffer, length * sizeof(LiraToken));
    }
    if (count) {
        *count = length;
    }
    free(buffer);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Token names                                                               */
/* ------------------------------------------------------------------------- */

const char *lira_token_type_symbol(LiraTokenType type) {
    switch (type) {
        case TOK_PLUS_ASSIGN: return "+=";
        case TOK_MINUS_ASSIGN: return "-=";
        case TOK_STAR_ASSIGN: return "*=";
        case TOK_SLASH_ASSIGN: return "/=";
        case TOK_IDIV_ASSIGN: return "//=";
        case TOK_PERCENT_ASSIGN: return "%=";
        case TOK_CARET_ASSIGN: return "^=";
        case TOK_CONCAT_ASSIGN: return "..=";
        case TOK_AND: return "and";
        case TOK_BREAK: return "break";
        case TOK_DO: return "do";
        case TOK_ELSE: return "else";
        case TOK_ELSEIF: return "elseif";
        case TOK_END: return "end";
        case TOK_FALSE: return "false";
        case TOK_FOR: return "for";
        case TOK_FUNCTION: return "function";
        case TOK_IF: return "if";
        case TOK_IN: return "in";
        case TOK_LOCAL: return "local";
        case TOK_NIL: return "nil";
        case TOK_NOT: return "not";
        case TOK_OR: return "or";
        case TOK_REPEAT: return "repeat";
        case TOK_RETURN: return "return";
        case TOK_THEN: return "then";
        case TOK_TRUE: return "true";
        case TOK_UNTIL: return "until";
        case TOK_WHILE: return "while";
        case TOK_PLUS: return "+";
        case TOK_MINUS: return "-";
        case TOK_STAR: return "*";
        case TOK_SLASH: return "/";
        case TOK_IDIV: return "//";
        case TOK_PERCENT: return "%";
        case TOK_CARET: return "^";
        case TOK_HASH: return "#";
        case TOK_EQ: return "==";
        case TOK_NE: return "~=";
        case TOK_LT: return "<";
        case TOK_LE: return "<=";
        case TOK_GT: return ">";
        case TOK_GE: return ">=";
        case TOK_ASSIGN: return "=";
        case TOK_LPAREN: return "(";
        case TOK_RPAREN: return ")";
        case TOK_LBRACE: return "{";
        case TOK_RBRACE: return "}";
        case TOK_LBRACKET: return "[";
        case TOK_RBRACKET: return "]";
        case TOK_SEMI: return ";";
        case TOK_COLON: return ":";
        case TOK_COMMA: return ",";
        case TOK_DOT: return ".";
        case TOK_CONCAT: return "..";
        case TOK_VARARG: return "...";
        default: return "";
    }
}

const char *lira_token_type_name(LiraTokenType type) {
    switch (type) {
        case TOK_EOF: return "end of file";
        case TOK_IDENT: return "identifier";
        case TOK_NUMBER: return "number";
        case TOK_STRING: return "string";
        case TOK_ERROR: return "error";
        default: return lira_token_type_symbol(type);
    }
}
