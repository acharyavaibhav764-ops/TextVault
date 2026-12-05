CC := gcc
CPPFLAGS := -I. -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -MMD -MP
CFLAGS_COMMON := -std=c11 -Wall -Wextra -Wpedantic -Werror=implicit-function-declaration -pthread
LDLIBS_CORE := -pthread -lcrypto

REL_DIR := build/release
SAN_DIR := build/sanitize
TSAN_DIR := build/tsan

CFLAGS_REL := $(CFLAGS_COMMON) -O2
LDFLAGS_REL := -pthread

CFLAGS_SAN := $(CFLAGS_COMMON) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS_SAN := -pthread -fsanitize=address,undefined

CFLAGS_TSAN := $(CFLAGS_COMMON) -g -O1 -fsanitize=thread -fno-omit-frame-pointer
LDFLAGS_TSAN := -pthread -fsanitize=thread

CORE_SRCS := \
	$(wildcard dsa/*.c) \
	$(wildcard os/*.c) \
	$(wildcard engine.c)

APP_SRCS := main.c frontend/server.c

HTTP_CFLAGS := $(shell pkg-config --cflags libmicrohttpd libcjson 2>/dev/null)
HTTP_LIBS := $(shell pkg-config --libs libmicrohttpd libcjson 2>/dev/null)

TEST_SRCS := \
	tests/test_main.c \
	$(wildcard tests/test_dsa.c) \
	$(wildcard tests/test_storage.c) \
	$(wildcard tests/test_engine.c) \
	$(wildcard tests/test_parallel.c) \
	$(wildcard tests/test_recovery.c)

BENCH_SRCS := \
	bench/benchmark.c \
	bench/dataset.c

REL_CORE_OBJS := $(patsubst %.c,$(REL_DIR)/%.o,$(CORE_SRCS))
REL_APP_OBJS := $(patsubst %.c,$(REL_DIR)/%.o,$(APP_SRCS))
REL_TEST_OBJS := $(patsubst %.c,$(REL_DIR)/%.o,$(TEST_SRCS))
REL_BENCH_OBJS := $(patsubst %.c,$(REL_DIR)/%.o,$(BENCH_SRCS))

SAN_CORE_OBJS := $(patsubst %.c,$(SAN_DIR)/%.o,$(CORE_SRCS))
SAN_TEST_OBJS := $(patsubst %.c,$(SAN_DIR)/%.o,$(TEST_SRCS))

TSAN_CORE_OBJS := $(patsubst %.c,$(TSAN_DIR)/%.o,$(CORE_SRCS))
TSAN_TEST_OBJS := $(patsubst %.c,$(TSAN_DIR)/%.o,$(TEST_SRCS))

.PHONY: all test sanitize tsan bench clean check-deps

all: $(REL_DIR)/textvault

check-deps:
	@command -v pkg-config >/dev/null 2>&1 || { echo "Missing pkg-config"; exit 1; }
	@pkg-config --exists libcrypto || { echo "Missing libssl-dev (libcrypto)"; exit 1; }
	@pkg-config --exists libmicrohttpd || { echo "Missing libmicrohttpd-dev"; exit 1; }
	@pkg-config --exists libcjson || { echo "Missing libcjson-dev"; exit 1; }

$(REL_DIR)/frontend/%.o: frontend/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_REL) $(HTTP_CFLAGS) -c $< -o $@

$(REL_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_REL) -c $< -o $@

$(SAN_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_SAN) -c $< -o $@

$(TSAN_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_TSAN) -c $< -o $@

$(REL_DIR)/textvault: $(REL_CORE_OBJS) $(REL_APP_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS_REL) $^ $(LDLIBS_CORE) $(HTTP_LIBS) -o $@

$(REL_DIR)/test_runner: $(REL_CORE_OBJS) $(REL_TEST_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS_REL) $^ $(LDLIBS_CORE) -o $@

$(SAN_DIR)/test_runner: $(SAN_CORE_OBJS) $(SAN_TEST_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS_SAN) $^ $(LDLIBS_CORE) -o $@

$(TSAN_DIR)/test_runner: $(TSAN_CORE_OBJS) $(TSAN_TEST_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS_TSAN) $^ $(LDLIBS_CORE) -o $@

test: $(REL_DIR)/test_runner
	./$(REL_DIR)/test_runner

sanitize: $(SAN_DIR)/test_runner
	./$(SAN_DIR)/test_runner

tsan: $(TSAN_DIR)/test_runner
	./$(TSAN_DIR)/test_runner

$(REL_DIR)/bench_runner: $(REL_CORE_OBJS) $(REL_BENCH_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS_REL) $^ $(LDLIBS_CORE) -o $@

bench: $(REL_DIR)/bench_runner
	./$(REL_DIR)/bench_runner

clean:
	rm -rf build

-include $(REL_CORE_OBJS:.o=.d) $(REL_APP_OBJS:.o=.d) $(REL_TEST_OBJS:.o=.d) $(REL_BENCH_OBJS:.o=.d)
-include $(SAN_CORE_OBJS:.o=.d) $(SAN_TEST_OBJS:.o=.d)
-include $(TSAN_CORE_OBJS:.o=.d) $(TSAN_TEST_OBJS:.o=.d)
