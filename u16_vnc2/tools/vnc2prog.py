#!/usr/bin/env python3
"""
vnc2prog - flash FTDI VNC2 (Vinculum-II) firmware over its UART ProgLoader.

Works on Linux with any USB-UART adapter (FT232, CH340, CP2102, ...).

Protocol reconstructed from FTDI FT_Prog v2.8.2.0 (class FTDIreprogrammer,
methods programVII / flashVII / sendCommand / checkResponse), FTDI AN_156:

  * ProgLoader runs when PROG# (VNC2 pin 9) is low while RESET# (pin 10)
    is released. It lives in the protected first 15 flash pages and can not
    be erased, so a failed flash is always recoverable.
  * UART on VNC2 32-pin package: TXD=23, RXD=24, RTS#=25, CTS#=26.
    115200 8N1; FT_Prog enables RTS/CTS handshake.
  * 0xFA      -> echoed only by VNC1L (so VNC2 must NOT echo it)
    0xFB, 0xFF -> echoed by VNC2 ProgLoader
  * 01 n            set baud: n=1 115200, n=2 1000000, n=3 3000000 -> 02
  * 03 lo hi        write 128-byte page #(hi<<8|lo) -> 02, then 128 data
                    bytes -> 02
  * 02 lo hi        read page -> 02, then 128 data bytes
  * Data on the wire is the .rom file with bytes swapped in each 16-bit word.
  * Page index 0 corresponds to .rom file offset 0; the last page is padded
    with 0xFF.
"""

import argparse
import io
import sys
import time
import zipfile

try:
    import serial
except ImportError:
    sys.exit("pyserial is required: pip install --user pyserial  (or: apt install python3-serial)")

PAGE = 128
ACK = 0x02
CMD_BAUD, CMD_READ, CMD_WRITE = 0x01, 0x02, 0x03
BAUD_CODES = {115200: 1, 1000000: 2, 3000000: 3}
FLASH_SIZE = 256 * 1024
VNC1L_SIGNATURE = b"FTDIFT8H64Code"


class VNC2Error(Exception):
    pass


def swap16(data):
    out = bytearray(len(data))
    out[0::2] = data[1::2]
    out[1::2] = data[0::2]
    return bytes(out)


def log(*a):
    print(*a, file=sys.stderr, flush=True)


class ProgLoader:
    def __init__(self, port, rtscts=True, timeout=3.0, reset_mode="manual", verbose=False):
        self.verbose = verbose
        self.reset_mode = reset_mode
        self.ser = serial.Serial(port, 115200, bytesize=8, parity="N", stopbits=1,
                                 rtscts=rtscts, timeout=timeout, write_timeout=timeout)

    # --- reset / PROG# handling -------------------------------------------
    def _lines(self, prog_low, reset_low):
        # dtr-rts: DTR# -> RESET#, RTS# -> PROG#. pyserial True drives the
        # (active-low) modem line LOW.
        self.ser.dtr = reset_low
        self.ser.rts = prog_low

    def enter(self):
        if self.reset_mode == "dtr-rts":
            self._lines(prog_low=True, reset_low=True)
            time.sleep(0.05)
            self._lines(prog_low=True, reset_low=False)
            time.sleep(0.2)
        else:
            log("Hold PROG# low and pulse RESET# now (or have it held this way), then press Enter...")
            try:
                input()
            except EOFError:
                pass
        self.ser.reset_input_buffer()

    def leave(self):
        if self.reset_mode == "dtr-rts":
            self._lines(prog_low=False, reset_low=True)
            time.sleep(0.05)
            self._lines(prog_low=False, reset_low=False)
            log("VNC2 reset into application.")
        else:
            log("Done. Release PROG# and reset VNC2 to start the firmware.")

    # --- low level ----------------------------------------------------------
    def _dbg(self, *a):
        if self.verbose:
            log("  [dbg]", *a)

    def echo(self, b):
        self.ser.write(bytes([b]))
        time.sleep(0.01)
        r = self.ser.read(1)
        while r and self.ser.in_waiting:
            r = self.ser.read(self.ser.in_waiting)[-1:]
        self._dbg("echo %02X -> %s" % (b, r.hex() if r else "timeout"))
        return bool(r) and r[-1] == b

    def ack(self):
        r = self.ser.read(1)
        self._dbg("ack ->", r.hex() if r else "timeout")
        return bool(r) and r[0] == ACK

    def command(self, cmd, page):
        self.ser.write(bytes([cmd, page & 0xFF, (page >> 8) & 0xFF]))
        if not self.ack():
            raise VNC2Error("no ACK for command %02X page %d" % (cmd, page))

    # --- protocol -------------------------------------------------------------
    def detect(self):
        if self.echo(0xFA):
            raise VNC2Error("device echoed 0xFA: this is a VNC1L, not a VNC2")
        if not (self.echo(0xFB) and self.echo(0xFF)):
            raise VNC2Error("ProgLoader does not answer. Check: PROG# low during reset, TX/RX crossed, "
                            "GND; VNC2 CTS# (pin 26) is not connected on U16 - tie it to GND (or to the "
                            "adapter RTS); use --no-rtscts if adapter CTS is not wired; FPGA must not drive "
                            "the VNC2 lines")
        log("VNC2 ProgLoader found.")

    def set_baud(self, baud):
        # FT_Prog always sends the baud command, even for 115200, then re-syncs
        code = BAUD_CODES[baud]
        self.ser.write(bytes([CMD_BAUD, code]))
        self.ser.flush()
        time.sleep(0.005)
        self.ser.baudrate = baud
        time.sleep(2.0)
        if not self.ack() and not (self.echo(0xFB) and self.echo(0xFF)):
            raise VNC2Error("baud rate sync to %d failed" % baud)
        log("Baud rate: %d" % baud)

    def read_page(self, page):
        self.command(CMD_READ, page)
        data = self.ser.read(PAGE)
        if len(data) != PAGE:
            raise VNC2Error("short read on page %d (%d bytes)" % (page, len(data)))
        return swap16(data)

    def write_page(self, page, data):
        assert len(data) == PAGE
        self.command(CMD_WRITE, page)
        self.ser.write(swap16(data))
        if not self.ack():
            raise VNC2Error("no ACK after data of page %d" % page)

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass


def load_rom(path):
    if path.lower().endswith(".zip"):
        with zipfile.ZipFile(path) as z:
            roms = [n for n in z.namelist() if n.lower().endswith(".rom")]
            if len(roms) != 1:
                raise VNC2Error("zip must contain exactly one .rom file, found: %s" % roms)
            data = z.read(roms[0])
            log("Using %s from %s" % (roms[0], path))
    else:
        with open(path, "rb") as f:
            data = f.read()
    if VNC1L_SIGNATURE in data[:88]:
        raise VNC2Error("this is a VNC1L firmware image, not VNC2")
    if not data:
        raise VNC2Error("empty ROM file")
    if len(data) > FLASH_SIZE:
        raise VNC2Error("ROM file is larger than VNC2 flash (%d > %d)" % (len(data), FLASH_SIZE))
    if len(data) % PAGE:
        data += b"\xff" * (PAGE - len(data) % PAGE)
    return data


def progress(done, total, what):
    pct = 100 * done // total
    sys.stderr.write("\r%s: %3d%% (%d/%d pages)" % (what, pct, done, total))
    if done == total:
        sys.stderr.write("\n")
    sys.stderr.flush()


def do_write(pl, data, verify=True):
    pages = len(data) // PAGE
    for p in range(pages):
        pl.write_page(p, data[p * PAGE:(p + 1) * PAGE])
        progress(p + 1, pages, "Writing")
    if verify:
        do_verify(pl, data)


def do_verify(pl, data):
    pages = len(data) // PAGE
    for p in range(pages):
        got = pl.read_page(p)
        exp = data[p * PAGE:(p + 1) * PAGE]
        if got != exp:
            sys.stderr.write("\n")
            off = next(i for i in range(PAGE) if got[i] != exp[i])
            raise VNC2Error("verify failed at page %d, file offset 0x%X: read %02X expected %02X"
                            % (p, p * PAGE + off, got[off], exp[off]))
        progress(p + 1, pages, "Verifying")
    log("Verify OK.")


def do_read(pl, out, start, count):
    buf = io.BytesIO()
    for i in range(count):
        buf.write(pl.read_page(start + i))
        progress(i + 1, count, "Reading")
    with open(out, "wb") as f:
        f.write(buf.getvalue())
    log("Saved %d bytes to %s" % (buf.tell(), out))


def main():
    ap = argparse.ArgumentParser(description="Flash FTDI VNC2 over UART ProgLoader (Linux, any USB-UART).")
    ap.add_argument("-p", "--port", required=True, help="serial port, e.g. /dev/ttyUSB0")
    ap.add_argument("-b", "--baud", type=int, default=115200, choices=sorted(BAUD_CODES),
                    help="transfer baud rate after sync (default 115200)")
    ap.add_argument("--no-rtscts", action="store_true",
                    help="disable RTS/CTS flow control (when CTS/RTS are not wired)")
    ap.add_argument("--reset", choices=["manual", "dtr-rts", "none"], default="manual",
                    help="how to enter ProgLoader: manual prompt, DTR#->RESET# and RTS#->PROG#, "
                         "or none (already in ProgLoader)")
    ap.add_argument("-t", "--timeout", type=float, default=3.0, help="read timeout, s")
    ap.add_argument("-v", "--verbose", action="store_true")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check", help="only detect the ProgLoader")
    w = sub.add_parser("write", help="write .rom (or .zip with one .rom) and verify")
    w.add_argument("rom")
    w.add_argument("--no-verify", action="store_true")
    v = sub.add_parser("verify", help="compare flash with .rom")
    v.add_argument("rom")
    r = sub.add_parser("read", help="dump flash pages to a file")
    r.add_argument("out")
    r.add_argument("--start", type=int, default=0, help="first page (default 0)")
    r.add_argument("--pages", type=int, default=FLASH_SIZE // PAGE, help="number of pages (default: whole 256K)")
    a = ap.parse_args()

    if a.reset == "dtr-rts" and not a.no_rtscts:
        ap.error("--reset dtr-rts uses the RTS line, so it needs --no-rtscts")

    data = load_rom(a.rom) if a.cmd in ("write", "verify") else None
    pl = ProgLoader(a.port, rtscts=not a.no_rtscts, timeout=a.timeout,
                    reset_mode=a.reset, verbose=a.verbose)
    rc = 0
    try:
        if a.reset != "none":
            pl.enter()
        pl.detect()
        pl.set_baud(a.baud)
        if a.cmd == "write":
            do_write(pl, data, verify=not a.no_verify)
        elif a.cmd == "verify":
            do_verify(pl, data)
        elif a.cmd == "read":
            do_read(pl, a.out, a.start, a.pages)
    except VNC2Error as e:
        log("\nERROR:", e)
        rc = 1
    except KeyboardInterrupt:
        log("\nInterrupted.")
        rc = 130
    finally:
        try:
            if rc == 0 and pl.ser.baudrate != 115200:
                pl.set_baud(115200)
        except Exception:
            pass
        if rc == 0 and a.reset != "none":
            pl.leave()
        pl.close()
    return rc


if __name__ == "__main__":
    sys.exit(main())
