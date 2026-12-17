#!/bin/bash
# Flash a VNC2 through its one-wire debug interface with FTDI's own
# VinPrg.exe under the portable Wine, using any USB-UART instead of the
# VNC2 Debug Module (see ftd2xx-shim/).
#
#   vnc2-dbgprog.sh /dev/ttyUSB0 [VinPrg options] [file.rom]
#   vnc2-dbgprog.sh /dev/ttyUSB0 -d "VNC2 Debug" fw.rom
#   vnc2-dbgprog.sh /dev/ttyUSB0 -a            # probe: lists the chip if it answers
#
# Wiring (not yet tried, see ../docs/dbg_wiring.png): X3.6 (DBG, VNC2 pin 11)
# straight to adapter RX and through a Schottky diode to adapter TX (cathode
# at TX), 1k pull-up from X3.6 to X3.4 (+3V3), X3.2 to adapter GND. 1 Mbaud 8N1.
#
# Environment: VNC2_DBG_LOG=file (hex log of all traffic),
# VNC2_DBG_ECHO=strip (default; set to "none" to keep the echo).
set -euo pipefail

TC="${VNC2_TOOLCHAIN:-$HOME/.local/share/vnc2-toolchain}"
HERE="$(cd "$(dirname "$0")" && pwd)"
WINE="$TC/wine/bin/wine"
TTY="${1:?usage: $0 /dev/ttyUSBn [VinPrg options] [file.rom]}"
shift
[ -c "$TTY" ] || { echo "$TTY is not a character device" >&2; exit 1; }

export WINEPREFIX="${WINEPREFIX:-$TC/prefix}" WINEDEBUG="${WINEDEBUG:--all}" WINEDLLOVERRIDES="mscoree,mshtml="
unset DISPLAY WAYLAND_DISPLAY

SHIM="$HERE/ftd2xx-shim/ftd2xx.dll"
if command -v i686-w64-mingw32-gcc >/dev/null; then
	if [ ! -f "$SHIM" ] || [ "$HERE/ftd2xx-shim/ftd2xx_shim.c" -nt "$SHIM" ]; then
		make -C "$HERE/ftd2xx-shim" >&2
	fi
else
	SHIM="$HERE/ftd2xx-shim/prebuilt/ftd2xx.dll"
fi

WORK=$(mktemp -d /tmp/vnc2dbg.XXXXXX)
trap 'rm -rf "$WORK"; rm -f "$WINEPREFIX/dosdevices/com99"' EXIT
cp "$TC/bin/VinPrg.exe" "$TC/bin/VinDbg.dll" "$SHIM" "$WORK/"

# our own COM name: Wine maps COM1-32 to ttyS* and COM33+ to ttyACM*/ttyUSB*
# by itself on every start, never COM99
"$WINE" wineboot -u >/dev/null 2>&1 || true
ln -sfn "$(readlink -f "$TTY")" "$WINEPREFIX/dosdevices/com99"
export VNC2_DBG_COM=COM99
# the Debug Module mutes its receiver while it sends (TXEN gates both
# buffers), so VinDbg never sees an echo; a diode-joined TX/RX always does
export VNC2_DBG_ECHO="${VNC2_DBG_ECHO:-strip}"

# file arguments are passed as Windows paths
ARGS=()
for a in "$@"; do
	if [ -f "$a" ]; then ARGS+=("Z:$(readlink -f "$a" | tr / '\\')"); else ARGS+=("$a"); fi
done
cd "$WORK"
timeout "${VNC2_TIMEOUT:-600}" "$WINE" VinPrg.exe "${ARGS[@]}"
