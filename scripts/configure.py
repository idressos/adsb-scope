#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
"""Set up a board over its USB console.

  configure.py set wifi.ssid=Home wifi.password=- server.host=192.168.1.10
  configure.py get [name]
  configure.py status | stats | range 20 | screenshot out.png
  configure.py reload | drive | reboot | logs | console

"set" also saves. A value of "-" is asked for instead, so that a password stays out of the
shell history. The board is found by its USB ID; use --port to choose between several.
"""
import argparse
import getpass
import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("error: pyserial is missing. Install it with: python3 -m pip install pyserial\n"
             "       (Ubuntu: sudo apt install python3-serial)")

VID = 0x303A
ROM_PID = 0x1001  # the chip's own flashing port, also used by the ROM bootloader


class BoardError(Exception):
    pass


def ports(rom):
    return [p.device.replace("/dev/tty.", "/dev/cu.") for p in list_ports.comports()
            if p.vid == VID and (p.pid == ROM_PID) == rom]


def find_console(wanted):
    if wanted:
        return wanted
    found = ports(rom=False)
    if not found:
        raise BoardError("no board found. Is it plugged in and running this firmware?"
                         + (" A board waiting to be flashed is connected." if ports(rom=True) else ""))
    if len(found) > 1:
        raise BoardError(f"several boards found: {', '.join(found)}. Choose one with --port")
    return found[0]


class Board:
    def __init__(self, port):
        try:
            self.serial = serial.Serial(port, 115200, timeout=0.2, write_timeout=3)
        except serial.SerialException as err:
            raise BoardError(f"cannot open {port}: {err}") from err
        self.pending = b""
        # A log stream left on, or half a line from someone else, would confuse the replies.
        self.serial.write(b"\nlogs off\n")
        time.sleep(0.2)
        self.serial.reset_input_buffer()

    def read_line(self, deadline):
        while b"\n" not in self.pending:
            if time.monotonic() > deadline:
                raise BoardError("the board did not answer")
            self.pending += self.serial.read(max(1, self.serial.in_waiting))
        line, self.pending = self.pending.split(b"\n", 1)
        return line.decode("utf-8", "replace").rstrip("\r")

    def command(self, text, timeout=8):
        if any(ord(c) < 32 for c in text):
            raise BoardError("values cannot contain line breaks or control characters")
        self.serial.write(text.encode() + b"\n")
        deadline = time.monotonic() + timeout
        lines = []
        while True:
            line = self.read_line(deadline)
            if line == "OK":
                return lines
            if line.startswith("ERROR: "):
                raise BoardError(line[7:])
            lines.append(line)


def enter_bootloader(port):
    """Print the port to flash through, putting the board into its bootloader if needed."""
    rom = ports(rom=True)
    if port in rom or (not port and len(rom) == 1 and not ports(rom=False)):
        print(port or rom[0])
        return
    Board(find_console(port)).command("bootloader")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        time.sleep(0.2)
        new = [p for p in ports(rom=True) if p not in rom]
        if new:
            time.sleep(0.5)  # give udev time to set permissions
            print(new[0])
            return
    raise BoardError("the board did not enter its bootloader")


def stream_logs(board):
    board.command("logs on")
    print("Showing the log. Ctrl-C to stop.", file=sys.stderr)
    try:
        while True:
            sys.stdout.write(board.serial.read(max(1, board.serial.in_waiting)).decode("utf-8", "replace"))
            sys.stdout.flush()
    except KeyboardInterrupt:
        board.serial.write(b"logs off\n")


def screenshot(board, path):
    try:
        from PIL import Image
    except ImportError as err:
        raise BoardError("screenshot needs Pillow (Ubuntu: sudo apt install python3-pil)") from err
    board.serial.write(b"screenshot\n")
    deadline = time.monotonic() + 15
    line = board.read_line(deadline)
    if not line.startswith("size: "):
        raise BoardError(line)
    width, height = map(int, line.split()[1:])
    while len(board.pending) < width * height * 2:
        if time.monotonic() > deadline:
            raise BoardError("the screenshot was cut short")
        board.pending += board.serial.read(max(1, board.serial.in_waiting))
    data = board.pending[:width * height * 2]
    rgb = bytearray()
    for i in range(0, len(data), 2):
        v = data[i] << 8 | data[i + 1]
        rgb += bytes(((v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31))
    Image.frombytes("RGB", (width, height), bytes(rgb)).save(path)
    print(f"saved {path}")


def console(board):
    print("Type help for commands, Ctrl-D to leave.", file=sys.stderr)
    while True:
        try:
            text = input("> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            return
        if text:
            try:
                print("\n".join([*board.command(text), "OK"]))
            except BoardError as err:
                print(f"ERROR: {err}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port")
    parser.add_argument("action", choices=["get", "set", "status", "stats", "range", "input", "beep", "overlay", "fail", "update", "screenshot", "reload", "drive", "reboot", "logs", "console", "bootloader"])
    parser.add_argument("values", nargs="*", metavar="name[=value]")
    args = parser.parse_args()
    if args.action == "bootloader":
        enter_bootloader(args.port)
        return

    if args.action == "set":
        if not args.values or not all("=" in v for v in args.values):
            parser.error("set needs name=value")
        changes = [v.split("=", 1) for v in args.values]
        changes = [(name, getpass.getpass(f"{name}: ") if value == "-" else value) for name, value in changes]
    board = Board(find_console(args.port))
    if args.action == "set":
        try:
            for name, value in changes:
                board.command(f"set {name} {value}")
        except BoardError:
            board.command("reload")  # all or nothing: drop the changes already made
            raise
        board.command("save", timeout=15)
        print("saved")
    elif args.action == "get":
        for name in args.values or [None]:
            print("\n".join(board.command(f"get {name}" if name else "get")))
    elif args.action == "screenshot":
        screenshot(board, args.values[0] if args.values else "screenshot.png")
    elif args.action in ("range", "input", "beep", "overlay", "fail", "update"):
        print("\n".join(board.command(" ".join([args.action, *args.values]))) or "ok")
    elif args.action == "logs":
        stream_logs(board)
    elif args.action == "console":
        console(board)
    else:
        print("\n".join(board.command(args.action)) or "ok")


if __name__ == "__main__":
    try:
        main()
    except (BoardError, serial.SerialException) as err:
        sys.exit(f"error: {err}")
