import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()

nl = "\r\n" if "\r\n" in s else "\n"
start_marker = "#if SCAN_SELFTEST" + nl + "static void selftest_scan_open_cb"
start = s.index(start_marker)
end = s.index("#endif" + nl, s.index("selftest_scan_run_cb")) + len("#endif" + nl)
block = s[start:end]
s = s[:start] + s[end:]

anchor = "#if MENU_SELFTEST" + nl + "/** "
i = s.index(anchor)
s = s[:i] + block + nl + s[i:]

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
