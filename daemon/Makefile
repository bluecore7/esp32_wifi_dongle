CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -Werror -I../proto
LDFLAGS ?=
PREFIX  ?= /usr/local

.PHONY: all clean install uninstall

all: esp32-attach

esp32-attach: esp32_attach.c ../proto/esp32_mux_proto.h
	$(CC) $(CFLAGS) -o $@ esp32_attach.c $(LDFLAGS)

install: esp32-attach
	install -d $(DESTDIR)$(PREFIX)/sbin
	install -m 0755 esp32-attach $(DESTDIR)$(PREFIX)/sbin/esp32-attach

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/sbin/esp32-attach

clean:
	rm -f esp32-attach
