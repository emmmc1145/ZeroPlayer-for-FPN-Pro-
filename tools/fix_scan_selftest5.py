import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\main.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()

old_open = """static void selftest_scan_open_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    if (lvgl_port_lock(1000)) {
        ESP_LOGI("app", "\u81ea\u6d4b\uff1a\u6253\u5f00\u626b\u63cf\u97f3\u4e50\u9875");
        scan_ui_show();
        lvgl_port_unlock();
    }
}"""
new_open = """static void selftest_scan_open_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    /* 回调本身就跑在 LVGL 任务里（lv_timer_handler 已持锁），再拿锁会超时 */
    ESP_LOGI("app", "\u81ea\u6d4b\uff1a\u6253\u5f00\u626b\u63cf\u97f3\u4e50\u9875");
    scan_ui_show();
}"""

old_run = """static void selftest_scan_run_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    if (lvgl_port_lock(30000)) {
        ESP_LOGI("app", "\u81ea\u6d4b\uff1a\u5f00\u59cb\u626b\u63cf\u5e76\u5bfc\u51fa\u5c01\u9762");
        scan_ui_test_scan(true);
        lvgl_port_unlock();
    }
}"""
new_run = """static void selftest_scan_run_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGI("app", "\u81ea\u6d4b\uff1a\u5f00\u59cb\u626b\u63cf\u5e76\u5bfc\u51fa\u5c01\u9762");
    scan_ui_test_scan(true);
}"""

for a, b in ((old_open, new_open), (old_run, new_run)):
    a_crlf = a.replace("\n", "\r\n")
    b_crlf = b.replace("\n", "\r\n")
    if a_crlf in s:
        s = s.replace(a_crlf, b_crlf, 1)
    elif a in s:
        s = s.replace(a, b, 1)
    else:
        raise SystemExit("pattern not found")

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
