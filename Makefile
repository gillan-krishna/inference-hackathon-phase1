MAKEFLAGS += -j4

CC ?= gcc
CFLAGS := -std=c17 -Wall -Wextra -Wpedantic -Werror -Wconversion -Wsign-conversion \
	-Wshadow -Wcast-qual -Wcast-align=strict -Wformat=2 -Wundef -Wvla \
	-Wdouble-promotion -Wnull-dereference -Wimplicit-fallthrough -Wswitch-enum \
	-Wunused -Wuninitialized -Wpointer-arith -Wwrite-strings \
	-Wstack-usage=262144 -Wstrict-prototypes -Wmissing-prototypes \
	-Wold-style-definition
CPPFLAGS := -Iinclude -D_GNU_SOURCE
SRCS := $(sort $(wildcard src/*.c))

.PHONY: all release release-prof release-gprof sanitize tsan analyze debug clean

all: release

release:
	mkdir -p build
	$(CC) -O3 -static $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server

release-prof:
	mkdir -p build
	$(CC) -O3 -g -fno-omit-frame-pointer -static $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-prof

release-gprof:
	mkdir -p build
	$(CC) -O2 -g -pg -fno-omit-frame-pointer $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-gprof

sanitize:
	mkdir -p build
	$(CC) -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-asan

tsan:
	mkdir -p build
	$(CC) -O1 -g -fno-omit-frame-pointer -fsanitize=thread -fno-sanitize-recover=all $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-tsan

analyze:
	$(CC) -fanalyzer -fsyntax-only $(CFLAGS) $(CPPFLAGS) $(SRCS)

debug:
	mkdir -p build
	$(CC) -O0 -g $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-debug

clean:
	rm -rf build
