#!/usr/bin/env python3
"""Small standard-library PCSX2 PINE client (v2.8.2 protocol).

Memory writes affect only the running emulated machine. Save requests are
asynchronous: verify the resulting .p2s separately before using it.
"""
import argparse
import os
import socket
import struct
import time

BUTTONS = dict(select=0, l3=1, r3=2, start=3, up=4, right=5,
               down=6, left=7, l2=8, r2=9, l1=10, r1=11,
               triangle=12, circle=13, cross=14, square=15)


class Pine:
    def __init__(self, path=None):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(10)
        self.sock.connect(path or os.path.join(os.getenv("TMPDIR", "/tmp"), "pcsx2.sock"))

    def close(self):
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def _recv(self, size):
        data = bytearray()
        while len(data) < size:
            part = self.sock.recv(size - len(data))
            if not part:
                raise ConnectionError("PCSX2 closed the PINE connection")
            data.extend(part)
        return bytes(data)

    def request(self, commands):
        self.sock.sendall(struct.pack("<I", len(commands) + 4) + commands)
        size = struct.unpack("<I", self._recv(4))[0]
        if not 5 <= size <= 450000:
            raise RuntimeError(f"Invalid PINE reply size: {size}")
        reply = self._recv(size - 4)
        if reply[0]:
            raise RuntimeError("PINE rejected the request")
        return reply[1:]

    def read(self, address, size):
        result = bytearray()
        while size:
            count = min(size // 8, 40000)
            if count:
                commands = b"".join(struct.pack("<BI", 3, address + i * 8) for i in range(count))
                result.extend(self.request(commands))
                step = count * 8
            else:
                step = size
                result.extend(self.request(b"".join(struct.pack("<BI", 0, address + i) for i in range(step))))
            address += step
            size -= step
        return bytes(result)

    def write(self, address, data):
        commands = bytearray()
        for offset in range(0, len(data), 8):
            chunk = data[offset:offset + 8]
            if len(chunk) == 8:
                commands.extend(struct.pack("<BI", 7, address + offset) + chunk)
            else:
                for i, value in enumerate(chunk):
                    commands.extend(struct.pack("<BIB", 4, address + offset + i, value))
            if len(commands) > 500000:
                self.request(commands)
                commands.clear()
        if commands:
            self.request(commands)

    def status(self):
        return ("running", "paused", "shutdown")[struct.unpack("<I", self.request(b"\x0f"))[0]]

    def game_id(self):
        reply = self.request(b"\x0c")
        size = struct.unpack_from("<I", reply)[0]
        return reply[4:4 + size].rstrip(b"\0").decode("utf-8")

    def save(self, slot):
        self.request(bytes((9, slot)))

    def load(self, slot):
        self.request(bytes((10, slot)))

    def press(self, buttons, seconds=0.15, port=0):
        """PES6 SLES-54362: inject pad DMA data, without patching code.

        scePadRead copies one of the two 128-byte DMA records referenced by
        pad_slots at 0x3f3250. Both records are refreshed by the IOP, so repeat
        the active-low buttons briefly; release in finally. No instruction or
        executable memory is modified, and no OS keyboard events are sent.
        """
        if self.game_id() != "SLES-54362":
            raise RuntimeError("The PES6 pad layout is only verified for SLES-54362")
        slot = 0x3f3250 + port * 0x70
        address = struct.unpack("<I", self.read(slot, 4))[0]
        if not 0x100000 <= address < 0x1ffff00:
            raise RuntimeError(f"Unexpected PES6 pad DMA pointer: {address:#x}")
        mask = sum(1 << BUTTONS[name] for name in set(buttons))
        data = bytearray(struct.pack("<H", 0xffff ^ mask) + b"\x7f" * 4 + b"\0" * 12)
        pressures = ("right", "left", "up", "down", "triangle", "circle",
                     "cross", "square", "l1", "r1", "l2", "r2")
        for i, name in enumerate(pressures):
            if mask & (1 << BUTTONS[name]):
                data[6 + i] = 255
        release = b"\xff\xff" + b"\x7f" * 4 + b"\0" * 12
        try:
            end = time.monotonic() + seconds
            while time.monotonic() < end:
                for offset in (0, 128):
                    self.write(address + offset + 2, data)
                time.sleep(0.0005)
        finally:
            for offset in (0, 128):
                self.write(address + offset + 2, release)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("status")
    press = sub.add_parser("press")
    press.add_argument("buttons", nargs="+", choices=BUTTONS)
    press.add_argument("--seconds", type=float, default=0.15)
    press.add_argument("--port", type=int, choices=(0, 1), default=0)
    for name in ("save", "load"):
        sub.add_parser(name).add_argument("slot", type=int, choices=range(256))
    read = sub.add_parser("read")
    read.add_argument("address", type=lambda x: int(x, 0))
    read.add_argument("size", type=lambda x: int(x, 0))
    write = sub.add_parser("write")
    write.add_argument("address", type=lambda x: int(x, 0))
    write.add_argument("hex_data")
    args = parser.parse_args()
    with Pine(args.socket) as pine:
        if args.command == "status":
            print(pine.status())
        elif args.command == "press":
            pine.press(args.buttons, args.seconds, args.port)
        elif args.command == "read":
            print(pine.read(args.address, args.size).hex(" "))
        elif args.command == "write":
            pine.write(args.address, bytes.fromhex(args.hex_data))
        else:
            getattr(pine, args.command)(args.slot)
            print(f"{args.command} request accepted for slot {args.slot}")


if __name__ == "__main__":
    main()
