CC ?= cc
CFLAGS ?= -O2 -g
WARN = -Wall -Wextra -Wformat=2 -Wshadow -Wstrict-prototypes -std=c11
CORE = gio-unix-2.0 json-glib-1.0
OS := $(shell uname -s)
BACKEND ?= gtk
PKG_CONFIG ?= pkg-config
EXE = haxbrowser
OBJ = build/$(BACKEND)
GUI = sqlite3
ifeq ($(BACKEND),cocoa)
EXE = haxbrowser-cocoa
PLATFORM = cocoa cocoa_pwa cocoa_content
FRAMEWORKS = -framework Cocoa -framework WebKit
else ifeq ($(BACKEND),gtk)
PLATFORM = browser gtk_view gtk_session gtk_pwa download extension commands
GUI += webkit2gtk-4.1
CPPFLAGS += -DHAX_GTK
ifeq ($(OS),Linux)
PLATFORM += passwords gtk_passwords linux_keyring
GUI += libsecret-1
CPPFLAGS += -DHAX_PASSWORDS
PKG_CONFIG := env PKG_CONFIG_PATH="$(PKG_CONFIG_PATH):$(HOME)/.local/lib/pkgconfig" $(PKG_CONFIG)
endif
ifeq ($(OS),Darwin)
# Allow the local Quartz engine to coexist with other WebKit installations.
QUARTZ_PC := $(wildcard $(HOME)/.local/opt/webkitgtk-quartz-*/lib/pkgconfig/webkit2gtk-4.1.pc)
QUARTZ_PREFIX ?= $(patsubst %/lib/pkgconfig/webkit2gtk-4.1.pc,%,$(lastword $(QUARTZ_PC)))
ifneq ($(QUARTZ_PREFIX),)
PKG_CONFIG := env PKG_CONFIG_PATH="$(QUARTZ_PREFIX)/lib/pkgconfig$(if $(PKG_CONFIG_PATH),:$(PKG_CONFIG_PATH))" $(PKG_CONFIG)
endif
PLATFORM += gtk_passwords
CPPFLAGS += -DBUILDING_GTK__
FRAMEWORKS += -framework Cocoa -Wl,-rpath,$(shell $(PKG_CONFIG) --variable=libdir webkit2gtk-4.1)
endif
else
$(error BACKEND must be cocoa or gtk)
endif
ifeq ($(OS),Darwin)
PLATFORM += macos_launcher passwords macos_keychain
CPPFLAGS += -DHAX_PASSWORDS
FRAMEWORKS += -framework Security
HELPER = hax-launch
PREFIX ?= $(HOME)/.local
APPDIR ?= $(HOME)/Applications
APPNAME = $(if $(filter cocoa,$(BACKEND)),Haxbrowser Cocoa,Haxbrowser)
APP = build/$(APPNAME).app
endif
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
DESKTOP_PROFILE ?= default
BINS = $(EXE) haxctl haxmcp $(HELPER)
all: $(BINS)

$(OBJ):
	mkdir -p $@
$(OBJ)/%.o: src/%.m | $(OBJ)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -fobjc-arc -fblocks $(shell $(PKG_CONFIG) --cflags $(CORE) $(GUI)) -MMD -MP -c $< -o $@
$(OBJ)/%.o: src/%.c | $(OBJ)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(shell $(PKG_CONFIG) --cflags $(CORE) $(GUI)) -MMD -MP -c $< -o $@
$(OBJ)/assets.c: assets/resources.xml assets/page.js assets/passwords.js assets/autolinks.js assets/autolinks.css assets/pwa.js assets/home.html assets/haxbrowser.svg assets/chrome.css assets/bindings.tsv assets/commands.tsv assets/config.py | $(OBJ)
	glib-compile-resources --sourcedir=assets --generate-source --target=$@ $<
$(OBJ)/assets.o: $(OBJ)/assets.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags gio-2.0) -c $< -o $@
$(EXE): $(addprefix $(OBJ)/,$(addsuffix .o,$(PLATFORM) platform actions pwa filters settings session library control protocol assets))
	$(CC) $(LDFLAGS) -o $@ $^ $(shell $(PKG_CONFIG) --libs $(CORE) $(GUI)) $(FRAMEWORKS) $(LDLIBS)
haxctl haxmcp: $(OBJ)/client.o $(OBJ)/protocol.o
	$(CC) $(LDFLAGS) -o $@ $^ $(shell $(PKG_CONFIG) --libs $(CORE)) $(LDLIBS)
ifeq ($(OS),Darwin)
hax-launch: macos/launcher.m
	$(CC) -O2 -fobjc-arc -framework Cocoa -o $@ $<
app: all
	mkdir -p "$(APP)/Contents/MacOS" "$(APP)/Contents/Resources"
	cp $(EXE) "$(APP)/Contents/MacOS/"
	cp hax-launch "$(APP)/Contents/MacOS/"
	cp macos/Info.plist "$(APP)/Contents/"
ifeq ($(BACKEND),gtk)
	plutil -replace CFBundleIdentifier -string com.kaclark.haxbrowser.quartz "$(APP)/Contents/Info.plist"
else
	plutil -replace CFBundleExecutable -string "$(EXE)" "$(APP)/Contents/Info.plist"
	plutil -replace CFBundleName -string "$(APPNAME)" "$(APP)/Contents/Info.plist"
endif
	sh macos/icon.sh "$(APP)/Contents/Resources/Haxbrowser.icns"
	codesign --force --sign - "$(APP)"
install: app
	install -d "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(APPDIR)"
	install -m755 $(BINS) "$(DESTDIR)$(BINDIR)/"
ifeq ($(BACKEND),gtk)
	ln -sfn haxbrowser "$(DESTDIR)$(BINDIR)/haxbrowser-quartz"
endif
	ditto "$(APP)" "$(DESTDIR)$(APPDIR)/$(APPNAME).app"
$(OBJ)/test-keychain: tests/keychain.m src/macos_keychain.m $(OBJ)/passwords.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -fobjc-arc -fblocks -Isrc -DHAX_TEST_KEYCHAIN \
		-Wno-deprecated-declarations $(shell $(PKG_CONFIG) --cflags $(CORE)) $^ \
		$(shell $(PKG_CONFIG) --libs $(CORE)) -framework Foundation -framework Security -o $@
test: app $(OBJ)/test-keychain
	$(OBJ)/test-keychain
	python3 tests/macos.py "$(APP)/Contents/MacOS/$(EXE)"
else
install: all
	install -d "$(DESTDIR)$(BINDIR)"
	install -m755 $(BINS) "$(DESTDIR)$(BINDIR)/"
	install -Dm644 assets/haxbrowser.svg "$(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/haxbrowser.svg"
	sed -e 's|@BINDIR@|$(BINDIR)|g' -e 's|@PROFILE@|$(DESKTOP_PROFILE)|g' assets/haxbrowser.desktop.in > $(OBJ)/haxbrowser.desktop
	install -Dm644 $(OBJ)/haxbrowser.desktop "$(DESTDIR)$(DATADIR)/applications/haxbrowser.desktop"
test: all
	python3 tests/integration.py
ifeq ($(OS),Linux)
	python3 tests/passwords.py
endif
endif
clean:
	rm -rf build haxbrowser haxbrowser-cocoa haxctl haxmcp hax-launch
-include $(OBJ)/*.d
.PHONY: all clean test install app $(EXE) haxctl haxmcp
