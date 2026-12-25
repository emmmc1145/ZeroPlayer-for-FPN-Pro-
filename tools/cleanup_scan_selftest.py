import io

# 1) main.c: SCAN_SELFTEST -> 0
P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()
s = s.replace("#define SCAN_SELFTEST 1", "#define SCAN_SELFTEST 0", 1)
io.open(P, "w", encoding="utf-8", newline="").write(s)

# 2) scan_ui.h: 删掉自测钩子声明
H = r"C:\Users\sunyu\Documents\ESP32-s31\main\ui\scan_ui.h"
h = io.open(H, "r", encoding="utf-8", newline="").read()
h = h.replace(
    "/** \u81ea\u6d4b\u94a9\u5b50\uff1a\u76f4\u63a5\u8dd1\u4e00\u6b21\u626b\u63cf\uff08export_cover=true \u65f6\u540c\u65f6\u5bfc\u51fa\u5c01\u9762\uff09\uff0c\u4ec5\u4f9b\u8c03\u8bd5 */\nvoid scan_ui_test_scan(bool export_cover);\n\n",
    "",
)
h = h.replace(
    "/** \u81ea\u6d4b\u94a9\u5b50\uff1a\u76f4\u63a5\u8dd1\u4e00\u6b21\u626b\u63cf\uff08export_cover=true \u65f6\u540c\u65f6\u5bfc\u51fa\u5c01\u9762\uff09\uff0c\u4ec5\u4f9b\u8c03\u8bd5 */\r\nvoid scan_ui_test_scan(bool export_cover);\r\n\r\n",
    "",
)
io.open(H, "w", encoding="utf-8", newline="").write(h)

# 3) scan_ui.c: 删掉自测函数实现
C = r"C:\Users\sunyu\Documents\ESP32-s31\main\ui\scan_ui.c"
c = io.open(C, "r", encoding="utf-8", newline="").read()
i = c.find("void scan_ui_test_scan(bool export_cover)")
if i >= 0:
    j = c.index("\n}", i) + 2
    c = c[:i] + c[j:]
io.open(C, "w", encoding="utf-8", newline="").write(c)
print("ok")
