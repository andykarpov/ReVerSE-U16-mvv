#!/usr/bin/env bash
# Build VNC2 firmware (.rom) on Linux with the FTDI command line toolchain under portable Wine.
# Toolchain: run vnc2-toolchain-setup.sh first (or set VNC2_TOOLCHAIN).
#
# usage: vnc2-build.sh [-o out.rom] [-d] [-l lib.a ...] file.c [file.c ...]
#   -o out.rom   output file (default: first source name with .rom)
#   -d           debug build (-d 1 for VinC/VinAsm/VinL, defines _VDEBUG)
#   -l lib.a     extra library from firmware/{kernel,Drivers,C}/lib (repeatable)
# Default libraries: kernel.a USBHost.a UART.a GPIO.a USBHostHID.a (add -l stdio.a etc.)
# Note: VinL hangs on a duplicated library, so duplicates are dropped here.
set -euo pipefail

TC="${VNC2_TOOLCHAIN:-$HOME/.local/share/vnc2-toolchain}"
WINE="$TC/wine/bin/wine"
[ -x "$WINE" ] && [ -f "$TC/bin/VinC.exe" ] || { echo "toolchain not found in $TC, run vnc2-toolchain-setup.sh" >&2; exit 1; }
export WINEPREFIX="${WINEPREFIX:-$TC/prefix}" WINEDEBUG="${WINEDEBUG:--all}" WINEDLLOVERRIDES="mscoree,mshtml="

OUT="" DBG=0
LIBS=(kernel.a USBHost.a UART.a GPIO.a USBHostHID.a)
usage() { sed -n '2,11p' "$0"; exit 2; }
# never open windows: a crashing VinC would otherwise sit behind a
# "Program Error" dialog until someone closes it
unset DISPLAY WAYLAND_DISPLAY
if [ ! -f "$WINEPREFIX/.no-crash-dialog" ]; then
	"$WINE" reg add 'HKCU\Software\Wine\WineDbg' /v ShowCrashDialog /t REG_DWORD /d 0 /f >/dev/null 2>&1 &&
		touch "$WINEPREFIX/.no-crash-dialog"
fi
run() { timeout "${VNC2_TIMEOUT:-300}" "$WINE" "$@"; }
while getopts "o:dl:h" opt; do
    case $opt in
        o) OUT=$OPTARG ;;
        d) DBG=1 ;;
        l) LIBS+=("$OPTARG") ;;
        *) usage ;;
    esac
done
shift $((OPTIND - 1))
[ $# -ge 1 ] || usage
[ -n "$OUT" ] || OUT="${1%.c}.rom"
OUT="$(realpath -m "$OUT")"

findlib() {
    local d
    for d in kernel/lib Drivers/lib C/lib; do
        [ -f "$TC/firmware/$d/$1" ] && { echo "$TC/firmware/$d/$1"; return; }
    done
    [ -f "$1" ] && { realpath "$1"; return; }
    echo "library not found: $1" >&2; exit 1
}

WORK="$(mktemp -d "${TMPDIR:-/tmp}/vnc2build.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
# VinC runs VinCpp/VinAsm through cmd.exe by bare name: make them findable in cwd
cp "$TC"/bin/*.exe "$TC"/bin/*.dll "$WORK"/ 2>/dev/null || true

FW="$TC/firmware"
INC=(-I "$FW/kernel/include" -I "$FW/drivers/include" -I "$FW/C/include")
OBJS=()
for src in "$@"; do
    s="$(realpath "$src")"
    base="$(basename "${s%.c}")"
    cp "$s" "$WORK/"
    (cd "$WORK" && run VinC.exe -c -d $DBG "${INC[@]}" -I "$(dirname "$s")" \
        -o "$base.asm" "$(basename "$s")") | grep -v '^$' || true
    [ -f "$WORK/$base.asm" ] || { echo "compile failed: $src" >&2; exit 1; }
    (cd "$WORK" && run VinAsm.exe -d $DBG -o "$base.obj" "$base.asm") | grep -v '^$' || true
    [ -f "$WORK/$base.obj" ] || { echo "assemble failed: $src" >&2; exit 1; }
    OBJS+=("$base.obj")
done

LIBPATHS=()
declare -A SEEN=()
for l in "${LIBS[@]}"; do
    [ -n "${SEEN[$l]:-}" ] && continue
    SEEN[$l]=1
    LIBPATHS+=("$(findlib "$l")")
done

name="$(basename "${OUT%.rom}")"
(cd "$WORK" && run VinL.exe -d $DBG -O -o "$name" "${OBJS[@]}" -U "${LIBPATHS[@]}") | grep -v '^$' || true
[ -f "$WORK/$name.rom" ] || { echo "link failed" >&2; exit 1; }
cp "$WORK/$name.rom" "$OUT"
[ -f "$WORK/$name.map" ] && cp "$WORK/$name.map" "${OUT%.rom}.map"
echo "OK: $OUT ($(stat -c %s "$OUT") bytes)"
