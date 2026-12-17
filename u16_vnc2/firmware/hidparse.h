// Minimal HID report descriptor parser and report translator.
//
// Finds the mouse, keyboard and joystick/gamepad application collections
// of an interface and turns their reports into the fixed 8-byte layouts the
// FPGA cores decode:
//   mouse    (type 2): buttons, X, Y, wheel, 0...      (X/Y/wheel clamped to +-127)
//   keyboard (type 6): modifiers, 0, up to 6 key codes (boot keyboard layout)
//   joystick (type 4): 7F 7F 7F X Y (buttons1-4<<4|0F) buttons5-12 0
//                      X/Y: 00 left/up, 7F centre, FF right/down
//                      (the layout of the common DragonRise gamepads, which
//                      u16_msx and u16_atari800 decode)
//
// Plain C so it can also be built and tested on a PC (see test/).

#ifndef HIDPARSE_H
#define HIDPARSE_H

#ifdef HOST_TEST
#include <stdint.h>
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef uint32_t uint32;
#else
#include "vos.h"
#ifndef int32
#define int32 int		// VOS has no int32; int is 32 bits on VNC2
#endif
#endif

#define HP_MAX_FUNCS 2		// application collections kept per interface

#define HP_X 0
#define HP_Y 1
#define HP_WHEEL 2
#define HP_HAT 3
#define HP_BTN 4		// first button bit
#define HP_MODS 5		// keyboard modifier bits (usage E0)
#define HP_KEYS 6		// keyboard key array
#define HP_KBITS 7		// keyboard key bitmap
#define HP_NFIELDS 8

#define HP_MOUSE 0x02
#define HP_JOYSTICK 0x04
#define HP_KEYBOARD 0x06

typedef struct _hp_field_t
{
	uint16 off;		// bit offset in the report (after the report ID)
	uint8 size;		// bits per element; 0: field absent
	uint8 count;		// elements (buttons, keys, bitmap bits)
	int32 lmin;		// logical minimum
	int32 lmax;		// logical maximum
	uint8 umin;		// first usage (key bitmap)
} hp_field_t;

typedef struct _hp_func_t
{
	uint8 kind;		// HP_MOUSE, HP_JOYSTICK or HP_KEYBOARD
	uint8 rid;		// report ID, 0 if the device uses none
	uint8 ridSet;
	hp_field_t f[HP_NFIELDS];
} hp_func_t;

typedef struct _hp_dev_t
{
	uint8 nfunc;
	uint8 hasIds;		// reports start with a report ID byte
	hp_func_t fn[HP_MAX_FUNCS];
} hp_dev_t;

// Parse a report descriptor. Returns the number of supported functions.
uint8 hp_parse(uint8 *desc, uint16 len, hp_dev_t *dev);

// Translate one input report. Fills out[8] and *kind; returns 0 if the
// report belongs to no known function (other report IDs).
uint8 hp_translate(hp_dev_t *dev, uint8 *rep, uint16 len, uint8 *out, uint8 *kind);

#endif
