#!/usr/bin/env python3
"""A long-lived virtual pointer for a wlroots compositor (headless sway in the tests).
wlrctl adds a pointer device per call and removes it on exit: the client rebinds its
wl_pointer each time and misses the events. This one stays on the seat for the whole run.
Speaks the Wayland wire protocol directly (no libraries).

Usage: vpointer.py <fifo>   then write commands to the fifo, one per line:
  move <dx> <dy>          relative motion (what a mouse-look/relative-mode client sees)
  abs <x> <y> <w> <h>     absolute position x,y within an output-sized w x h area
  click|press|release <left|right|middle>
  wheel <steps>           vertical wheel, positive = down
  sleep <seconds>
"""
import os
import socket
import struct
import sys
import time

BUTTONS = {"left": 0x110, "right": 0x111, "middle": 0x112}


class Wayland:
    def __init__(self):
        path = os.path.join(os.environ["XDG_RUNTIME_DIR"], os.environ.get("WAYLAND_DISPLAY", "wayland-0"))
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(path)
        self.next_id = 2  # 1 is wl_display
        self.buf = b""

    def new_id(self):
        self.next_id += 1
        return self.next_id - 1

    def send(self, obj, opcode, args=b""):
        self.sock.sendall(struct.pack("<II", obj, (8 + len(args)) << 16 | opcode) + args)

    @staticmethod
    def string(s):
        b = s.encode() + b"\0"
        return struct.pack("<I", len(b)) + b + b"\0" * (-len(b) % 4)

    def events(self):
        """Reads whatever is available (blocking until at least one event)."""
        while len(self.buf) < 8 or len(self.buf) < (struct.unpack_from("<I", self.buf, 4)[0] >> 16):
            data = self.sock.recv(65536)
            if not data:
                raise SystemExit("vpointer: compositor closed the connection")
            self.buf += data
        while len(self.buf) >= 8:
            obj, so = struct.unpack_from("<II", self.buf)
            size = so >> 16
            if len(self.buf) < size:
                break
            yield obj, so & 0xFFFF, self.buf[8:size]
            self.buf = self.buf[size:]

    def roundtrip(self, on_event):
        cb = self.new_id()
        self.send(1, 0, struct.pack("<I", cb))  # wl_display.sync
        while True:
            for obj, op, body in self.events():
                if obj == cb:
                    return
                if obj == 1 and op == 0:  # wl_display.error
                    oid, code = struct.unpack_from("<II", body)
                    raise SystemExit(f"vpointer: protocol error on object {oid}, code {code}")
                on_event(obj, op, body)


def main():
    fifo = sys.argv[1]
    w = Wayland()
    registry = w.new_id()
    w.send(1, 1, struct.pack("<I", registry))  # wl_display.get_registry
    globals_ = {}

    def on_global(obj, op, body):
        if obj == registry and op == 0:
            name, n = struct.unpack_from("<II", body)
            iface = body[8 : 8 + n - 1].decode()
            version = struct.unpack_from("<I", body, 8 + n + (-n % 4))[0]
            globals_[iface] = (name, version)

    w.roundtrip(on_global)
    for need in ("wl_seat", "zwlr_virtual_pointer_manager_v1"):
        if need not in globals_:
            raise SystemExit(f"vpointer: compositor has no {need}")

    def bind(iface, version):
        oid = w.new_id()
        name, have = globals_[iface]
        w.send(registry, 0, struct.pack("<I", name) + w.string(iface) + struct.pack("<II", min(version, have), oid))
        return oid

    seat = bind("wl_seat", 1)
    manager = bind("zwlr_virtual_pointer_manager_v1", 1)
    ptr = w.new_id()
    w.send(manager, 0, struct.pack("<II", seat, ptr))  # create_virtual_pointer
    w.roundtrip(lambda *a: None)
    print("vpointer: ready", flush=True)

    t0 = time.monotonic()
    ms = lambda: int((time.monotonic() - t0) * 1000) & 0xFFFFFFFF
    fixed = lambda v: int(round(float(v) * 256))
    frame = lambda: w.send(ptr, 4)

    def button(name, state):
        w.send(ptr, 2, struct.pack("<III", ms(), BUTTONS[name], state))
        frame()

    while True:
        with open(fifo) as f:  # reopened when the last writer closes
            while line := f.readline():  # readline: a line as soon as it's written
                cmd = line.split()
                if not cmd:
                    continue
                if os.environ.get("VPOINTER_DEBUG"):
                    print("vpointer:", *cmd, flush=True)
                if cmd[0] == "move":
                    w.send(ptr, 0, struct.pack("<Iii", ms(), fixed(cmd[1]), fixed(cmd[2])))
                    frame()
                elif cmd[0] == "abs":
                    x, y, wd, ht = map(int, cmd[1:5])
                    w.send(ptr, 1, struct.pack("<IIIII", ms(), x, y, wd, ht))
                    frame()
                elif cmd[0] in ("press", "release"):
                    button(cmd[1], cmd[0] == "press")
                elif cmd[0] == "click":
                    button(cmd[1], 1)
                    time.sleep(0.05)
                    button(cmd[1], 0)
                elif cmd[0] == "wheel":
                    w.send(ptr, 3, struct.pack("<IIi", ms(), 0, fixed(float(cmd[1]) * 15)))
                    frame()
                elif cmd[0] == "sleep":
                    time.sleep(float(cmd[1]))
                w.roundtrip(lambda *a: None)


if __name__ == "__main__":
    main()
