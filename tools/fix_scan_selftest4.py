import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
lines = io.open(P, "r", encoding="utf-8", newline="").read().splitlines(keepends=True)

# 找到 "#if SCAN_SELFTEST" 且下一行含 selftest_scan_open_cb 的位置
start = None
for i in range(len(lines) - 1):
    if lines[i].strip() == "#if SCAN_SELFTEST" and "selftest_scan_open_cb" in lines[i + 1]:
        start = i
        break
if start is None:
    raise SystemExit("block start not found")

end = start
while lines[end].strip() != "#endif":
    end += 1
block = lines[start:end + 1]
del lines[start:end + 1]

# 插到 "#if MENU_SELFTEST" 第一处之前
ins = next(i for i, l in enumerate(lines) if l.strip() == "#if MENU_SELFTEST")
lines[ins:ins] = block

io.open(P, "w", encoding="utf-8", newline="").write("".join(lines))
print("ok")
