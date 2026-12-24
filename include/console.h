#ifndef LIRA_CONSOLE_H
#define LIRA_CONSOLE_H

#include <stddef.h>

/* Makes the Windows console show UTF-8; does nothing elsewhere. */
void lira_console_init(void);

/* Reads a line typed in the Windows console as UTF-8 into buffer (without the
 * newline). Returns the length, or -1 when stdin is not a console and the
 * caller should read it as a byte stream. -2 means end of input. */
long lira_console_read_line(char *buffer, size_t size);

/* ---- real-time input and time -------------------------------------------- */

/* Longest key name or UTF-8 character, including the NUL. */
#define LIRA_KEY_MAX 16

/* Reads one pressed key without waiting. Writes a UTF-8 character or a name
 * ("up", "enter", "f1", "ctrl+a") into key and returns its length, or 0 when
 * nothing was pressed. On a POSIX terminal the first call turns line editing
 * and echo off until lira_console_restore() or exit. */
size_t lira_console_read_key(char key[LIRA_KEY_MAX]);
/* Gives the terminal its line editing back; call before reading a line. */
void lira_console_restore(void);

void lira_sleep_ms(double ms);
/* Milliseconds from a monotonic clock with an arbitrary origin. */
double lira_ticks_ms(void);

#endif
