import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()

block_lf = ("#if SCAN_SELFTEST\n"
            "    lv_timer_create(selftest_scan_open_cb, 8000, NULL);\n"
            "    lv_timer_create(selftest_scan_run_cb, 12000, NULL);\n"
            "#endif\n")
block = block_lf.replace("\n", "\r\n")

# 去掉文件顶部误插的那一份
s = s.replace(block, "", 1)
if block_lf in s:
    s = s.replace(block_lf, "", 1)

idx = s.index("selftest_play_cb, 15000")
cut = s.rindex("#if PLAY_SELFTEST", 0, idx)
s = s[:cut] + block + s[cut:]

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
