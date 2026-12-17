# VNC2 USB HID firmware for ReVerSE-U16 (see ../README.md)
#   make            build release and debug ROMs into build/
#   make flash PORT=/dev/ttyUSB0 [FLASH_OPTS=--no-rtscts]
TOOLS   := ../tools
SRC     := u16_vnc2_firmware.c
LIBS    := -l stdio.a -l string.a
PORT    ?= /dev/ttyUSB0
FLASH_OPTS ?=

all: build/u16_vnc2_firmware.rom build/u16_vnc2_firmware_debug.rom

build/u16_vnc2_firmware.rom: $(SRC)
	@mkdir -p build
	$(TOOLS)/vnc2-build.sh $(LIBS) -o $@ $<

build/u16_vnc2_firmware_debug.rom: $(SRC)
	@mkdir -p build
	$(TOOLS)/vnc2-build.sh -d $(LIBS) -o $@ $<

flash: build/u16_vnc2_firmware.rom
	$(TOOLS)/vnc2prog.py -p $(PORT) $(FLASH_OPTS) write $<

flash-debug: build/u16_vnc2_firmware_debug.rom
	$(TOOLS)/vnc2prog.py -p $(PORT) $(FLASH_OPTS) write $<

clean:
	rm -rf build

.PHONY: all flash flash-debug clean
