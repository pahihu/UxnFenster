#!/usr/bin/env python3
"""Run in the directory with the built Linux emulator; DISPLAY enables GUI test."""
import subprocess, os
from pathlib import Path
exe = str(Path("uxn-fenster").resolve())
env = dict(os.environ)
env.pop("DISPLAY", None)
def run(args, **kw):
    return subprocess.run([exe, *args], capture_output=True, timeout=5, **kw)
assert run(["arith.rom"], env=env).stdout == b"ABCDE\n"
assert run(["echo.rom"], input=b"hello", env=env).stdout == b"hello\n"
# Exercise stdin backpressure with more data than fits in the Console ring.
large_input = b"abcdefghijklmnopqrstuvwxyz" * 2048
assert run(["echo.rom"], input=large_input, env=env).stdout == large_input + b"\n"
assert run(["missing.rom"], env=env).returncode == 1
assert run(["screen.rom"], env=env).returncode == 1
print("Headless arithmetic, stdin, missing ROM and missing display: PASS")
if os.environ.get("DISPLAY"):
    assert run(["-2x", "screen.rom"]).returncode == 0
    print("GUI at 2x: PASS")
