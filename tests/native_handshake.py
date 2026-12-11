# SPDX-License-Identifier: MIT
"""Real native worker startup and clean exit without loading model weights."""
import struct
import subprocess
import sys

p = subprocess.run([sys.argv[1], "0"], input=struct.pack("<II", 0, 0),
                   stdout=subprocess.PIPE, timeout=60, check=True)
hello = b"roots.native.v1"
expected = struct.pack("<II", 1, len(hello)) + hello + struct.pack("<II", 0, 0)
assert p.stdout == expected, repr(p.stdout)
print("Native worker handshake passed")
