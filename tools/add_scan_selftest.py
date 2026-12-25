import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()

if "SCAN_SELFTEST" not in s:
    s = s.replace(
        "#define MENU_SELFTEST 0",
        "#define MENU_SELFTEST 0\r\n"
        "/* \u4e34\u65f6\u81ea\u6d4b\uff1a\u5f00\u673a 8 \u79d2\u6253\u5f00\u626b\u63cf\u97f3\u4e50\u9875\uff0c12 \u79d2\u8dd1\u4e00\u6b21\u626b\u63cf\u5e76\u5bfc\u51fa\u5c01\u9762 */\r\n"
        "#define SCAN_SELFTEST 1",
        1,
    )

hook = """#if SCAN_SELFTEST
static void selftest_scan_open_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    if (lvgl_port_lock(1000)) {
        ESP_LOGI("app", "\\u81ea\\u6d4b\\uff1a\\u6253\\u5f00\\u626b\\u63cf\\u97f3\\u4e50\\u9875");
        scan_ui_show();
        lvgl_port_unlock();
    }
}

static void selftest_scan_run_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    if (lvgl_port_lock(30000)) {
        ESP_LOGI("app", "\\u81ea\\u6d4b\\uff1a\\u5f00\\u59cb\\u626b\\u63cf\\u5e76\\u5bfc\\u51fa\\u5c01\\u9762");
        scan_ui_test_scan(true);
        lvgl_port_unlock();
    }
}
#endif

"""
hook = hook.encode().decode("unicode_escape") if False else hook.replace("\\\\u", "\\u")
hook = hook.replace("\\u81ea\\u6d4b\\uff1a\\u6253\\u5f00\\u626b\\u63cf\\u97f3\\u4e50\\u9875", "\u81ea\u6d4b\uff1a\u6253\u5f00\u626b\u63cf\u97f3\u4e50\u9875")
hook = hook.replace("\\u81ea\\u6d4b\\uff1a\\u5f00\\u59cb\\u626b\\u63cf\\u5e76\\u5bfc\\u51fa\\u5c01\\u9762", "\u81ea\u6d4b\uff1a\u5f00\u59cb\u626b\u63cf\u5e76\u5bfc\u51fa\u5c01\u9762")

marker = "static void selftest_online_search_cb(lv_timer_t *t)"
if "selftest_scan_open_cb" not in s:
    i = s.index(marker)
    s = s[:i] + hook + s[i:]

tail = "#endif /* MENU_SELFTEST */"
if "lv_timer_create(selftest_scan_open_cb" not in s:
    s = s.replace(
        tail,
        tail + "\r\n\r\n#if SCAN_SELFTEST\r\n"
        "    lv_timer_create(selftest_scan_open_cb, 8000, NULL);\r\n"
        "    lv_timer_create(selftest_scan_run_cb, 12000, NULL);\r\n"
        "#endif",
        1,
    )

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
