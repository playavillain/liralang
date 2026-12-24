#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "lexer.h"
#include "test_util.h"

static LiraArena arena;

static LiraToken *lex_ok(const char *src, size_t *count_out) {
    LiraToken *tokens = NULL;
    size_t count = 0;
    LiraError error;
    lira_error_clear(&error);
    if (!lira_lex_all(src, "<test>", &arena, &tokens, &count, &error)) {
        tests_run++;
        tests_failed++;
        fprintf(stderr, "FAIL: unexpected lex error at %d:%d: %s (source: %s)\n",
                error.line, error.column, error.message, src);
        *count_out = 0;
        return NULL;
    }
    *count_out = count;
    return tokens;
}

static void expect_lex_error(const char *src, int line, int column,
                             const char *needle) {
    LiraToken *tokens = NULL;
    size_t count = 0;
    LiraError error;
    lira_error_clear(&error);
    int ok = lira_lex_all(src, "<test>", &arena, &tokens, &count, &error);
    CHECK(!ok);
    if (ok) {
        fprintf(stderr, "  expected a lex error for: [%s]\n", src);
        return;
    }
    CHECK(error.line == line);
    CHECK(error.column == column);
    CHECK(strstr(error.message, needle) != NULL);
    if (strstr(error.message, needle) == NULL) {
        fprintf(stderr, "  error was: %d:%d: %s\n", error.line, error.column,
                error.message);
    }
}

static void expect_string_lit(const char *src, const char *expected,
                              size_t expected_len) {
    size_t count = 0;
    LiraToken *tokens = lex_ok(src, &count);
    CHECK(count == 2);
    if (count != 2) {
        return;
    }
    CHECK(tokens[0].type == TOK_STRING);
    CHECK(tokens[0].string_length == expected_len);
    CHECK(tokens[0].string_length == expected_len &&
          memcmp(tokens[0].string, expected, expected_len) == 0);
    CHECK(tokens[0].string[expected_len] == '\0');
}

static void test_keywords(void) {
    static const struct {
        const char *src;
        LiraTokenType type;
    } keywords[] = {
        {"and", TOK_AND},       {"break", TOK_BREAK},
        {"do", TOK_DO},         {"else", TOK_ELSE},
        {"elseif", TOK_ELSEIF}, {"end", TOK_END},
        {"false", TOK_FALSE},   {"for", TOK_FOR},
        {"function", TOK_FUNCTION}, {"if", TOK_IF},
        {"in", TOK_IN},         {"local", TOK_LOCAL},
        {"nil", TOK_NIL},       {"not", TOK_NOT},
        {"or", TOK_OR},         {"repeat", TOK_REPEAT},
        {"return", TOK_RETURN}, {"then", TOK_THEN},
        {"true", TOK_TRUE},     {"until", TOK_UNTIL},
        {"while", TOK_WHILE}
    };
    size_t n = sizeof(keywords) / sizeof(keywords[0]);
    for (size_t i = 0; i < n; i++) {
        size_t count = 0;
        LiraToken *tokens = lex_ok(keywords[i].src, &count);
        CHECK(count == 2);
        if (count == 2) {
            CHECK(tokens[0].type == keywords[i].type);
            CHECK(tokens[0].length == strlen(keywords[i].src));
            CHECK(tokens[1].type == TOK_EOF);
        }
    }

    static const char *idents[] = {
        "print", "_x", "x1", "localx", "End", "nil2", "function_", "_"
    };
    n = sizeof(idents) / sizeof(idents[0]);
    for (size_t i = 0; i < n; i++) {
        size_t count = 0;
        LiraToken *tokens = lex_ok(idents[i], &count);
        CHECK(count == 2);
        if (count == 2) {
            CHECK(tokens[0].type == TOK_IDENT);
            CHECK(tokens[0].length == strlen(idents[i]));
            CHECK(memcmp(tokens[0].start, idents[i], tokens[0].length) == 0);
        }
    }
}

static void test_operators_and_punctuation(void) {
    static const struct {
        const char *src;
        LiraTokenType type;
    } ops[] = {
        {"+", TOK_PLUS},       {"-", TOK_MINUS},
        {"*", TOK_STAR},       {"/", TOK_SLASH},
        {"//", TOK_IDIV},      {"%", TOK_PERCENT},
        {"^", TOK_CARET},      {"#", TOK_HASH},
        {"==", TOK_EQ},        {"~=", TOK_NE},
        {"<", TOK_LT},
        {"<=", TOK_LE},        {">", TOK_GT},
        {">=", TOK_GE},        {"=", TOK_ASSIGN},
        {"(", TOK_LPAREN},     {")", TOK_RPAREN},
        {"{", TOK_LBRACE},     {"}", TOK_RBRACE},
        {"[", TOK_LBRACKET},   {"]", TOK_RBRACKET},
        {";", TOK_SEMI},       {":", TOK_COLON},
        {",", TOK_COMMA},      {".", TOK_DOT},
        {"..", TOK_CONCAT},    {"...", TOK_VARARG}
    };
    size_t n = sizeof(ops) / sizeof(ops[0]);
    for (size_t i = 0; i < n; i++) {
        size_t count = 0;
        LiraToken *tokens = lex_ok(ops[i].src, &count);
        CHECK(count == 2);
        if (count == 2) {
            CHECK(tokens[0].type == ops[i].type);
            CHECK(tokens[0].length == strlen(ops[i].src));
            CHECK(tokens[1].type == TOK_EOF);
        }
    }

    size_t count = 0;
    LiraToken *tokens = lex_ok("....", &count);
    CHECK(count == 3);
    if (count == 3) {
        CHECK(tokens[0].type == TOK_VARARG);
        CHECK(tokens[1].type == TOK_DOT);
        CHECK(tokens[2].type == TOK_EOF);
    }

    CHECK(strcmp(lira_token_type_symbol(TOK_IDIV), "//") == 0);
    CHECK(strcmp(lira_token_type_symbol(TOK_ASSIGN), "=") == 0);
    CHECK(strcmp(lira_token_type_name(TOK_EOF), "end of file") == 0);
    CHECK(strcmp(lira_token_type_name(TOK_IDENT), "identifier") == 0);
}

static void test_numbers(void) {
    static const struct {
        const char *src;
        double value;
    } numbers[] = {
        {"0", 0.0},
        {"42", 42.0},
        {"3.14", 3.14},
        {".5", 0.5},
        {"5.", 5.0},
        {"1e3", 1000.0},
        {"2.5e-1", 0.25},
        {"1E+2", 100.0},
        {"00012", 12.0},
        {"0xFF", 255.0},
        {"0X10", 16.0},
        {"0x1.8p1", 3.0},
        {"0x1.8", 1.5},
        {"0xA.8p0", 10.5},
        {"0xdeadBEEF", 3735928559.0},
        {"0x.8p1", 1.0},
        {"0x1p-2", 0.25},
        {"9007199254740991", 9007199254740991.0}
    };
    size_t n = sizeof(numbers) / sizeof(numbers[0]);
    for (size_t i = 0; i < n; i++) {
        size_t count = 0;
        LiraToken *tokens = lex_ok(numbers[i].src, &count);
        CHECK(count == 2);
        if (count == 2) {
            CHECK(tokens[0].type == TOK_NUMBER);
            double tolerance = 1e-12 * (fabs(numbers[i].value) + 1.0);
            CHECK(fabs(tokens[0].number - numbers[i].value) <= tolerance);
            if (fabs(tokens[0].number - numbers[i].value) > tolerance) {
                fprintf(stderr, "  number %s parsed as %.17g, expected %.17g\n",
                        numbers[i].src, tokens[0].number, numbers[i].value);
            }
        }
    }

    size_t count = 0;
    LiraToken *tokens = lex_ok("1..2", &count);
    CHECK(count == 4);
    if (count == 4) {
        CHECK(tokens[0].type == TOK_NUMBER && tokens[0].number == 1.0);
        CHECK(tokens[1].type == TOK_CONCAT);
        CHECK(tokens[2].type == TOK_NUMBER && tokens[2].number == 2.0);
        CHECK(tokens[3].type == TOK_EOF);
    }

    tokens = lex_ok("1...", &count);
    CHECK(count == 3);
    if (count == 3) {
        CHECK(tokens[0].type == TOK_NUMBER);
        CHECK(tokens[1].type == TOK_VARARG);
        CHECK(tokens[2].type == TOK_EOF);
    }
}

static void test_malformed_numbers(void) {
    expect_lex_error("1e", 1, 1, "malformed number");
    expect_lex_error("1e+", 1, 1, "malformed number");
    expect_lex_error("0x", 1, 1, "malformed number");
    expect_lex_error("0x1p", 1, 1, "malformed number");
    expect_lex_error("0x1p+", 1, 1, "malformed number");
    expect_lex_error("123abc", 1, 1, "malformed number");
    expect_lex_error("1.2.3", 1, 1, "malformed number");
    expect_lex_error("0xFFg", 1, 1, "malformed number");
    expect_lex_error("1_000", 1, 1, "malformed number");
    expect_lex_error("x = 1e", 1, 5, "malformed number");
}

static void test_strings(void) {
    expect_string_lit("\"hello\"", "hello", 5);
    expect_string_lit("'a b'", "a b", 3);
    expect_string_lit("''", "", 0);
    expect_string_lit("\"\"", "", 0);
    expect_string_lit("\"a\\nb\\t\\\\\\\"\\x41\\65\"", "a\nb\t\\\"AA", 8);
    expect_string_lit("\"\\u{416}\"", "\xD0\x96", 2);
    expect_string_lit("\"\\u{1F600}\"", "\xF0\x9F\x98\x80", 4);
    expect_string_lit("\"a\\z   \n  b\"", "ab", 2);
    expect_string_lit("\"a\\\nb\"", "a\nb", 3);
    expect_string_lit("\"a\\\r\nb\"", "a\nb", 3);
    expect_string_lit("\"\\0\"", "\0", 1);

    expect_string_lit("[[hello\nworld]]", "hello\nworld", 11);
    expect_string_lit("[[\nhello]]", "hello", 5);
    expect_string_lit("[[\r\nhello\r\nworld\r]]", "hello\nworld\n", 12);
    expect_string_lit("[=[a ]] b]=]", "a ]] b", 6);
    expect_string_lit("[==[x]=]y]==]", "x]=]y", 5);
    expect_string_lit("[[]]", "", 0);

    /* Line tracking after \z skips whitespace inside a string. */
    size_t count = 0;
    LiraToken *tokens = lex_ok("\"a\\z  \n b\" x", &count);
    CHECK(count == 3);
    if (count == 3) {
        CHECK(tokens[1].type == TOK_IDENT);
        CHECK(tokens[1].line == 2);
        CHECK(tokens[1].column == 5);
    }
}

static void test_string_errors(void) {
    expect_lex_error("\"abc", 1, 1, "unfinished string");
    expect_lex_error("\"abc\ndef\"", 1, 1, "unfinished string");
    expect_lex_error("\"a\\q\"", 1, 3, "invalid escape");
    expect_lex_error("\"\\x4\"", 1, 2, "hexadecimal");
    expect_lex_error("\"\\256\"", 1, 2, "too large");
    expect_lex_error("\"\\u{110000}\"", 1, 2, "too large");
    expect_lex_error("\"\\u{D800}\"", 1, 2, "surrogate");
    expect_lex_error("[[abc", 1, 1, "unfinished long string");
    expect_lex_error("[=[abc]]", 1, 1, "unfinished long string");
    expect_lex_error("--[[ abc", 1, 1, "unfinished long comment");
    expect_lex_error("--[=[ abc ]==]", 1, 1, "unfinished long comment");
}

static void test_positions(void) {
    const char *src = "local x = 42\nprint(\"hi\")";
    static const LiraTokenType expected_types[] = {
        TOK_LOCAL, TOK_IDENT, TOK_ASSIGN, TOK_NUMBER, TOK_IDENT,
        TOK_LPAREN, TOK_STRING, TOK_RPAREN, TOK_EOF
    };
    static const int expected_lines[] = {1, 1, 1, 1, 2, 2, 2, 2, 2};
    static const int expected_cols[] = {1, 7, 9, 11, 1, 6, 7, 11, 12};
    size_t count = 0;
    LiraToken *tokens = lex_ok(src, &count);
    CHECK(count == 9);
    if (count == 9) {
        for (size_t i = 0; i < count; i++) {
            CHECK(tokens[i].type == expected_types[i]);
            CHECK(tokens[i].line == expected_lines[i]);
            CHECK(tokens[i].column == expected_cols[i]);
            if (tokens[i].line != expected_lines[i] ||
                tokens[i].column != expected_cols[i]) {
                fprintf(stderr, "  token %zu at %d:%d, expected %d:%d\n", i,
                        tokens[i].line, tokens[i].column, expected_lines[i],
                        expected_cols[i]);
            }
        }
        CHECK(tokens[6].string_length == 2);
        CHECK(memcmp(tokens[6].string, "hi", 2) == 0);
    }

    const char *crlf = "local x\r\nlocal y\rlocal z\nlocal w";
    tokens = lex_ok(crlf, &count);
    CHECK(count == 9);
    if (count == 9) {
        CHECK(tokens[0].line == 1 && tokens[0].column == 1);
        CHECK(tokens[2].line == 2 && tokens[2].column == 1);
        CHECK(tokens[4].line == 3 && tokens[4].column == 1);
        CHECK(tokens[6].line == 4 && tokens[6].column == 1);
        CHECK(tokens[8].type == TOK_EOF);
    }
}

static void test_comments_and_specials(void) {
    const char *src =
        "local x -- one\n"
        "--[[ two\n"
        "three ]] local y\n"
        "--[==[ ]=] ]] ]==] z\n";
    size_t count = 0;
    LiraToken *tokens = lex_ok(src, &count);
    CHECK(count == 6);
    if (count == 6) {
        CHECK(tokens[0].type == TOK_LOCAL && tokens[0].line == 1 && tokens[0].column == 1);
        CHECK(tokens[1].type == TOK_IDENT && tokens[1].line == 1 && tokens[1].column == 7);
        CHECK(tokens[2].type == TOK_LOCAL && tokens[2].line == 3 && tokens[2].column == 10);
        CHECK(tokens[3].type == TOK_IDENT && tokens[3].line == 3 && tokens[3].column == 16);
        CHECK(tokens[4].type == TOK_IDENT && tokens[4].line == 4 && tokens[4].column == 20);
        CHECK(tokens[5].type == TOK_EOF && tokens[5].line == 5 && tokens[5].column == 1);
    }

    tokens = lex_ok("", &count);
    CHECK(count == 1);
    if (count == 1) {
        CHECK(tokens[0].type == TOK_EOF);
        CHECK(tokens[0].line == 1 && tokens[0].column == 1);
    }

    tokens = lex_ok("  -- only a comment", &count);
    CHECK(count == 1);
    tokens = lex_ok("--[not a long comment\nlocal", &count);
    CHECK(count == 2);
    if (count == 2) {
        CHECK(tokens[0].type == TOK_LOCAL && tokens[0].line == 2);
    }

    const char *shebang = "\xEF\xBB\xBF#!/usr/bin/env lira\nlocal x";
    tokens = lex_ok(shebang, &count);
    CHECK(count == 3);
    if (count == 3) {
        CHECK(tokens[0].type == TOK_LOCAL && tokens[0].line == 2 && tokens[0].column == 1);
        CHECK(tokens[1].type == TOK_IDENT && tokens[1].line == 2 && tokens[1].column == 7);
    }
}

static void test_other_errors(void) {
    expect_lex_error("local @ x", 1, 7, "unexpected character '@'");
    expect_lex_error("x = 1\n\x01", 2, 1, "unexpected byte 0x01");

    /* Bitwise operators are not part of the language. */
    expect_lex_error("a & b", 1, 3, "bitwise operators are not supported");
    expect_lex_error("a | b", 1, 3, "bitwise operators are not supported");
    expect_lex_error("~a", 1, 1, "bitwise operators are not supported");
    expect_lex_error("a << b", 1, 3, "bitwise operators are not supported");
    expect_lex_error("a >> b", 1, 3, "bitwise operators are not supported");
}

int main(void) {
    lira_arena_init(&arena);

    test_keywords();
    test_operators_and_punctuation();
    test_numbers();
    test_malformed_numbers();
    test_strings();
    test_string_errors();
    test_positions();
    test_comments_and_specials();
    test_other_errors();

    lira_arena_free(&arena);
    return test_summary("test_lexer");
}
