CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -s
PREFIX ?= /usr/local

all: voidx-tune

voidx-tune: src/voidx-tune.c
	$(CC) $(CFLAGS) $< -o $@

install: voidx-tune
	install -Dm755 voidx-tune $(DESTDIR)$(PREFIX)/bin/voidx-tune
	install -Dm644 systemd/voidx-tune.service $(DESTDIR)/etc/systemd/system/voidx-tune.service

clean:
	rm -f voidx-tune
