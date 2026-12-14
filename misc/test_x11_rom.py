#!/usr/bin/env python3
"""Exercise x11.rom. Assemble it first and run with DISPLAY set."""
import os
import select
import struct
import subprocess
import sys
import time

ROOT = 1
WINDOW = 0x0101
PIXMAP = 0x0102
GC = 0x0103
FONT = 0x0104


def receive(proc, count):
    result = bytearray()
    deadline = time.monotonic() + 5
    while len(result) < count:
        wait = max(0, deadline - time.monotonic())
        if not select.select([proc.stdout], [], [], wait)[0]:
            raise TimeoutError(f"received {len(result)} of {count} bytes")
        data = os.read(proc.stdout.fileno(), count - len(result))
        if not data:
            raise EOFError(f"received {len(result)} of {count} bytes")
        result.extend(data)
    return bytes(result)


def exercise(executable, rom, order, marker):
    with subprocess.Popen(
        [executable, rom], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0
    ) as proc:
        def pack(fmt, *values):
            return struct.pack(order + fmt, *values)

        def unpack(fmt, data, offset):
            return struct.unpack_from(order + fmt, data, offset)

        def send(data):
            buffer = memoryview(data)
            while buffer:
                buffer = buffer[proc.stdin.write(buffer):]

        def request(code, detail, body=b""):
            assert len(body) % 4 == 0
            return pack("BBH", code, detail, 1 + len(body) // 4) + body

        def response(expected=1):
            header = receive(proc, 32)
            assert header[0] == expected, header.hex()
            extra = 4 * unpack("I", header, 4)[0] if expected == 1 else 0
            return header, receive(proc, extra)

        try:
            setup = marker + b"\0" + pack("HHHHH", 11, 0, 3, 5, 0)
            for part in (setup[:1], setup[1:], b"foo\0", b"token\0\0\0"):
                send(part)
            prefix = receive(proc, 8)
            assert prefix[0] == 1
            reply = receive(proc, 4 * unpack("H", prefix, 6)[0])
            assert unpack("II", reply, 4) == (0x100, 0xff)
            assert unpack("HH", reply, 68) == (320, 240)

            attrs = (1 << 1) | (1 << 11)
            send(
                request(
                    1, 1,
                    pack("IIhhHHHHIIII", WINDOW, ROOT, 12, 14, 80, 60, 0, 1,
                         2, attrs, 1, 1 << 15),
                ) + request(8, 0, pack("I", WINDOW))
            )
            event, _ = response(12)
            assert unpack("IhhHH", event, 4) == (WINDOW, 0, 0, 80, 60)
            send(request(14, 0, pack("I", WINDOW)))
            geometry, _ = response()
            assert unpack("IhhHH", geometry, 8) == (ROOT, 12, 14, 80, 60)
            send(request(15, 0, pack("I", ROOT)))
            _, children = response()
            assert children == pack("I", WINDOW)

            # Read back a packed 1-bit pixmap with nonzero bits in every row.
            image = bytes(range(16)) * 64
            send(
                request(53, 1, pack("IIHH", PIXMAP, WINDOW, 128, 64))
                + request(55, 0, pack("IIII", GC, PIXMAP, 1 << 16, 0))
                + request(72, 2, pack("IIHHhhBBxx", PIXMAP, GC, 128, 64, 0, 0, 0, 1)
                          + image)
            )
            send(request(73, 2, pack("IhhHHI", PIXMAP, 0, 0, 128, 64, 1)))
            depth, pixels = response()
            assert depth[1] == 1 and pixels == image

            # Clip an eight-pixel fill, then toggle just its first four bits.
            send(
                request(59, 0, pack("IhhhhHH", GC, 0, 0, 0, 0, 4, 2))
                + request(56, 0, pack("III", GC, 1 << 2, 1))
                + request(70, 0, pack("IIhhHH", PIXMAP, GC, 0, 0, 8, 2))
                + request(73, 2, pack("IhhHHI", PIXMAP, 0, 0, 8, 2, 1))
            )
            _, clipped = response()
            assert clipped == b"\x0f\0\0\0" * 2
            send(
                request(56, 0, pack("III", GC, 1, 6))
                + request(70, 0, pack("IIhhHH", PIXMAP, GC, 0, 0, 8, 2))
                + request(73, 2, pack("IhhHHI", PIXMAP, 0, 0, 8, 2, 1))
            )
            _, toggled = response()
            assert toggled == bytes(8)

            # Draw a diagonal and copy the pixmap into the visible window.
            send(
                request(56, 0, pack("IIII", GC, (1 << 19) | 1, 3, 0))
                + request(65, 0, pack("IIhhhh", PIXMAP, GC, 0, 0, 3, 3))
                + request(62, 0, pack("IIIhhhhHH", PIXMAP, WINDOW, GC, 0, 0, 3, 4, 8, 4))
                + request(73, 2, pack("IhhHHI", WINDOW, 3, 4, 8, 4, 1))
            )
            _, copied = response()
            assert copied == b"\x01\0\0\0\x02\0\0\0\x04\0\0\0\x08\0\0\0"

            send(request(16, 0, pack("Hxx", 4) + b"TEST"))
            atom_reply, _ = response()
            atom = unpack("I", atom_reply, 8)[0]
            send(
                request(17, 0, pack("I", atom))
                + request(18, 0, pack("IIIBxxxI", WINDOW, atom, 31, 8, 3) + b"abc\0")
                + request(20, 0, pack("IIIII", WINDOW, atom, 31, 0, 8))
            )
            assert response()[1] == b"TEST"
            assert response()[1] == b"abc\0"

            # Xt stores argv in WM_COMMAND, including any Xrm and color options.
            data = bytes(range(180))
            send(
                request(18, 0, pack("IIIBxxxI", WINDOW, atom, 31, 8, len(data)) + data)
                + request(20, 0, pack("IIIII", WINDOW, atom, 31, 0, 60))
                + request(20, 0, pack("IIIII", WINDOW, atom, 31, 30, 60))
            )
            assert response()[1] == data
            assert response()[1] == data[120:]

            def named(opcode, name):
                return request(opcode, 0, pack("IHxx", 3, len(name))
                               + name + bytes(-len(name) % 4))

            # A gray background must survive color lookup on a 1-bit visual.
            send(named(85, b"gray85") + named(92, b"Grey30") + named(85, b"gray100")
                 + request(84, 0, pack("IHHHxx", 3, 0xd9d9, 0xd9d9, 0xd9d9)))
            rgb, _ = response()
            assert unpack("IHHHHHH", rgb, 8) == (1, 0xd9d9, 0xd9d9, 0xd9d9, 0xffff, 0xffff, 0xffff)
            rgb, _ = response()
            assert unpack("HHHHHH", rgb, 8) == (0x4d4d, 0x4d4d, 0x4d4d, 0, 0, 0)
            rgb, _ = response()
            assert unpack("I", rgb, 8) == (1,)
            rgb, _ = response()
            assert unpack("I", rgb, 16) == (1,)

            send(
                request(45, 0, pack("IHxx", FONT, 5) + b"fixed\0\0\0")
                + request(47, 0, pack("I", FONT))
                + request(101, 0, pack("BBxx", ord("a") + 8, 1))
                + request(255, 0)
                + request(43, 0)
            )
            font, metrics = response()
            assert len(metrics) == 28 and unpack("H", font, 12) == (8,)
            _, key = response()
            assert key == pack("I", ord("a"))
            error, _ = response(0)
            assert error[1] == 1 and error[10] == 255
            assert unpack("I", response()[0], 8) == (ROOT,)

            # xterm creates a 1x1 shell and configures it to its character grid.
            terminal = 0x0105
            send(
                request(1, 1, pack("IIhhHHHHII", terminal, ROOT, 0, 0, 1, 1, 0, 1, 2, 2)
                        + pack("I", 1))
                + request(12, 0, pack("IHxxII", terminal, 12, 276, 164))
                + request(14, 0, pack("I", terminal))
                + request(73, 2, pack("IhhHHI", terminal, 273, 162, 3, 2, 1))
                + request(91, 0, pack("III", 3, 0, 1))
            )
            geometry, _ = response()
            assert unpack("HH", geometry, 16) == (276, 164)
            assert response()[1] == b"\x07\0\0\0" * 2
            colors, pixels = response()
            assert unpack("H", colors, 8) == (2,)
            assert pixels == pack("HHHHHHHH", 0, 0, 0, 0, 65535, 65535, 65535, 0)

            def intern(name, only_if_exists=False):
                return request(16, only_if_exists, pack("Hxx", len(name)) + name
                               + bytes(-len(name) % 4))

            # TEST already occupies one slot. Fill the remaining 39 slots.
            for number in range(39):
                send(intern(f"CLIENT_ATOM_{number:02}".encode()))
                assert unpack("I", response()[0], 8) == (atom + number + 1,)
            send(intern(b"CLIENT_ATOM_39") + intern(b"CLIENT_ATOM_38", True)
                 + request(17, 0, pack("I", atom + 39)))
            assert response(0)[0][1] == 11
            assert unpack("I", response()[0], 8) == (atom + 39,)
            assert response()[1] == b"CLIENT_ATOM_38\0\0"

            proc.stdin.close()
            assert proc.wait(timeout=5) == 0
        finally:
            if proc.poll() is None:
                proc.kill()


if __name__ == "__main__":
    executable = sys.argv[1] if len(sys.argv) > 1 else "./uxn-fenster"
    rom = sys.argv[2] if len(sys.argv) > 2 else "x11.rom"
    exercise(executable, rom, "<", b"l")
    exercise(executable, rom, ">", b"B")
    print("X11 little-endian and big-endian ROM sessions: PASS")
