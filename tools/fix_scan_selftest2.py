import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()

start = s.index("#if SCAN_SELFTEST\r\nstatic void selftest_scan_open_cb")
end = s.index("#endif\r\n", s.index("selftest_scan_run_cb")) + len("#endif\r\n")
block = s[start:end]
s = s[:start] + s[end:]

# 插到 MENU_SELFTEST 区块之前（文件作用域）
anchor = "#if MENU_SELFTEST"
i = s.index(anchor)
s = s[:i] + block + "\r\n" + s[i:]

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
