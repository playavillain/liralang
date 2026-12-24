#include "error.h"

#include <stdarg.h>
#include <stdio.h>

void lira_error_clear(LiraError *error) {
    if (!error) {
        return;
    }
    error->line = 0;
    error->column = 0;
    error->message[0] = '\0';
    error->source[0] = '\0';
}

void lira_error_set(LiraError *error, int line, int column, const char *fmt, ...) {
    va_list args;
    if (!error) {
        return;
    }
    error->source[0] = '\0';
    error->line = line;
    error->column = column;
    va_start(args, fmt);
    vsnprintf(error->message, sizeof(error->message), fmt, args);
    va_end(args);
    error->message[sizeof(error->message) - 1] = '\0';
}
