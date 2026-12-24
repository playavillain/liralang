/* Platform code for the console and clocks. */
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE /* nanosleep, sigaction under -std=c99 */
#endif

#include "console.h"

#include <string.h>

static size_t key_text(char key[LIRA_KEY_MAX], const char *text) {
    size_t n = strlen(text);
    memcpy(key, text, n + 1u);
    return n;
}

/* Names control characters; returns 0 for NUL. */
static size_t control_key(char key[LIRA_KEY_MAX], unsigned c) {
    char name[8] = "ctrl+a";
    switch (c) {
        case 0: return 0;
        case '\r':
        case '\n': return key_text(key, "enter");
        case '\t': return key_text(key, "tab");
        case 8:
        case 127: return key_text(key, "backspace");
        case 27: return key_text(key, "escape");
        default: break;
    }
    if (c <= 26) {
        name[5] = (char)('a' + c - 1);
        return key_text(key, name);
    }
    return 0;
}

#ifdef _WIN32
#include <conio.h>
#include <stdlib.h>
#include <windows.h>

static UINT old_output_page;

static void restore(void) { SetConsoleOutputCP(old_output_page); }

void lira_console_init(void) {
    old_output_page = GetConsoleOutputCP();
    if (old_output_page && SetConsoleOutputCP(CP_UTF8)) {
        atexit(restore);
    }
}

long lira_console_read_line(char *buffer, size_t size) {
    static wchar_t wide[4096];
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    DWORD count = 0;
    int length;
    if (!GetConsoleMode(input, &mode)) {
        return -1; /* redirected: already bytes */
    }
    if (!ReadConsoleW(input, wide, 4096, &count, NULL) || count == 0 ||
        wide[0] == 26) { /* Ctrl+Z */
        return -2;
    }
    while (count && (wide[count - 1] == L'\n' || wide[count - 1] == L'\r')) {
        count--;
    }
    if (count == 0) {
        return 0;
    }
    length = WideCharToMultiByte(CP_UTF8, 0, wide, (int)count, buffer,
                                 (int)size, NULL, NULL);
    return length > 0 ? length : -2;
}
static size_t utf16_key(char key[LIRA_KEY_MAX], const wchar_t *w, int n) {
    int length = WideCharToMultiByte(CP_UTF8, 0, w, n, key, LIRA_KEY_MAX - 1,
                                     NULL, NULL);
    if (length <= 0) {
        return 0;
    }
    key[length] = '\0';
    return (size_t)length;
}

/* Second code of the two that arrows and function keys produce. */
static const char *special_key(int code) {
    static const char *const f[] = {"f1", "f2", "f3", "f4", "f5",
                                    "f6", "f7", "f8", "f9", "f10"};
    switch (code) {
        case 72: return "up";
        case 80: return "down";
        case 75: return "left";
        case 77: return "right";
        case 71: return "home";
        case 79: return "end";
        case 73: return "pageup";
        case 81: return "pagedown";
        case 82: return "insert";
        case 83: return "delete";
        case 133: return "f11";
        case 134: return "f12";
        default: return code >= 59 && code <= 68 ? f[code - 59] : NULL;
    }
}

/* Redirected stdin: _kbhit() only watches the console, so read the handle. */
static size_t redirected_key(char key[LIRA_KEY_MAX]) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD available = 0;
    DWORD got = 0;
    unsigned char c;
    size_t n = 1;
    size_t i;
    if (GetFileType(input) == FILE_TYPE_PIPE &&
        (!PeekNamedPipe(input, NULL, 0, NULL, &available, NULL) ||
         available == 0)) {
        return 0;
    }
    if (!ReadFile(input, &c, 1, &got, NULL) || got != 1) {
        return 0;
    }
    if (c < 32 || c == 127) {
        return control_key(key, c);
    }
    key[0] = (char)c;
    if (c >= 0xC0) {
        n = c >= 0xF0 ? 4u : c >= 0xE0 ? 3u : 2u;
    }
    for (i = 1; i < n; i++) {
        if (!ReadFile(input, &key[i], 1, &got, NULL) || got != 1) {
            break;
        }
    }
    key[i] = '\0';
    return i;
}

size_t lira_console_read_key(char key[LIRA_KEY_MAX]) {
    wchar_t w[2];
    DWORD mode;
    /* Not _isatty(): a child process can inherit its "is a device" flag from
     * the parent even when stdin has since been redirected to a file. */
    if (!GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode)) {
        return redirected_key(key);
    }
    if (!_kbhit()) {
        return 0;
    }
    w[0] = (wchar_t)_getwch();
    /* 0 or 0xE0 starts a special key, unless 0xE0 is the letter itself. */
    if (w[0] == 0 || (w[0] == 0xE0 && _kbhit())) {
        const char *name = special_key(_getwch());
        return name ? key_text(key, name) : 0;
    }
    if (w[0] < 32 || w[0] == 127) {
        return control_key(key, w[0]);
    }
    if (w[0] >= 0xD800 && w[0] <= 0xDBFF) { /* surrogate pair */
        w[1] = (wchar_t)_getwch();
        return utf16_key(key, w, 2);
    }
    return utf16_key(key, w, 1);
}

void lira_console_restore(void) {}

/* Sleep() ticks every 15.6 ms unless a finer timer is requested; winmm is
 * loaded here so that the build needs no extra library. */
static void fine_timer(void) {
    static int done;
    typedef UINT(WINAPI * BeginPeriod)(UINT);
    HMODULE winmm;
    if (done) {
        return;
    }
    done = 1;
    winmm = LoadLibraryA("winmm.dll");
    if (winmm) {
        FARPROC found = GetProcAddress(winmm, "timeBeginPeriod");
        BeginPeriod begin;
        if (found) {
            memcpy(&begin, &found, sizeof begin);
            begin(1);
        }
    }
}

void lira_sleep_ms(double ms) {
    fine_timer();
    Sleep(ms > 0 ? (DWORD)ms : 0);
}

double lira_ticks_ms(void) {
    LARGE_INTEGER now, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)frequency.QuadPart;
}

#else
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static struct termios cooked;
static volatile sig_atomic_t raw;

void lira_console_init(void) {}

void lira_console_restore(void) {
    if (raw) {
        tcsetattr(STDIN_FILENO, TCSANOW, &cooked);
        raw = 0;
    }
}

/* Ctrl+C must not leave the user's shell without echo. */
static void restore_and_die(int sig) {
    lira_console_restore();
    signal(sig, SIG_DFL);
    raise(sig);
}

static void enter_raw(void) {
    static int installed;
    static const int signals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
    struct termios now;
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &now) != 0 ||
        !(now.c_lflag & (ICANON | ECHO))) {
        return;
    }
    cooked = now;
    if (!installed) {
        size_t i;
        installed = 1;
        atexit(lira_console_restore);
        for (i = 0; i < sizeof signals / sizeof signals[0]; i++) {
            void (*old)(int) = signal(signals[i], restore_and_die);
            if (old != SIG_DFL) {
                signal(signals[i], old);
            }
        }
    }
    now.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    now.c_cc[VMIN] = 1;
    now.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &now) == 0) {
        raw = 1;
    }
}

/* One byte, waiting at most `wait_ms`; -1 when there is none. */
static int read_byte(int wait_ms) {
    fd_set set;
    struct timeval timeout;
    unsigned char c;
    FD_ZERO(&set);
    FD_SET(STDIN_FILENO, &set);
    timeout.tv_sec = 0;
    timeout.tv_usec = wait_ms * 1000;
    if (select(STDIN_FILENO + 1, &set, NULL, NULL, &timeout) <= 0 ||
        read(STDIN_FILENO, &c, 1) != 1) {
        return -1;
    }
    return c;
}

/* Decodes what follows ESC: "[A", "OP", "[15~" and so on. */
static size_t escape_key(char key[LIRA_KEY_MAX]) {
    static const struct {
        const char *sequence;
        const char *name;
    } known[] = {
        {"[A", "up"},       {"[B", "down"},     {"[C", "right"},
        {"[D", "left"},     {"OA", "up"},       {"OB", "down"},
        {"OC", "right"},    {"OD", "left"},     {"[H", "home"},
        {"[F", "end"},      {"OH", "home"},     {"OF", "end"},
        {"[1~", "home"},    {"[4~", "end"},     {"[2~", "insert"},
        {"[3~", "delete"},  {"[5~", "pageup"},  {"[6~", "pagedown"},
        {"OP", "f1"},       {"OQ", "f2"},       {"OR", "f3"},
        {"OS", "f4"},       {"[15~", "f5"},     {"[17~", "f6"},
        {"[18~", "f7"},     {"[19~", "f8"},     {"[20~", "f9"},
        {"[21~", "f10"},    {"[23~", "f11"},    {"[24~", "f12"}};
    char sequence[16];
    size_t n = 0;
    size_t i;
    int c = read_byte(30);
    if (c < 0) {
        return key_text(key, "escape");
    }
    if (c != '[' && c != 'O') {
        char alt[8] = "alt+?";
        alt[4] = (char)c;
        return c > 32 && c < 127 ? key_text(key, alt)
                                 : key_text(key, "escape");
    }
    sequence[n++] = (char)c;
    while (n + 1u < sizeof sequence && (c = read_byte(30)) >= 0) {
        sequence[n++] = (char)c;
        if (c >= 0x40 && c <= 0x7E) { /* final byte */
            break;
        }
    }
    sequence[n] = '\0';
    for (i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (strcmp(sequence, known[i].sequence) == 0) {
            return key_text(key, known[i].name);
        }
    }
    return 0; /* an unknown sequence is swallowed whole */
}

size_t lira_console_read_key(char key[LIRA_KEY_MAX]) {
    size_t length = 1;
    size_t i;
    int c;
    enter_raw();
    c = read_byte(0);
    if (c < 0) {
        return 0;
    }
    if (c == 27) {
        return escape_key(key);
    }
    if (c < 32 || c == 127) {
        return control_key(key, (unsigned)c);
    }
    key[0] = (char)c;
    if (c >= 0xC0) {
        length = c >= 0xF0 ? 4u : c >= 0xE0 ? 3u : 2u;
    }
    for (i = 1; i < length; i++) {
        c = read_byte(30);
        if (c < 0) {
            break;
        }
        key[i] = (char)c;
    }
    key[i] = '\0';
    return i;
}

void lira_sleep_ms(double ms) {
    struct timespec left;
    if (!(ms > 0)) {
        ms = 0;
    }
    left.tv_sec = (time_t)(ms / 1000.0);
    left.tv_nsec = (long)((ms - (double)left.tv_sec * 1000.0) * 1e6);
    while (nanosleep(&left, &left) != 0 && errno == EINTR) {
    }
}

double lira_ticks_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6;
}

long lira_console_read_line(char *buffer, size_t size) {
    (void)buffer;
    (void)size;
    return -1;
}
#endif
