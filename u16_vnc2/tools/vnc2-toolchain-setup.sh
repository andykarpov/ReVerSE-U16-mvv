#!/usr/bin/env bash
# Install the FTDI Vinculum-II (VNC2) toolchain for Linux, without touching the system:
#   * portable Wine (Kron4ek build, "wow64" flavour: runs 32-bit .exe without
#     wine32/i386 multiarch packages)
#   * Vinculum II Toolchain V2.0.2-SP2 (Internet Archive copy of ftdichip.com),
#     unpacked with 7z, never "installed"
# Everything goes to $VNC2_TOOLCHAIN (default: ~/.local/share/vnc2-toolchain).
# Remove it with: rm -rf ~/.local/share/vnc2-toolchain
set -euo pipefail

DEST="${VNC2_TOOLCHAIN:-$HOME/.local/share/vnc2-toolchain}"
WINE_VER="${WINE_VER:-12.0-rc2}"
WINE_TAR="wine-${WINE_VER}-amd64-wow64.tar.xz"
WINE_BASE="https://github.com/Kron4ek/Wine-Builds/releases/download/${WINE_VER}"
TC_URL="http://web.archive.org/web/20150926094132id_/http://www.ftdichip.com/Firmware/vnc2toolchain/Vinculum%20II%20Installer%20V2.0.2-SP2.exe"
TC_SHA256="${TC_SHA256:-08444adc96b8f09ca4e6442cec177a9de9eb33cd3f0a97b482d30045294bf8ea}"

need() { command -v "$1" >/dev/null || { echo "missing tool: $1 ($2)" >&2; exit 1; }; }
need curl "apt install curl"
need 7z "apt install p7zip-full"
need sha256sum "coreutils"

mkdir -p "$DEST/dl"
cd "$DEST/dl"

if [ ! -x "$DEST/wine/bin/wine" ]; then
    echo ">>> downloading portable Wine $WINE_VER (wow64)"
    curl -fL# -o "$WINE_TAR" "$WINE_BASE/$WINE_TAR"
    curl -fsSL -o sha256sums.txt "$WINE_BASE/sha256sums.txt"
    grep " ${WINE_TAR}\$" sha256sums.txt | sha256sum -c -
    rm -rf "$DEST/wine" && mkdir -p "$DEST/wine"
    tar -xJf "$WINE_TAR" -C "$DEST/wine" --strip-components=1
fi

if [ ! -f "$DEST/bin/VinC.exe" ]; then
    echo ">>> downloading Vinculum II Toolchain V2.0.2-SP2"
    curl -fL# -o v2tc.exe "$TC_URL"
    if [ -n "$TC_SHA256" ]; then echo "$TC_SHA256  v2tc.exe" | sha256sum -c -; fi
    rm -rf x && 7z x -y -ox v2tc.exe >/dev/null
    rm -rf "$DEST/bin" "$DEST/firmware"
    cp -r x/Tools/bin "$DEST/bin"
    cp -r 'x/$_1_/Firmware' "$DEST/firmware"
    rm -rf x
fi

echo ">>> initialising Wine prefix"
WINEPREFIX="$DEST/prefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" \
    "$DEST/wine/bin/wine" "$DEST/bin/VinC.exe" --version || true

rm -f "$DEST/dl/$WINE_TAR" "$DEST/dl/v2tc.exe"
echo
echo "VNC2 toolchain ready in $DEST"
