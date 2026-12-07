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

.PHONY: all release debug clean

all: release

release:
	mkdir -p build
	$(CC) -O3 -static $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server

debug:
	mkdir -p build
	$(CC) -O0 -g $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-debug

clean:
	rm -rf build
