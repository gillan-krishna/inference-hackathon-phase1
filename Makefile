CC ?= gcc
DEPS_PREFIX ?= /opt/deps
ARCH_FLAGS ?= -march=x86-64-v3

CFLAGS := -std=c17 -Wall -Wextra -Wpedantic -Werror -Wconversion -Wsign-conversion \
	-Wshadow -Wcast-qual -Wcast-align=strict -Wformat=2 -Wundef -Wvla \
	-Wdouble-promotion -Wnull-dereference -Wimplicit-fallthrough -Wswitch-enum \
	-Wunused -Wuninitialized -Wpointer-arith -Wwrite-strings \
	-Wstack-usage=262144 -Wstrict-prototypes -Wmissing-prototypes \
	-Wold-style-definition

CPPFLAGS := -Iinclude -I$(DEPS_PREFIX)/include -Ivendor/quic-headers/include -D_GNU_SOURCE
LDLIBS := -L$(DEPS_PREFIX)/lib -lngtcp2_crypto_wolfssl -lngtcp2 -lnghttp3 -lwolfssl -pthread -lm
SRCS := $(sort $(wildcard src/*.c))

.PHONY: all release release-prof release-trace release-qlog sanitize tsan analyze debug clean

all: release

release:
	mkdir -p build
	$(CC) -O3 $(ARCH_FLAGS) -DNDEBUG -flto=auto -ffunction-sections -fdata-sections -static $(CFLAGS) $(CPPFLAGS) $(SRCS) -Wl,--gc-sections -o build/server $(LDLIBS)

release-prof:
	mkdir -p build
	$(CC) -O3 $(ARCH_FLAGS) -g -fno-omit-frame-pointer $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-prof $(LDLIBS)

release-trace:
	mkdir -p build
	$(CC) -O3 $(ARCH_FLAGS) -g -fno-omit-frame-pointer -DPROFILE_TRACE $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-trace $(LDLIBS)

release-qlog:
	mkdir -p build
	$(CC) -O3 $(ARCH_FLAGS) -g -fno-omit-frame-pointer -DPROFILE_QLOG $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-qlog $(LDLIBS)

sanitize:
	mkdir -p build
	$(CC) -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-asan $(LDLIBS)

tsan:
	mkdir -p build
	$(CC) -O1 -g -fno-omit-frame-pointer -fsanitize=thread -fno-sanitize-recover=all $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-tsan $(LDLIBS)

analyze:
	$(CC) -fanalyzer -fsyntax-only $(CFLAGS) $(CPPFLAGS) $(SRCS)

debug:
	mkdir -p build
	$(CC) -O0 -g $(CFLAGS) $(CPPFLAGS) $(SRCS) -o build/server-debug $(LDLIBS)

clean:
	rm -rf build
