# Headroom Makefile (GNU Make). Everything is built into build/.
#
#   make               daemon (build/headroomd), tools (build/<tool>) and tests
#   make test          build and run the C unit tests (tests/test_*.c), fail if any fails
#   make tsan          run what uses threads with ThreadSanitizer, which finds data races (Ch6)
#   make format        clang-format all C sources in place
#   make format-check  report sources that clang-format would change (changes nothing)
#   make clean         remove build/ and build-tsan/
#
# tests/perf_*.c are measurements. They are built with the rest but run by hand.
#
# Portable C11 for x86_64 and aarch64: no -march=native, no intrinsics (see CLAUDE.md).
# _GNU_SOURCE exposes the Linux parts of glibc: cpu_set_t, sched_setaffinity, SCHED_BATCH,
# syscall() and clock_nanosleep under -std=c11.

CC       := gcc
CSTD     := -std=c11
OPT      := -O2 -g
WARN     := -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes
CPPFLAGS := -D_GNU_SOURCE -Iinclude -Idaemon
CFLAGS   := $(CSTD) $(OPT) $(WARN) -pthread
LDFLAGS  := -pthread
DEPFLAGS  = -MMD -MP

BUILD := build

# All daemon modules except main.c go into a static library shared by the daemon and the tests.
LIB_SRCS  := $(filter-out daemon/main.c,$(wildcard daemon/*.c))
LIB_OBJS  := $(LIB_SRCS:%.c=$(BUILD)/%.o)
LIB       := $(BUILD)/libheadroom.a
DAEMON    := $(BUILD)/headroomd
TOOL_SRCS := $(wildcard tools/*.c)
TOOLS     := $(TOOL_SRCS:tools/%.c=$(BUILD)/%)
TEST_SRCS := $(wildcard tests/test_*.c)
TESTS     := $(TEST_SRCS:tests/%.c=$(BUILD)/tests/%)
PERF_SRCS := $(wildcard tests/perf_*.c)
PERFS     := $(PERF_SRCS:tests/%.c=$(BUILD)/tests/%)
C_FILES   := $(wildcard include/*.h daemon/*.c daemon/*.h tools/*.c tests/*.c tests/*.h)

.PHONY: all test tsan clean format format-check

all: $(DAEMON) $(TOOLS) $(TESTS) $(PERFS)

$(BUILD)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	@mkdir -p $(@D)
	$(AR) rcs $@ $^

$(DAEMON): $(BUILD)/daemon/main.o $(LIB)
	$(CC) $(LDFLAGS) $^ -o $@

$(TOOLS): $(BUILD)/%: $(BUILD)/tools/%.o $(LIB)
	$(CC) $(LDFLAGS) $^ -o $@

$(TESTS) $(PERFS): $(BUILD)/tests/%: $(BUILD)/tests/%.o $(LIB)
	$(CC) $(LDFLAGS) $^ -o $@

test: $(TESTS)
	@failed=0; \
	for t in $(TESTS); do ./$$t || failed=$$((failed + 1)); done; \
	if [ $$failed -eq 0 ]; then echo "make test: all $(words $(TESTS)) test program(s) passed"; \
	else echo "make test: $$failed test program(s) FAILED"; exit 1; fi

# Builds into build-tsan/. -O1 keeps the stacks in the reports readable. Random addresses are switched
# off (setarch -R), because the ThreadSanitizer of gcc 13 cannot cope with as many random bits as
# newer kernels use. To test the daemon as well, with all its threads:
#   HR_BUILD=build-tsan setarch -R .venv/bin/pytest tests/test_daemon.py
tsan:
	$(MAKE) BUILD=build-tsan OPT='-O1 -g -fsanitize=thread' LDFLAGS='-pthread -fsanitize=thread' all
	setarch -R build-tsan/tests/test_ringbuf

format:
	@command -v clang-format >/dev/null || { echo "clang-format not found: run scripts/install_deps.sh"; exit 1; }
	clang-format -i $(C_FILES)

format-check:
	@command -v clang-format >/dev/null || { echo "clang-format not found: run scripts/install_deps.sh"; exit 1; }
	clang-format --dry-run --Werror $(C_FILES)

clean:
	rm -rf $(BUILD) build-tsan

-include $(wildcard $(BUILD)/*/*.d)
