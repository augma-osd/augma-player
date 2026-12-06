CC ?= cc
UNAME := $(shell uname -s)
PKGS = mpv glib-2.0 json-c libcurl
ifeq ($(UNAME),Darwin)
CFLAGS += -DMSG_NOSIGNAL=0
CFLAGS += -I../libaribtlv/include
LDLIBS += -framework Cocoa -framework OpenGL -framework QuartzCore -L../libaribtlv/build-split -L../tlvdemux/build -ltlvdemux -laribtlv -lc++ -Wl,-rpath,$(abspath ../libaribtlv/build-split) -Wl,-rpath,$(abspath ../tlvdemux/build)
SOURCES = $(filter-out src/render.c src/render_desktop.c,$(wildcard src/*.c)) $(wildcard src/common/*.c) src/render_macos.m src/mac_controls.m
all: build/augma-player build/augma-player-ui
else
PKGS += wayland-client wayland-egl egl glesv2 sdl2
CFLAGS += -I../libaribtlv/include
LDLIBS += -L../tlvdemux/build -L../tlvdemux/build/libaribtlv -ltlvdemux -laribtlv -lstdc++
SOURCES = $(wildcard src/*.c src/common/*.c)
PROTOCOLS = build/wlr-layer-shell-unstable-v1-protocol.c build/xdg-shell-protocol.c
RENDER_DEPS = $(PROTOCOLS) build/wlr-layer-shell-unstable-v1-client-protocol.h
all: build/augma-player build/augma-player-ui
endif
CFLAGS += -std=gnu11 -O2 -Wall -Wextra -Isrc -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lpthread -lm
ARCH = $(shell dpkg --print-architecture)
HEADERS = $(wildcard src/*.h src/common/*.h)
WAYLAND_PROTOCOLS = $(shell pkg-config --variable=pkgdatadir wayland-protocols)

.PHONY: all deb clean
build:
	mkdir -p build
build/wlr-layer-shell-unstable-v1-client-protocol.h: protocol/wlr-layer-shell-unstable-v1.xml | build
	wayland-scanner client-header $< $@
build/wlr-layer-shell-unstable-v1-protocol.c: protocol/wlr-layer-shell-unstable-v1.xml | build
	wayland-scanner private-code $< $@
build/xdg-shell-protocol.c: | build
	wayland-scanner private-code $(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@
build/recorded_tlv.o: src/recorded_tlv.cpp src/recorded_tlv.h | build
	$(CXX) -std=c++20 -O2 -I../libaribtlv/include -I../tlvdemux/include -c $< -o $@
build/augma-player: $(SOURCES) $(HEADERS) $(RENDER_DEPS) build/recorded_tlv.o | build
	$(CC) $(CFLAGS) $(SOURCES) $(PROTOCOLS) build/recorded_tlv.o -o $@ $(LDLIBS)
UI_SOURCES = $(filter-out ui/transport_windows.cpp,$(wildcard ui/*.cpp))
build/augma-player-ui: $(UI_SOURCES) $(wildcard ui/*.h) | build
	$(CXX) -std=c++17 -O2 $(shell fltk-config --cxxflags) $(UI_SOURCES) -o $@ $(shell fltk-config --ldflags)
build/augma-player-launcher: ui/mac_launcher.mm ui/transport_unix.cpp ui/transport.h | build
	$(CXX) -std=c++17 -fobjc-arc ui/mac_launcher.mm ui/transport_unix.cpp -framework Cocoa -o $@
app: build/augma-player build/augma-player-launcher ui/MainMenu.xib
	python3 tools/bundle-macos.py
deb: all tlv-deb
	mkdir -p build/deb/DEBIAN build/deb/usr/bin dist
	mkdir -p build/deb/usr/share/applications build/deb/usr/share/mime/packages
	cp packaging/augma-player.desktop build/deb/usr/share/applications/
	cp packaging/augma-player.xml build/deb/usr/share/mime/packages/
	sed 's/@ARCH@/$(ARCH)/' packaging/control > build/deb/DEBIAN/control
	cp build/augma-player build/deb/usr/bin/augma-player
	cp build/augma-player-ui build/deb/usr/bin/augma-player-ui
	dpkg-deb --build --root-owner-group build/deb dist/augma-player_0.1.0_$(ARCH).deb
tlv-deb:
	mkdir -p build/tlv-deb/DEBIAN dist
	DESTDIR=$(CURDIR)/build/tlv-deb cmake --install ../tlvdemux/build
	sed 's/@ARCH@/$(ARCH)/' packaging/tlv-control > build/tlv-deb/DEBIAN/control
	dpkg-deb --build --root-owner-group build/tlv-deb dist/augma-tlv-runtime_0.1.0_$(ARCH).deb
clean:
	rm -rf build
