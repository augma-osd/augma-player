CC ?= cc
UNAME := $(shell uname -s)
PREFIX ?= /usr
DTV_ROOT ?= $(abspath ../../dtv)
AUGMA_PROTOCOL_DIR ?= $(abspath ../augma-protocol)
PKGS = mpv libcurl
HAVE_AUGMA_PROTOCOL_PC := $(shell pkg-config --exists augma-protocol && echo 1)
ifeq ($(HAVE_AUGMA_PROTOCOL_PC),1)
PROTO_CFLAGS := $(shell pkg-config --cflags augma-protocol)
PROTO_LIBS := $(shell pkg-config --libs augma-protocol)
PROTO_CTL_OBJS :=
PROTO_OBJS :=
else
PROTO_CFLAGS := -I$(AUGMA_PROTOCOL_DIR)/include
PROTO_LIBS :=
PROTO_CTL_OBJS := build/augma-protocol-ctl.o
PROTO_OBJS := build/augma-protocol-ctl.o build/augma-protocol-feed.o
endif
ifeq ($(UNAME),Darwin)
PROTO_DEFS := -D_DARWIN_C_SOURCE
CFLAGS += -DMSG_NOSIGNAL=0
CFLAGS += -I$(DTV_ROOT)/libaribtlv/include
LDLIBS += -framework Cocoa -framework OpenGL -framework QuartzCore -L$(DTV_ROOT)/libaribtlv/build-split -L$(DTV_ROOT)/tlvdemux/build -ltlvdemux -laribtlv -lc++ -Wl,-rpath,$(abspath $(DTV_ROOT)/libaribtlv/build-split) -Wl,-rpath,$(abspath $(DTV_ROOT)/tlvdemux/build)
SOURCES = $(filter-out src/render.c src/render_desktop.c,$(wildcard src/*.c)) src/render_macos.m src/mac_controls.m
all: build/augma-player build/augma-player-ui
else
PROTO_DEFS := -D_POSIX_C_SOURCE=200809L
PKGS += wayland-client wayland-egl egl glesv2 sdl2
CFLAGS += -I$(DTV_ROOT)/libaribtlv/include
LDLIBS += -L$(DTV_ROOT)/tlvdemux/build -L$(DTV_ROOT)/tlvdemux/build/libaribtlv -ltlvdemux -laribtlv -lstdc++
SOURCES = $(wildcard src/*.c)
PROTOCOLS = build/wlr-layer-shell-unstable-v1-protocol.c build/xdg-shell-protocol.c
RENDER_DEPS = $(PROTOCOLS) build/wlr-layer-shell-unstable-v1-client-protocol.h
all: build/augma-player build/augma-player-ui
endif
CFLAGS += -std=gnu11 -O2 -Wall -Wextra -Isrc -Ibuild $(PROTO_CFLAGS) $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(PROTO_LIBS) $(shell pkg-config --libs $(PKGS)) -lpthread -lm
ARCH = $(shell dpkg --print-architecture)
HEADERS = $(wildcard src/*.h)
WAYLAND_PROTOCOLS = $(shell pkg-config --variable=pkgdatadir wayland-protocols)

.PHONY: all install deb clean
build:
	mkdir -p build
build/augma-protocol-ctl.o: $(AUGMA_PROTOCOL_DIR)/src/ctl.c | build
	$(CC) -std=c11 -O2 -Wall -Wextra $(PROTO_DEFS) -I$(AUGMA_PROTOCOL_DIR)/include -c $< -o $@
build/augma-protocol-feed.o: $(AUGMA_PROTOCOL_DIR)/src/feed.c | build
	$(CC) -std=c11 -O2 -Wall -Wextra $(PROTO_DEFS) -I$(AUGMA_PROTOCOL_DIR)/include -c $< -o $@
build/wlr-layer-shell-unstable-v1-client-protocol.h: protocol/wlr-layer-shell-unstable-v1.xml | build
	wayland-scanner client-header $< $@
build/wlr-layer-shell-unstable-v1-protocol.c: protocol/wlr-layer-shell-unstable-v1.xml | build
	wayland-scanner private-code $< $@
build/xdg-shell-protocol.c: | build
	wayland-scanner private-code $(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@
build/recorded_tlv.o: src/recorded_tlv.cpp src/recorded_tlv.h | build
	$(CXX) -std=c++20 -O2 -I$(DTV_ROOT)/libaribtlv/include -I$(DTV_ROOT)/tlvdemux/include -c $< -o $@
build/augma-player: $(SOURCES) $(HEADERS) $(RENDER_DEPS) $(PROTO_OBJS) build/recorded_tlv.o | build
	$(CC) $(CFLAGS) $(SOURCES) $(PROTOCOLS) $(PROTO_OBJS) build/recorded_tlv.o -o $@ $(LDLIBS)
UI_SOURCES = $(filter-out ui/transport_windows.cpp,$(wildcard ui/*.cpp))
build/augma-player-ui: $(UI_SOURCES) $(wildcard ui/*.h) $(PROTO_CTL_OBJS) | build
	$(CXX) -std=c++17 -O2 $(PROTO_CFLAGS) $(shell fltk-config --cxxflags) $(UI_SOURCES) $(PROTO_CTL_OBJS) -o $@ $(PROTO_LIBS) $(shell fltk-config --ldflags)
build/augma-player-launcher: ui/mac_launcher.mm ui/transport_unix.cpp ui/transport.h $(PROTO_CTL_OBJS) | build
	$(CXX) -std=c++17 -fobjc-arc $(PROTO_CFLAGS) ui/mac_launcher.mm ui/transport_unix.cpp $(PROTO_CTL_OBJS) -framework Cocoa $(PROTO_LIBS) -o $@
app: build/augma-player build/augma-player-launcher ui/MainMenu.xib
	python3 tools/bundle-macos.py
install: all
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications $(DESTDIR)$(PREFIX)/share/mime/packages
	install -m 755 build/augma-player $(DESTDIR)$(PREFIX)/bin/augma-player
	install -m 755 build/augma-player-ui $(DESTDIR)$(PREFIX)/bin/augma-player-ui
	install -m 644 packaging/augma-player.desktop $(DESTDIR)$(PREFIX)/share/applications/augma-player.desktop
	install -m 644 packaging/augma-player.xml $(DESTDIR)$(PREFIX)/share/mime/packages/augma-player.xml
deb: all tlv-deb
	mkdir -p build/deb/DEBIAN dist
	DESTDIR=$(CURDIR)/build/deb PREFIX=/usr $(MAKE) install
	sed 's/@ARCH@/$(ARCH)/' packaging/control > build/deb/DEBIAN/control
	dpkg-deb --build --root-owner-group build/deb dist/augma-player_0.1.0_$(ARCH).deb
tlv-deb:
	mkdir -p build/tlv-deb/DEBIAN dist
	DESTDIR=$(CURDIR)/build/tlv-deb cmake --install $(DTV_ROOT)/tlvdemux/build
	sed 's/@ARCH@/$(ARCH)/' packaging/tlv-control > build/tlv-deb/DEBIAN/control
	dpkg-deb --build --root-owner-group build/tlv-deb dist/augma-tlv-runtime_0.1.0_$(ARCH).deb
clean:
	rm -rf build
