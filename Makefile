CC ?= cc
CFLAGS ?= -O2 -g
WARN = -Wall -Wextra -Wformat=2 -Wshadow -Wstrict-prototypes -std=c11
CORE = gio-unix-2.0 json-glib-1.0
GUI = webkit2gtk-4.1 sqlite3
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
DESKTOP_PROFILE ?= default
BINS = haxbrowser haxctl haxmcp
all: $(BINS)

build:
	mkdir -p $@
build/%.o: src/%.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(shell pkg-config --cflags $(CORE) $(GUI)) -MMD -MP -c $< -o $@
build/assets.c: assets/resources.xml assets/page.js assets/autolinks.js assets/pwa.js assets/home.html assets/haxbrowser.svg assets/chrome.css assets/bindings.tsv assets/commands.tsv assets/config.py | build
	glib-compile-resources --sourcedir=assets --generate-source --target=$@ $<
build/assets.o: build/assets.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(shell pkg-config --cflags gio-2.0) -c $< -o $@
haxbrowser: build/browser.o build/pwa.o build/library.o build/download.o build/settings.o build/extension.o build/commands.o build/control.o build/protocol.o build/assets.o
	$(CC) $(LDFLAGS) -o $@ $^ $(shell pkg-config --libs $(CORE) $(GUI)) $(LDLIBS)
haxctl haxmcp: build/client.o build/protocol.o
	$(CC) $(LDFLAGS) -o $@ $^ $(shell pkg-config --libs $(CORE)) $(LDLIBS)
install: all
	install -d "$(DESTDIR)$(BINDIR)"
	install -m755 $(BINS) "$(DESTDIR)$(BINDIR)/"
	install -Dm644 assets/haxbrowser.svg "$(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/haxbrowser.svg"
	sed -e 's|@BINDIR@|$(BINDIR)|g' -e 's|@PROFILE@|$(DESKTOP_PROFILE)|g' assets/haxbrowser.desktop.in > build/haxbrowser.desktop
	install -Dm644 build/haxbrowser.desktop "$(DESTDIR)$(DATADIR)/applications/haxbrowser.desktop"
test: all
	python3 tests/integration.py
clean:
	rm -rf build $(BINS)
-include build/*.d
.PHONY: all clean test install
