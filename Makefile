# Lira - Makefile (C99, portable GNU make / MinGW make)

ifeq ($(origin CC),default)
CC = gcc
endif

CFLAGS ?= -std=c99 -Wall -Wextra -Wpedantic -Werror -O2 -g
CPPFLAGS ?= -Iinclude
LDFLAGS ?=
LDLIBS ?= -lm

ifeq ($(OS),Windows_NT)
EXE := .exe
MKDIR = if not exist "$(subst /,\,$(1))" mkdir "$(subst /,\,$(1))"
RMDIR = if exist "$(subst /,\,$(1))" rmdir /S /Q "$(subst /,\,$(1))"
RUN = $(subst /,\,$(1))
else
EXE :=
# dlopen for ffi.load
LDLIBS += -ldl
MKDIR = mkdir -p "$(1)"
RMDIR = rm -rf "$(1)"
RUN = $(1)
endif

BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj
BIN_DIR := $(BUILD_DIR)/bin
LIRA := $(BIN_DIR)/lira$(EXE)

LIB_SRCS := src/arena.c src/error.c src/lexer.c src/ast.c src/parser.c src/value.c src/object.c src/gc.c src/interp.c src/compiler.c src/vm.c src/meta.c src/jit.c src/lib.c src/lib_buffer.c src/lib_ffi.c src/console.c
LIB_OBJS := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(LIB_SRCS))
MAIN_OBJ := $(OBJ_DIR)/main.o
HEADERS := $(wildcard include/*.h) $(wildcard src/*.h)

TEST_LEXER := $(BIN_DIR)/test_lexer$(EXE)
TEST_PARSER := $(BIN_DIR)/test_parser$(EXE)
TEST_INTERP := $(BIN_DIR)/test_interp$(EXE)
TEST_GC := $(BIN_DIR)/test_gc$(EXE)
TEST_CLI := $(BIN_DIR)/test_cli$(EXE)

BENCH := $(BIN_DIR)/bench$(EXE)

# A small shared library that the FFI tests call into.
ifeq ($(OS),Windows_NT)
FFI_PROBE := $(BIN_DIR)/ffiprobe.dll
PIC :=
else
FFI_PROBE := $(BIN_DIR)/ffiprobe.so
PIC := -fPIC
endif

.PHONY: all test bench clean

all: $(LIRA)

$(BIN_DIR) $(OBJ_DIR):
	@$(call MKDIR,$@)

$(OBJ_DIR)/%.o: src/%.c $(HEADERS) | $(OBJ_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(LIRA): $(LIB_OBJS) $(MAIN_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) $(LIB_OBJS) $(MAIN_OBJ) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_LEXER): tests/test_lexer.c $(LIB_SRCS) $(HEADERS) | $(BIN_DIR)
	$(CC) $(CPPFLAGS) -Itests $(CFLAGS) tests/test_lexer.c $(LIB_SRCS) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_PARSER): tests/test_parser.c $(LIB_SRCS) $(HEADERS) | $(BIN_DIR)
	$(CC) $(CPPFLAGS) -Itests $(CFLAGS) tests/test_parser.c $(LIB_SRCS) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_INTERP): tests/test_interp.c $(LIB_SRCS) $(HEADERS) | $(BIN_DIR)
	$(CC) $(CPPFLAGS) -Itests $(CFLAGS) tests/test_interp.c $(LIB_SRCS) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_GC): tests/test_gc.c $(LIB_SRCS) $(HEADERS) | $(BIN_DIR)
	$(CC) $(CPPFLAGS) -Itests $(CFLAGS) tests/test_gc.c $(LIB_SRCS) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_CLI): tests/test_cli.c $(HEADERS) $(LIRA) | $(BIN_DIR)
	$(CC) $(CPPFLAGS) -Itests $(CFLAGS) tests/test_cli.c -o $@ $(LDFLAGS)

$(FFI_PROBE): tests/ffi_probe.c | $(BIN_DIR)
	$(CC) $(CFLAGS) $(PIC) -fno-omit-frame-pointer -shared $< -o $@

test: $(LIRA) $(FFI_PROBE) $(TEST_LEXER) $(TEST_PARSER) $(TEST_INTERP) $(TEST_GC) $(TEST_CLI)
	@$(call RUN,$(TEST_LEXER))
	@$(call RUN,$(TEST_PARSER))
	@$(call RUN,$(TEST_INTERP))
	@$(call RUN,$(TEST_GC))
	@$(call RUN,$(TEST_CLI))
	@echo All tests passed.

$(BENCH): benchmarks/bench.c $(LIB_SRCS) $(HEADERS) | $(BIN_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) benchmarks/bench.c $(LIB_SRCS) -o $@ $(LDFLAGS) $(LDLIBS)

bench: $(BENCH)
	@$(call RUN,$(BENCH))

clean:
	@$(call RMDIR,$(BUILD_DIR))
