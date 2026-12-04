CC ?= cc
PKGS = mpv wayland-client wayland-egl egl glesv2 glib-2.0 json-c libcurl
CFLAGS += -std=gnu11 -O2 -Wall -Wextra -Isrc -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lpthread -lm
ARCH = $(shell dpkg --print-architecture)
SOURCES = $(wildcard src/*.c src/common/*.c)
HEADERS = $(wildcard src/*.h src/common/*.h)
PROTOCOLS = build/wlr-layer-shell-unstable-v1-protocol.c build/xdg-shell-protocol.c
WAYLAND_PROTOCOLS = $(shell pkg-config --variable=pkgdatadir wayland-protocols)

.PHONY: all deb clean
all: build/augma-player
build:
	mkdir -p build
build/wlr-layer-shell-unstable-v1-client-protocol.h: protocol/wlr-layer-shell-unstable-v1.xml | build
	wayland-scanner client-header $< $@
build/wlr-layer-shell-unstable-v1-protocol.c: protocol/wlr-layer-shell-unstable-v1.xml | build
	wayland-scanner private-code $< $@
build/xdg-shell-protocol.c: | build
	wayland-scanner private-code $(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@
build/augma-player: $(SOURCES) $(HEADERS) $(PROTOCOLS) build/wlr-layer-shell-unstable-v1-client-protocol.h
	$(CC) $(CFLAGS) $(SOURCES) $(PROTOCOLS) -o $@ $(LDLIBS)
deb: build/augma-player
	mkdir -p build/deb/DEBIAN build/deb/usr/bin dist
	sed 's/@ARCH@/$(ARCH)/' packaging/control > build/deb/DEBIAN/control
	cp build/augma-player build/deb/usr/bin/augma-player
	dpkg-deb --build --root-owner-group build/deb dist/augma-player_0.1.0_$(ARCH).deb
clean:
	rm -rf build
