CC = x86_64-w64-mingw32-gcc
CXX = x86_64-w64-mingw32-g++
CFLAGS = -std=c11 -O2 -Wall -Wextra $(shell pkg-config --cflags mpv)
FLTK_ROOT ?= ../build/windows-deps/mingw64
DTV_ROOT ?= $(abspath ../../../dtv)
AUGMA_PROTOCOL_DIR ?= $(abspath ../../augma-protocol)
MCFGTHREAD_DLL ?= $(firstword $(wildcard /nix/store/*-mcfgthread-x86_64-w64-mingw32-*/bin/libmcfgthread-2.dll))

all: ../dist/windows/augma-player.exe ../dist/windows/augma-player-ui.exe ../dist/windows/tlvdemux.exe ../dist/windows/register-openwith.ps1 ../dist/windows/augma-recorded-seek.lua ../dist/windows/libmcfgthread-2.dll

../dist/windows/libmcfgthread-2.dll: | ../dist/windows
	cp $(MCFGTHREAD_DLL) $@

../dist/windows/augma-recorded-seek.lua: augma-recorded-seek.lua | ../dist/windows
	cp $< $@

.PHONY: setup portable
PAYLOAD = augma-player-ui.exe augma-player.exe tlvdemux.exe augma-recorded-seek.lua SDL2.dll libmpv-2.dll libfltk-1.4.dll libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll libmcfgthread-2.dll vulkan-1.dll
setup: $(addprefix ../dist/windows/,$(PAYLOAD)) ../build/running-helper.exe
	makensis setup.nsi

../build/running-helper.exe: running.c
	$(CC) -O2 -municode -mwindows $< -o $@ -lshell32

portable: $(addprefix ../dist/windows/,$(PAYLOAD))
	cd ../dist/windows && zip -q -FS ../Augma-Player-Portable-x64.zip $(PAYLOAD)

../dist/windows/register-openwith.ps1: register-openwith.ps1 | ../dist/windows
	cp $< $@

../dist/windows:
	mkdir -p $@

../build/windows-main.o: main.c ../src/recorded_tlv.h ../src/sideband.h
	$(CC) $(CFLAGS) -c $< -o $@

../build/windows-recorded-tlv.o: ../src/recorded_tlv.cpp ../src/recorded_tlv.h
	$(CXX) -std=c++20 -O2 -I$(DTV_ROOT)/tlvdemux/include -I$(DTV_ROOT)/tlvdemux/build-windows/_deps/libaribtlv-src/include -c $< -o $@

../build/windows-render-desktop.o: ../src/render_desktop.c ../src/render_desktop.h ../src/render.h
	$(CC) $(CFLAGS) -I$(FLTK_ROOT)/include -c $< -o $@

../build/windows-sideband.o: ../src/sideband.c ../src/sideband.h
	$(CC) $(CFLAGS) -I$(AUGMA_PROTOCOL_DIR)/include -c $< -o $@

../dist/windows/augma-player.exe: ../build/windows-main.o ../build/windows-recorded-tlv.o ../build/windows-render-desktop.o ../build/windows-sideband.o | ../dist/windows
	$(CXX) -static-libgcc -static-libstdc++ -o $@ $^ $(DTV_ROOT)/tlvdemux/build-windows/libtlvdemux.a $(DTV_ROOT)/tlvdemux/build-windows/_deps/libaribtlv-build/libaribtlv.a -L$(FLTK_ROOT)/lib -lSDL2 -lmpv -lopengl32 -lz -lwininet -lws2_32

../dist/windows/augma-player-ui.exe: ../ui/main.cpp ../ui/transport_windows.cpp ../ui/transport.h | ../dist/windows
	$(CXX) -std=c++17 -O2 -mwindows -static-libgcc -static-libstdc++ -I$(FLTK_ROOT)/include ../ui/main.cpp ../ui/transport_windows.cpp -L$(FLTK_ROOT)/lib -lfltk -lole32 -luuid -lcomctl32 -lgdi32 -lws2_32 -o $@
	cp $(FLTK_ROOT)/bin/libfltk-1.4.dll ../dist/windows/
	cp $(FLTK_ROOT)/bin/libgcc_s_seh-1.dll $(FLTK_ROOT)/bin/libstdc++-6.dll ../dist/windows/

../dist/windows/tlvdemux.exe: $(DTV_ROOT)/tlvdemux/build-windows/tlvdemux.exe | ../dist/windows
	cp $< $@
