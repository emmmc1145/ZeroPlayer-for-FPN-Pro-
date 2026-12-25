#!/usr/bin/env python3
"""把串口原始字节直接落盘（不做任何解码），避免中文日志被代码页搞坏。

用法：python tools/serial_raw.py COM14 12 out.bin
之后用 UTF-8 解码读：Get-Content -Raw -Encoding UTF8 out.txt
"""
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM14"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 10.0
out = sys.argv[3] if len(sys.argv) > 3 else "serial_raw.bin"

ser = serial.Serial(port, 115200, timeout=0.1)
end = time.time() + secs
buf = bytearray()
while time.time() < end:
    chunk = ser.read(4096)
    if chunk:
        buf.extend(chunk)
ser.close()

with open(out, "wb") as f:
    f.write(buf)
print(f"{len(buf)} bytes -> {out}")
