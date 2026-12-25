import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()

# 1) include
if '#include "ui/scan_ui.h"' not in s:
    anchor = '#include "ui/online_ui.h"'
    if anchor in s:
        s = s.replace(anchor, anchor + '\r\n#include "ui/scan_ui.h"', 1)
    else:
        raise SystemExit("include anchor missing")

# 2) 定时器注册
add = ("#if SCAN_SELFTEST\r\n"
       "    lv_timer_create(selftest_scan_open_cb, 8000, NULL);\r\n"
       "    lv_timer_create(selftest_scan_run_cb, 12000, NULL);\r\n"
       "#endif\r\n")
if "selftest_scan_open_cb, 8000" not in s:
    anchor = "#if PLAY_SELFTEST"
    i = s.index(anchor)
    s = s[:i] + add + s[i:]

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
