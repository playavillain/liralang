#ifndef LIRA_ERROR_H
#define LIRA_ERROR_H

#define LIRA_ERR_MSG_MAX 256

typedef struct {
    int line;
    int column;
    char message[LIRA_ERR_MSG_MAX];
    char source[160]; /* module path; "" means the script being run */
} LiraError;

void lira_error_clear(LiraError *error);
void lira_error_set(LiraError *error, int line, int column, const char *fmt, ...);

#endif
