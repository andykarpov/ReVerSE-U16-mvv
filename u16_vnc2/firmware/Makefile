# VNC2 USB HID firmware for ReVerSE-U16 (see ../README.md)
#   make            build release and debug ROMs into build/
#   make flash PORT=/dev/ttyUSB0 [FLASH_OPTS=--no-rtscts]
TOOLS   := ../tools
SRC     := u16_vnc2_firmware.c hidparse.c
HDR     := hidparse.h
LIBS    := -l stdio.a -l string.a
PORT    ?= /dev/ttyUSB0
FLASH_OPTS ?=

all: build/u16_vnc2_firmware.rom build/u16_vnc2_firmware_debug.rom

build/u16_vnc2_firmware.rom: $(SRC) $(HDR)
	@mkdir -p build
	$(TOOLS)/vnc2-build.sh $(LIBS) -o $@ $(SRC)

build/u16_vnc2_firmware_debug.rom: $(SRC) $(HDR)
	@mkdir -p build
	$(TOOLS)/vnc2-build.sh -d $(LIBS) -o $@ $(SRC)

flash: build/u16_vnc2_firmware.rom
	$(TOOLS)/vnc2prog.py -p $(PORT) $(FLASH_OPTS) write $<

flash-debug: build/u16_vnc2_firmware_debug.rom
	$(TOOLS)/vnc2prog.py -p $(PORT) $(FLASH_OPTS) write $<

clean:
	rm -rf build

.PHONY: all flash flash-debug clean test

# parser test on the PC (gcc)
test:
	mkdir -p build
	$(CC) -Wall -Wextra -DHOST_TEST -I. -o build/test_hidparse test/test_hidparse.c hidparse.c
	build/test_hidparse
