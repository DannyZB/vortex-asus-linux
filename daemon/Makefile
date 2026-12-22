# SPDX-License-Identifier: GPL-2.0-only
# vortexd + vortex (C11, libsystemd). make — build, make test — unit tests under ASan/UBSan,
# make asan — service and CLI with sanitizers (for a session-bus run), sudo make install — install.
CC ?= cc
PREFIX ?= /usr/local
DESTDIR ?=
SD_CFLAGS := $(shell pkg-config --cflags libsystemd)
SD_LIBS := $(shell pkg-config --libs libsystemd)

WARN := -Wall -Wextra -Werror -Wshadow -Wformat=2 -Wconversion -Wno-sign-conversion -Wstrict-prototypes \
	-Wmissing-prototypes -Wvla
HARDEN := -fstack-protector-strong -D_FORTIFY_SOURCE=3 -fPIE -fstack-clash-protection -fcf-protection
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -D_GNU_SOURCE $(WARN) $(SD_CFLAGS)
LDHARDEN := -pie -Wl,-z,relro,-z,now,-z,noexecstack
SAN := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

DAEMON_SRC := vortexd.c logic.c config.c hw.c

all: vortexd vortex

vortexd: $(DAEMON_SRC) logic.h config.h hw.h
	$(CC) $(CFLAGS) $(HARDEN) $(DAEMON_SRC) -o $@ $(LDHARDEN) $(SD_LIBS)

vortex: vortex.c
	$(CC) $(CFLAGS) $(HARDEN) vortex.c -o $@ $(LDHARDEN) $(SD_LIBS)

test_logic: test_logic.c logic.c config.c hw.c logic.h config.h hw.h ../kernel/vortex_control.h
	$(CC) -std=c11 -D_GNU_SOURCE $(WARN) $(SAN) test_logic.c logic.c config.c hw.c -o $@

test: test_logic
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1 ./test_logic

asan: $(DAEMON_SRC) vortex.c
	$(CC) -std=c11 -D_GNU_SOURCE $(WARN) $(SD_CFLAGS) $(SAN) $(DAEMON_SRC) -o vortexd-asan $(SD_LIBS)
	$(CC) -std=c11 -D_GNU_SOURCE $(WARN) $(SD_CFLAGS) $(SAN) vortex.c -o vortex-asan $(SD_LIBS)

install: all
	install -Dm755 vortexd $(DESTDIR)$(PREFIX)/bin/vortexd
	install -Dm755 vortex $(DESTDIR)$(PREFIX)/bin/vortex
	install -Dm644 vortexd.service $(DESTDIR)/etc/systemd/system/vortexd.service
	install -Dm644 org.vortex.Fan1.conf $(DESTDIR)/etc/dbus-1/system.d/org.vortex.Fan1.conf
	install -Dm644 org.vortex.fan.policy $(DESTDIR)/usr/share/polkit-1/actions/org.vortex.fan.policy
	install -dm755 $(DESTDIR)/etc/vortex
	test -e $(DESTDIR)/etc/vortex/vortexd.conf || install -m644 vortexd.conf $(DESTDIR)/etc/vortex/vortexd.conf

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/vortexd $(DESTDIR)$(PREFIX)/bin/vortex \
		$(DESTDIR)/etc/systemd/system/vortexd.service \
		$(DESTDIR)/etc/dbus-1/system.d/org.vortex.Fan1.conf \
		$(DESTDIR)/usr/share/polkit-1/actions/org.vortex.fan.policy

clean:
	rm -f vortexd vortex test_logic vortexd-asan vortex-asan

.PHONY: all test asan install uninstall clean
