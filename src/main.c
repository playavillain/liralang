#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "ast.h"
#include "console.h"
#include "interp.h"
#include "jit.h"
#include "lexer.h"
#include "parser.h"

#define LIRA_VERSION "0.7.0"

static void print_usage(FILE *out) {
    fputs("Lira " LIRA_VERSION "\n"
          "Usage: lira [options] <file>\n"
          "       lira [options] -e <code>\n"
          "\n"
          "Runs the script by default.\n"
          "\n"
          "Options:\n"
          "  --tree         run with the tree-walking interpreter, not the VM\n"
          "  --no-jit       run on the VM without native code\n"
          "  --jit-stats    after the run, report how much was compiled\n"
          "  --dump-ast     print the syntax tree instead of executing\n"
          "  --tokens       print the token stream (combine with --dump-ast)\n"
          "  -e <code>      use source text given on the command line\n"
          "  -h, --help     show this help\n"
          "  --version      show version\n"
          "\n"
          "Use '-' as the file name to read source from standard input.\n",
          out);
}

static char *read_stream(FILE *stream, size_t *out_length) {
    size_t capacity = 4096u;
    size_t length = 0;
    char *buffer = (char *)malloc(capacity);
    if (!buffer) {
        return NULL;
    }
    for (;;) {
        if (length + 4096u + 1u > capacity) {
            size_t next = capacity * 2u;
            char *grown = (char *)realloc(buffer, next);
            if (!grown) {
                free(buffer);
                return NULL;
            }
            buffer = grown;
            capacity = next;
        }
        size_t n = fread(buffer + length, 1u, 4096u, stream);
        length += n;
        if (n < 4096u) {
            if (ferror(stream)) {
                free(buffer);
                return NULL;
            }
            break;
        }
    }
    buffer[length] = '\0';
    if (out_length) {
        *out_length = length;
    }
    return buffer;
}

static char *read_file(const char *path, size_t *out_length) {
    FILE *file;
    char *buffer;
    if (strcmp(path, "-") == 0) {
        return read_stream(stdin, out_length);
    }
    file = fopen(path, "rb");
    if (!file) {
        return NULL;
    }
    buffer = read_stream(file, out_length);
    fclose(file);
    return buffer;
}

static void print_escaped(FILE *out, const char *data, size_t length) {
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
}

static void print_tokens(const LiraToken *tokens, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const LiraToken *token = &tokens[i];
        printf("%4d:%-3d %-10s", token->line, token->column,
               lira_token_type_name(token->type));
        if (token->type == TOK_STRING) {
            fputs(" \"", stdout);
            print_escaped(stdout, token->string, token->string_length);
            fputc('"', stdout);
        } else if (token->type != TOK_EOF) {
            fputc(' ', stdout);
            fwrite(token->start, 1u, token->length, stdout);
        }
        fputc('\n', stdout);
    }
}

static void report_error(const char *source_name, const LiraError *error) {
    if (error->source[0]) {
        source_name = error->source; /* raised inside a module */
    }
    if (error->line > 0) {
        fprintf(stderr, "%s:%d:%d: error: %s\n", source_name, error->line,
                error->column, error->message);
    } else {
        fprintf(stderr, "%s: error: %s\n", source_name, error->message);
    }
}

int main(int argc, char **argv) {
    lira_console_init();
    int show_tokens = 0;
    int show_ast = 0;
    LiraExecMode mode = LIRA_EXEC_VM;
    int jit = 1;
    int jit_stats = 0;
    const char *file_path = NULL;
    const char *inline_code = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(stdout);
            return 0;
        }
        if (strcmp(arg, "--version") == 0) {
            printf("lira %s\n", LIRA_VERSION);
            return 0;
        }
        if (strcmp(arg, "--tree") == 0) {
            mode = LIRA_EXEC_TREE;
            continue;
        }
        if (strcmp(arg, "--no-jit") == 0) {
            jit = 0;
            continue;
        }
        if (strcmp(arg, "--jit-stats") == 0) {
            jit_stats = 1;
            continue;
        }
        if (strcmp(arg, "--tokens") == 0) {
            show_tokens = 1;
            continue;
        }
        if (strcmp(arg, "--dump-ast") == 0) {
            show_ast = 1;
            continue;
        }
        if (strcmp(arg, "-e") == 0) {
            if (i + 1 >= argc) {
                fputs("lira: option '-e' requires an argument\n", stderr);
                return 2;
            }
            if (inline_code || file_path) {
                fputs("lira: more than one source given\n", stderr);
                return 2;
            }
            inline_code = argv[++i];
            continue;
        }
        if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "lira: unknown option '%s'\n", arg);
            print_usage(stderr);
            return 2;
        }
        if (inline_code || file_path) {
            fputs("lira: more than one source given\n", stderr);
            return 2;
        }
        file_path = arg;
    }

    if (!inline_code && !file_path) {
        fputs("lira: no input file\n", stderr);
        print_usage(stderr);
        return 2;
    }
    /* No debug flag means execute. --tokens/--dump-ast select dump modes. */

    LiraArena arena;
    lira_arena_init(&arena);

    const char *source_name = inline_code ? "<command>" : file_path;
    char *owned_source = NULL;
    const char *source = NULL;
    if (inline_code) {
        source = lira_arena_strdup(&arena, inline_code);
    } else {
        size_t source_length = 0;
        owned_source = read_file(file_path, &source_length);
        if (!owned_source) {
            fprintf(stderr, "lira: cannot read '%s'\n", file_path);
            lira_arena_free(&arena);
            return 2;
        }
        /* The lexer works on NUL-terminated text: an embedded NUL byte would
         * silently truncate the script, so reject it explicitly. */
        if (strlen(owned_source) != source_length) {
            fprintf(stderr, "lira: '%s' contains a NUL byte\n", file_path);
            free(owned_source);
            lira_arena_free(&arena);
            return 2;
        }
        source = owned_source;
        if (strcmp(file_path, "-") == 0) {
            source_name = "<stdin>";
        }
    }

    LiraError error;
    lira_error_clear(&error);
    LiraToken *tokens = NULL;
    size_t token_count = 0;
    int exit_code = 0;

    if (!lira_lex_all(source, source_name, &arena, &tokens, &token_count,
                      &error)) {
        report_error(source_name, &error);
        exit_code = 1;
    } else {
        int execute = !show_tokens && !show_ast;
        if (show_tokens) {
            print_tokens(tokens, token_count);
        }
        if (show_ast || execute) {
            LiraBlock *chunk = lira_parse_tokens(tokens, token_count, source_name,
                                                 &arena, &error);
            if (!chunk) {
                report_error(source_name, &error);
                exit_code = 1;
            } else if (show_ast) {
                if (show_tokens) {
                    fputc('\n', stdout);
                }
                lira_ast_dump_chunk(chunk, stdout);
            } else {
                LiraInterpreter *interp = lira_interp_new(&arena, stdout);
                if (!interp) {
                    fputs("lira: out of memory\n", stderr);
                    exit_code = 2;
                } else {
                    lira_interp_set_mode(interp, mode);
                    if (file_path && strcmp(file_path, "-") != 0) {
                        lira_interp_set_script(interp, file_path);
                    }
                    lira_interp_set_jit(interp, jit, LIRA_JIT_THRESHOLD);
                    if (!lira_interp_run(interp, chunk, &error)) {
                        report_error(source_name, &error);
                        exit_code = 1;
                    }
                    if (jit_stats) {
                        fprintf(stderr, "jit: %lu function(s) compiled\n",
                                (unsigned long)lira_interp_jit_compiled(interp));
                    }
                    lira_interp_free(interp);
                }
            }
        }
    }

    free(owned_source);
    lira_arena_free(&arena);
    return exit_code;
}
