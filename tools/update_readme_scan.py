import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\README.md"
s = io.open(P, "r", encoding="utf-8", newline="").read()

old_row = "| 扫描音乐 | `music_player_rescan()`：清空曲目/目录表后重扫根目录 + 一级子目录，并逐首 `fopen` 自检；结果回显\"扫描完成：N 首（M 个目录）\" | 可用 |"
new_row = "| 扫描音乐 | 进入「扫描音乐」独立页（`ui/scan_ui.c`）：大按钮扫曲库 + 写播放列表，开关控制是否顺带导出封面 | 可用 |"
if old_row not in s:
    raise SystemExit("row not found")
s = s.replace(old_row, new_row, 1)

old_para = ("点\"扫描音乐\"时先 `set_status(\"扫描中…\")` 再 `lv_refr_now(NULL)`，把提示刷出去之后才阻塞扫盘\n"
            "——否则扫盘那几百毫秒里屏幕上什么反馈都没有。")
new_para = ("### 扫描音乐页（`ui/scan_ui.c`）\n"
            "\n"
            "从设置页点「扫描音乐」进入的独立页，纯黑底，与设置页同一套卡片风格：\n"
            "\n"
            "| 元素 | 行为 |\n"
            "| --- | --- |\n"
            "| 大按钮「扫描音乐」 | `music_player_rescan()` 重扫曲库 → `music_player_write_playlist(\"/sdcard/music/playlist.txt\")` 写一行一首 → 底部状态行回报「扫描完成：N 首」 |\n"
            "| 开关「扫描时转码封面」 | 打开后扫描时把内嵌封面导出到 `/sdcard/music/.cover/NNN.jpg`，状态行回报「已导出封面 M 张」；开关状态存 NVS（namespace `audio`，键 `scan_cover`） |\n"
            "| 状态行 / 说明行 | 就地显示进度（「导出封面 12/64…」）与最终结果，不弹全屏提示 |\n"
            "\n"
            "封面提取在 `core/music/cover_extract.c`：把文件头最多 2MB 读进 PSRAM 缓冲，按容器解析标签\n"
            "（MP3/AAC 的 ID3v2.2 `PIC` 与 v2.3/2.4 `APIC`、FLAC 的 `PICTURE` 块），找到 JPEG 起始标记就把这段**原样**写出。\n"
            "不解码音频——走 `espaudiocore` 要真解码一遍，扫 64 首代价太大。M4A/OGG/WAV 的内嵌图暂不处理，直接跳过。\n"
            "\n"
            "实测（2026-12-04，COM14）：`扫描完成：64 首，导出封面 34 张`，整轮约 16 秒（每首要 fopen + 读 2MB 头，慢在 SD 卡）。\n"
            "返回：下滑 / 右滑 / 左上箭头 → 回设置页（`settings_ui_was_from_list()` 记住设置页是从哪个菜单进来的）。\n"
            "\n"
            "> 扫描期间会持 LVGL 锁做阻塞扫盘，所以按钮回调里先 `lv_refr_now(NULL)` 把「扫描中…」刷出去，\n"
            "> 每个文件导出前也刷一次进度；否则几十秒里屏幕上没有任何反馈。")
if old_para not in s:
    raise SystemExit("para not found")
s = s.replace(old_para, new_para, 1)

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
