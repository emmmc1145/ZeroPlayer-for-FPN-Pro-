# 串口抓取工具：抓取若干秒日志并打印，用于验证实机行为
# 用法：python serial_capture.py <端口> <秒数> [--no-reset]
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM14"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 10.0
do_reset = "--no-reset" not in sys.argv[3:]

ser = serial.Serial(port, 115200, timeout=0.2)
if do_reset:
    # esptool 的 classic hard reset 时序（本板 USB-UART 自动复位电路）：
    # RTS 拉低 EN 复位，DTR 控制 IO0；先 DTR=True 把 IO0 抬起来再释放 EN，
    # 否则会掉进下载模式（日志只有 "waiting for download"）。
    ser.setDTR(False)
    ser.setRTS(True)
    time.sleep(0.15)
    ser.setDTR(True)    # IO0 -> HIGH，正常启动
    time.sleep(0.1)
    ser.setRTS(False)   # 释放 EN -> 复位结束
    time.sleep(0.1)
    ser.setDTR(False)

deadline = time.time() + seconds
buf = bytearray()
while time.time() < deadline:
    try:
        chunk = ser.read(4096)
    except serial.SerialException:
        # Windows 上偶发 ClearCommError(PermissionError)：串口短暂异常，
        # 重开一次继续抓，避免整个日志丢掉
        try:
            ser.close()
        except Exception:
            pass
        time.sleep(0.2)
        try:
            ser = serial.Serial(port, 115200, timeout=0.2)
        except Exception:
            time.sleep(0.3)
        continue
    if chunk:
        buf.extend(chunk)
try:
    ser.close()
except Exception:
    pass

sys.stdout.write(buf.decode("utf-8", errors="replace"))
