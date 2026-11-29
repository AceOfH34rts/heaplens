CC      ?= gcc
CFLAGS  := -std=c17 -Wall -Wextra -Werror -O2 -Iinclude
PREFIX  ?= /usr/local

SRCS    := src/main.c src/allocator.c src/visualizer.c
LIBSRCS := src/allocator.c src/visualizer.c

.PHONY: all test install clean

all: bin/heaplens

bin/heaplens: $(SRCS) include/heaplens.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRCS) -o $@

bin/test_heaplens: tests/test_heaplens.c $(LIBSRCS) include/heaplens.h
	@mkdir -p bin
	$(CC) $(CFLAGS) tests/test_heaplens.c $(LIBSRCS) -o $@

test: bin/heaplens bin/test_heaplens
	./bin/test_heaplens
	./bin/heaplens --version | grep -q "0.2.0"
	./bin/heaplens --no-color demo tcache > /dev/null
	./bin/heaplens --no-safe-linking --json demo tcache | grep -q '"safe_linking": false'
	./bin/heaplens --no-color demo coalesce > /dev/null
	@echo "[PASS] CLI & JSON telemetry verified"

install: bin/heaplens
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 0755 bin/heaplens $(DESTDIR)$(PREFIX)/bin/heaplens

clean:
	rm -rf bin
