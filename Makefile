CC      ?= gcc
CFLAGS  := -std=c17 -Wall -Wextra -Werror -O2 -Iinclude

SRCS    := src/main.c src/allocator.c src/visualizer.c
LIBSRCS := src/allocator.c src/visualizer.c

.PHONY: all test clean

all: bin/heaplens

bin/heaplens: $(SRCS) include/heaplens.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRCS) -o $@

bin/test_heaplens: tests/test_heaplens.c $(LIBSRCS) include/heaplens.h
	@mkdir -p bin
	$(CC) $(CFLAGS) tests/test_heaplens.c $(LIBSRCS) -o $@

test: bin/heaplens bin/test_heaplens
	./bin/test_heaplens
	./bin/heaplens --no-color demo tcache > /dev/null
	./bin/heaplens --no-color demo coalesce > /dev/null
	@echo "[PASS] CLI demos verified"

clean:
	rm -rf bin
