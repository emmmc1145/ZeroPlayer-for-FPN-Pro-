# ESP32-S31 + LVGL 8.4.0 基础显示

POD NANO S31（ESP32-S31）上的最小可运行 LVGL 8.4.0 显示工程：CO5300 4 线 QSPI
AMOLED（460×460，窗口 X 偏移 10），RGB565，双缓冲部分刷新，40MHz QSPI 时钟。

> **版本说明：** 工程最初用 LVGL 9.6.0，后按需求整体降回 **8.4.0**（`components/lvgl` 来自
> ESP 组件仓库的 8.4.0 包）。降级要点见下面「LVGL 9.6 → 8.4 降级说明」；文中提到
> 9.6 专有 API（PPA 渲染器、`lv_draw_buf_*`、`lv_binfont_*` 等）的段落是历史记录，
> 当前代码已改走 8.4 接口（见 `main/core/ui/lvgl_compat.h`）。此外移植层已改为
> 官方 `espressif/esp_lvgl_adapter`（见「LVGL 9.6 → 8.4 降级说明」），文中
> `lvgl_port.c` 自写移植层时期的 `alloc_bufs()` / `psram_lines` / `lvgl_port_flush_ready_cb`
> 等实现细节也属于历史记录。

## LVGL 9.6 → 8.4 降级说明

- **兼容层**：业务代码仍保留 9.x 风格名字（`lv_obj_delete`、`lv_image_set_src`、
  `lv_label_set_long_mode` 的 `LV_LABEL_LONG_MODE_*` 等），由 `main/core/ui/lvgl_compat.h`
  用 `static inline` 映射到 8.4 的真实 API；`main/CMakeLists.txt` 用
  `-include` 强制包含它，每个 .c 不用手写 include。之所以用内联而不是宏，是因为很多
  调用传的是运行期求值的 bool（`lv_obj_set_clickable(cell, enabled)`）。
- **移植层** `main/core/ui/lvgl_port.c`：改用官方 `espressif/esp_lvgl_adapter`（0.4.3，
  源码 vendored 到 `components/esp_lvgl_adapter/`）。适配器负责 `lv_init()`、tick
  （`esp_timer` 周期回调 `lv_tick_inc()`，所以 **不能再开 `CONFIG_LV_TICK_CUSTOM`**）、
  LVGL 任务、显示注册、PSRAM 双缓冲和递归锁；本文件只做面板接入、脏区对齐、触摸
  输入（含 INT 立即唤醒）、手势判定与锁包装。`lv_disp_drv_t` / `lv_disp_draw_buf_t`
  / `lv_indev_drv_t` 那套自写初始化已删除。
- **适配器补丁**（都在 `components/esp_lvgl_adapter/` 内）：
  - `CMakeLists.txt`：本地 `esp_lcd_touch` 组件不在 `espressif__*` 名下时回退用
    `esp_lcd_touch`；`esp_driver_ppa` 除了 esp32p4 也给 esp32s31（`SOC_PPA_SUPPORTED`）；
    `lvgl` 是本地组件没有 `COMPONENT_VERSION`，从 `lvgl.h` 读版本号选 v8 bridge；本地
    LVGL 8.4 默认关 DMA2D（`ESP_LV_ADAPTER_DMA2D_SUPPORTED` 宏）。
  - `src/display/bridge/v8/lvgl_bridge_v8.c`：`display_bridge_v8_flush_default()` 补了
    RGB565 字节交换（CO5300 要大端）与 `display_cache_msync_range(..., C2M)`（PSRAM
    绘制缓冲经 GDMA 读前必须回写 cache），否则花屏/旧帧。
  - v8 bridge 在 `SOC_PPA_SUPPORTED` 下按需注册 PPA 硬件资源（S31 可用）。
- **FreeType** `main/core/ui/font_ttf.c`：8.4 用 `lv_freetype_init(max_faces, max_sizes,
  max_bytes)` + `lv_ft_font_init(lv_ft_info_t*)` / `lv_ft_font_destroy()`，没有
  `lv_freetype_font_create()`。
- **列表字体**：FreeType 直接加载 TF 卡上的 TTF，正文和标题共享字体文件，不需要 `ui26.bin`。
- **删活动屏幕的语义**：9.6 删掉当前活动屏后会自动顶上来一块屏；8.4 只是把
  `disp->act_scr` 置 NULL，紧接着 `lv_scr_load()` 里的 `lv_obj_set_pos(lv_scr_act(), 0, 0)`
  直接空指针崩溃（实测"进入列表页闪退"就是这个）。`lvgl_compat.h` 的 `lv_obj_delete`
  已补上：删的是活动屏且是屏幕对象时，先把另一块屏（没有就新建一块空白屏）`lv_scr_load`
  上去再删，等价于 9.6 的行为。
- **不存在的东西**：8.4 没有 PPA 渲染器、没有 `lv_draw_buf_*` 体系，所以
  `core/ui/lvgl_font_mem.c` 已删除（字形缓冲回 PSRAM 的优化只在 9.6 成立），
  PPA 相关配置/日志已移除；绘制缓冲仍按 `psram_lines` 放在 PSRAM（8.4 的
  `lv_disp_draw_buf_init` 直接接收缓冲区指针）。
- **配置**：`sdkconfig.defaults` / `sdkconfig` 的 LVGL 段已换成 8.4 选项
  （`CONFIG_LV_COLOR_DEPTH_16`、`CONFIG_LV_DISP_DEF_REFR_PERIOD=16`、
  `CONFIG_LV_MEM_CUSTOM`、`CONFIG_LV_USE_FREETYPE` +
  `CONFIG_LV_FREETYPE_CACHE_SIZE=262144`、`CONFIG_LV_USE_FS_STDIO` +
  `CONFIG_LV_FS_STDIO_CACHE_SIZE=8192`、`CONFIG_LV_FONT_FMT_TXT_LARGE` 等；
  `CONFIG_LV_TICK_CUSTOM` 保持关闭，节拍由适配器的 esp_timer 回调提供）。

## 目录结构

```
ESP32-s31/
├── CMakeLists.txt                  # 顶层工程，IDF_TARGET=esp32s31
├── sdkconfig.defaults              # PSRAM 200MHz / 320MHz CPU / LVGL 裁剪
├── partitions.csv                  # nvs + phy_init + factory(3MB)
├── hw_pod_nano_s31_v1_开发者硬件说明.md
├── components/
│   ├── lvgl/                       # LVGL 8.4.0 源码（作为 IDF 组件，已打 FreeType 补丁）
│   │   ├── examples/ demos/        # 占位空目录（esp.cmake 会无条件加进 include 路径）
│   ├── esp_lvgl_adapter/           # 官方 esp_lvgl_adapter 0.4.3（vendored，v8 bridge + S31/QSPI 补丁）
│   ├── esp_lcd_qspi_amoled/        # CO5300 QSPI 面板驱动（本地组件）
│   ├── esp_lcd_touch/              # 触摸控制器公共层（本地组件）
│   ├── esp_lcd_touch_cst820/       # CST820 触摸驱动（本地组件）
│   └── espaudiocore/               # 多格式音频解码（WAV/MP3/AAC/FLAC/Vorbis/Opus/WavPack）
└── main/
    ├── main.c                      # app_main：屏 → LVGL → 首帧 → 触摸 → SD → TTF → 播放器 → 音频 → 按键
    ├── Kconfig.projbuild           # SD 卡 / 字体 / 音频播放 三个菜单
    ├── idf_component.yml           # 托管依赖：espressif/freetype
    ├── core/hardware/display.[ch]  # QSPI 总线 + 面板初始化 + 亮度
    ├── core/hardware/sd_card.[ch]  # SDMMC 4-bit 挂载 / 容量 / 卡 ID / 吞吐自测
    ├── core/hardware/touch.[ch]    # I²C0 总线 + CST820 触摸（总线句柄对外公开）
    ├── core/hardware/keys.[ch]     # GPIO61 下键 + AXP2101 电源键（轮询消抖）
    ├── core/hardware/audio/        # I2S1 + CS43131 DAC
    ├── core/music/music_player.[ch]# 扫曲目 / 切歌 / 播放状态 / 进度回填 / 命令队列
    ├── core/music/cover_art.[ch]   # 内嵌封面 → 460x460 RGB565 画布（esp_new_jpeg 软解）
    ├── core/music/lyrics.[ch]      # .lrc 侧车文件解析（时间轴 / offset / ti 标题）
    ├── core/music/volume_control.[ch]# 音量档位 → CS43131 硬件音量（可配 dB 行程 + PCM 静音）+ 弹侧边音量条
    ├── core/ui/lvgl_port.[ch]      # LVGL 移植层（tick/缓冲/flush/触摸输入/任务/锁）
    ├── core/ui/font_ttf.[ch]       # 扫 /sdcard/fonts 选 .ttf 并建 FreeType 字体
    ├── ui/app_ui.[ch]              # 开机界面（文字、呼吸圆环、RGB 色块、运行秒数、SD 状态）
    ├── ui/player_ui.[ch]           # 播放器主界面（歌名+格式行/进度条/上一首/播放/下一首/循环/菜单）
    ├── ui/press_feedback.[ch]      # 按钮按压反馈（缩放 + 压暗，样式过渡实现）
    ├── ui/lyrics_ui.[ch]           # 歌词页（右滑进入，原封面 + 50% 黑遮罩 + TTF 歌词 11 行窗口）
    ├── ui/list_ui.[ch]             # 歌曲列表页（主菜单进入：音乐库 / 歌单，纯黑底整宽页签 + 圆角卡片行）
├── ui/menu_ui.[ch]             # 网格菜单（上划进入，3×3：本地音乐/在线音乐/设置/启动模式…）
├── ui/menu_list_ui.[ch]        # 大列表菜单（左滑进入：播放队列/本地音乐/设置）
├── ui/settings_ui.[ch]         # 播放设置页（音量 / 界面 / 时间调节 / Wi-Fi 设置；网格菜单的「设置」格）
├── ui/settings_volume_ui.[ch]  # 设置 → 音量（主音量 + 最大/最小 dB，按键调当前选中行）
├── ui/scan_ui.[ch]             # 音乐扫描页（左滑菜单第三项：扫描曲库 / 预渲染封面）
├── ui/settings_display_ui.[ch] # 设置 → 界面：歌词背景三选一（分段选项卡）
├── ui/font_menu_30.c           # 内置 30px 取模黑体（菜单/设置页文字，不读 SD 卡）
    ├── ui/volume_ui.[ch]           # 侧边音量条（lv_layer_top，1.6 秒淡出）
    ├── ui/font_lyrics_26.[ch]      # 歌词位图字体（26px bpp2 未压缩，GB2312 一级汉字 3760 字形）
    └── ui/font_demo.[ch]           # TTF 24px 字形演示页（中英文混排，备用）
```

## 引脚（来自硬件说明）

| 信号 | GPIO | 说明 |
| --- | --- | --- |
| VCI_EN | 44 | 屏电源使能，高有效；上电须先拉低 10ms → 拉高 → 等 120ms |
| RESET | 36 | 面板复位 |
| CS | 37 | 片选 |
| SCK | 38 | QSPI 时钟 |
| DATA0-3 | 39 / 40 / 42 / 43 | 4 线数据 |
| TE | 35 | 撕裂信号（本工程未使用） |

总线 = SPI2（`SPI2_HOST`），Mode0，40MHz。面板分辨率 460×460，面板内 RAM 起始列
是 10，因此初始化后必须 `esp_lcd_panel_set_gap(panel, 10, 0)`。

## SD 卡

SDMMC 4-bit，走 IOMUX 默认脚（与硬件说明 §8 一致）：

| 信号 | GPIO | 信号 | GPIO |
| --- | --- | --- | --- |
| CLK | 24 | CMD | 25 |
| D0 | 20 | D1 | 21 |
| D2 | 22 | D3 | 23 |

**速率取 40MHz（High Speed），这就是这块板的物理天花板**：再往上只有 UHS-I
SDR50/104，需要 1.8V 信号电平与外部电源切换电路，硬件说明明确写"不使用 UHS 模式"，
所以 `CONFIG_SD_CARD_MAX_FREQ_KHZ` 的上限锁在 40000。挂载时按
`40000 → 20000` 自动降频重试（卡不支持高速也不会卡死）。

实测（SanDisk 15GB，4-bit @ 40MHz）：顺序读 **13,374 KB/s**（512KB / 38ms），约合
理论带宽 20MB/s 的 67%，与 `sdmmc_read_sectors` 单块轮询方式相符。

挂载点 `/sdcard`；无卡或挂载失败只打 WARN，不影响开机画面。

## TTF 字体（FreeType）

开机流程第 6 步：SD 卡挂载成功后扫描 `/sdcard/fonts`，挑一个 `.ttf` 用 FreeType
以 **24px** 渲染整页中英混排演示（`ui/font_demo.c`）。

| 配置项 | 默认 | 说明 |
| --- | --- | --- |
| `CONFIG_FONT_TTF_DIR` | `/sdcard/fonts` | 字体目录 |
| `CONFIG_FONT_TTF_NAME` | 空 | 指定文件名；空则自动挑 |
| `CONFIG_FONT_TTF_SIZE` | 24 | 字号（px） |

自动挑选按中文覆盖度打分：`sourcehan*`/`droidsansfallback` 60、含 `cjk` 50、
`msyh`/`yahei` 40、`simhei`/`hei`/`han` 30、`notosans` 20、`song`/`serif` 10；
同分取文件名排序靠前者。

几个必须知道的点：

- **不需要开 `LV_USE_FS_STDIO`/`LV_USE_FS_FATFS`**：FreeType 自己用 `fopen()` 打开
  ttf（`lv_freetype.c` 里 `FT_New_Face()`），LVGL 的 fs 驱动与它无关，直接给
  `/sdcard/...` 绝对路径即可。
- **主任务栈必须 16KB、LVGL 任务栈必须 20KB**：`app_main → lv_refr_now → LVGL 绘制
  → FreeType 光栅化`这条链超 8KB，8KB 时会溢出写坏 `.bss` 里的 esp_pm/task_wdt
  静态量；光栅化器还有一个渲染池（见下面第 2 个坑，已从 16KB 压到 4KB）。
- **`LV_USE_BUILTIN_MALLOC` 要关掉，用 `LV_USE_CLIB_MALLOC`**：内置池是固定的
  `LV_MEM_SIZE`（内部 RAM），FreeType 打开 CJK 字库要缓存 cmap/hmtx，几 MB 的字体
  很容易把池吃光 → `LV_ASSERT_MALLOC` → panic。CLIB 模式下 `LV_MEM_SIZE` 不起作用。
- **`env_support/cmake/esp.cmake` 打了补丁**：托管组件 `espressif__freetype` 只做
  `idf_component_register()` 并 `INTERFACE` 链接上游 `freetype` 目标，头文件目录
  传不到 LVGL 的编译命令，会报 `ft2build.h: No such file or directory`。补丁就是
  `target_link_libraries(${COMPONENT_LIB} PRIVATE freetype)`。
  **改了这个 cmake 必须 `idf.py reconfigure`**，普通 build 不会重跑 CMake。
- 字形缓存 `LV_FREETYPE_CACHE_FT_GLYPH_CNT=64`，与 LVGL 内置池
  `LV_MEM_SIZE=131072` 共用内部 RAM；再调大要同时看内部 RAM 余量。
- **LVGL 8.4 下字形缓存是 FTC 按字节算的，预算必须 ≤ 内部堆余量**：
  `CONFIG_LV_FREETYPE_CACHE_SIZE=49152`（48KB），并且 `font_ttf.c` 的
  `lv_freetype_init(4, 8, CONFIG_LV_FREETYPE_CACHE_SIZE)` 与它保持一致。
  曾经写成 256KB（内部堆只剩 ~135KB）又让 `glyph_prewarm` 预热 69 个曲名，
  缓存把内部 RAM 吃光 → 解码任务栈（12KB）/ I2S DMA 描述符 / SD DMA 缓冲分配失败，
  表现为"连续切歌后解码失败"。8.4 下 `glyph_prewarm` 直接是空实现，字形按需光栅化。
- 字体加载失败只 `LOGW`，保留原 `app_ui` 界面，不会黑屏。

## 播放器主界面（`ui/player_ui.c`）

开机流程第 7 步 `player_ui_show()` 切到 460×460 播放器界面，纯矢量 + LVGL 内置
符号字形，不依赖字库，没插卡也能显示：

| 元素 | 实现 | 说明 |
| --- | --- | --- |
| 歌名 | 顶部居中标签，纯白 `0xFFFFFF`，**28px**（`font_ttf_get_heading()`），宽 412、**定高 `TITLE_H 38`**、`LV_LABEL_LONG_MODE_DOTS` | `player_ui_set_track_info()`；定高是为了长歌名只占一行，不往下压副行 |
| 格式 \| 采样率 \| 位深 | 歌名下方浅灰 `0x9AA4B4`，**Montserrat 26**，`META_Y 86` | 例：`MP3 \| 48.0 kHz \| 16 bit`，起播后由解码器回报 |
| 上一首 / 下一首 | `LV_SYMBOL_PREV` / `LV_SYMBOL_NEXT`，Montserrat 40 | 可点击（点击区外扩 28px），切歌 |
| 播放按钮 | 100px 白色空心圆环（2px 描边）+ 白色播放/暂停图标 | 按下 80ms 缩至约 90% 并淡入白色底光，松开 160ms 恢复透明 |
| 时间 | 左右两个 Montserrat 20 标签，`LV_ALIGN_TOP_LEFT/RIGHT` | `player_ui_set_time()` |
| 进度条 | 412×6 胶囊底（灰 `0x3A3F4B`）+ 内部已播放条（`0xC8D2E8`） | `player_ui_set_progress(0..100)` |
| 循环 / 本地菜单 | `LV_SYMBOL_LOOP` / `LV_SYMBOL_BARS`，Montserrat 32 | 距左右边各 44px |

顶部两行的数据来源（`music_player.c` 的 `apply_track_info()`，在 LVGL 定时器里刷）：
- **格式**取文件名扩展名大写（`format_name()`），不靠解码器——`xxx.mp3` → `MP3`。
- **采样率 / 位深**只在复制到音频管道后才准，用 `espaudiocore_get_format(&rate,&ch,&bits)`；
  起播瞬间先显示 `MP3 · 读取中…`，解码器一打开就换成 `MP3 · 48.0 kHz · 16 bit`
  （`s_info_dirty` 标志驱动，最多晚一拍 100ms）。
- 采样率格式化避免浮点：`rate/1000` 与 `(rate%1000)/100` 拼成 `48.0`，不拉软浮点 printf。


点击播放进度条可在原位放大，左右拖动时只显示目标时间，松手后跳转，暂停状态保持不变。再次点击进度条或空白处收起；歌词使用跳转后的播放时钟。本地文件和已缓存后重新播放的在线文件可跳转，未缓存的顺序流不支持随机定位。

进度条底色必须是**中性灰**：它表示"还没播到的那一段"，蓝紫色会让整条读起来像已经满了。
上层通过 `player_ui_set_action_cb()` 注册动作回调，界面本身不碰音频状态。

### 点背景收起控制层（沉浸看封面）

所有控件都挂在容器 `s_ui` 下（封面图与蒙版不在里面，它们属于背景），点屏幕空白处整体淡出、
再点一下淡入：

- 屏幕 `s_scr` 设成 `clickable` 并接 `LV_EVENT_CLICKED`。按钮/上一首/下一首这些可点对象会先
  把点击消费掉，只有落在空白处的点击才冒到屏幕 → 天然实现了"点背景才切换"
- 淡入淡出用 `lv_anim` 改容器的 `LV_STYLE_OPA`（180ms）：透明度小于 255 时 LVGL 会把整棵
  子树先合成一层再统一变透明，所以是整体渐隐而不是逐个控件闪
- 淡出动画结束后才 `lv_obj_set_hidden(s_ui, true)`，避免继续绘制；唤出时先 unhide 再从全透明开始
- 封面上的黑色蒙版（`SCRIM_OPA=LV_OPA_50`）**跟着一起淡**：收起控制层时它淡到全透明，否则封面会整张发灰、
  像隔了层玻璃；唤出时再压回去，白色图标才在亮封面上看得清
- 顶部提示条（解码失败）挂在**屏幕**上而不是控制层，控制层收起时错误提示照样看得到

### 按压反馈（`ui/press_feedback.c`）

三个可点按钮（上一首 / 播放 / 下一首）都挂了 `press_feedback_attach()`：

| 参数 | 值 | 说明 |
| --- | --- | --- |
| 按下缩放 | 244/256 ≈ 95% | 再小就像"抖了一下"，不像"按下去" |
| 按下不透明度 | `LV_OPA_80` | 缩放 + 轻微压暗 |
| 进入时长 | 90ms `ease_out` | 跟手 |
| 回弹时长 | 130ms `ease_out` | 稍慢，显得有余量 |

实现用的是 LVGL 样式过渡（`lv_style_transition_dsc_t` + `LV_STATE_PRESSED` 选择器），
不是手写 `lv_anim`：状态切换时 LVGL 自己插值，手指滑出按钮（`PRESS_LOST`）时
会自然回弹，不会卡在中间值。缩放必须先把 pivot 设成 `LV_PCT(50)`，
LVGL 默认 pivot 是左上角，不改的话按钮会朝右下"缩进去"，看着像位移。

## 两个菜单（`ui/menu_ui.c` 网格 / `ui/menu_list_ui.c` 大列表）

播放页有两个手势入口，各进一个菜单，**互不替代**：

| 手势 | 进入 | 返回 |
| --- | --- | --- |
| **上划** | 3×3 网格菜单 `menu_ui` | 下滑或右滑回播放页 |
| **右滑** | 大列表菜单 `menu_list_ui` | 左滑回播放页 |
| 左滑 | 歌词页 | 右滑退出 |

**全局下滑**打开快捷面板，上划或点底部横条收起。显示时间、电量和歌曲，可切歌、暂停、调亮度和音量，齿轮进入设置。网格菜单下滑只返回播放页，滚动列表（本地曲库、播放队列、在线搜索结果、Wi-Fi 网络）和滑条拖动不触发面板。

> 例外：**本地音乐 / 播放列表页**上下滑只滚动列表，不触发返回，退出用左上返回键或右滑。

### 3×3 网格菜单（上划）

| 行 | 格子（可点 · 不可点） |
| --- | --- |
| 1 | 本地音乐 · 在线音乐 · 设置 |
| 2 | 图片（占位） · 视频（占位） · 文件传输（占位） |
| 3 | 蓝牙（占位） · 存储（占位） · 启动模式 |

开机默认显示播放列表，不自动播放。右下角「启动模式」可选播放列表、本地音乐、播放页或主菜单。点击选项保存至 NVS（`ui/start_page`），下次开机生效，不影响当前播放。播放页右滑的大列表菜单仍可进入播放列表。

占位格压暗且 `clickable=false`，后续接功能时把 `make_cell(...)` 的 `enabled` 改 `true`
再传回调即可。

| 参数 | 值 | 说明 |
| --- | --- | --- |
| `CELL_W` / `CELL_H` | 132 / 124 | 3 列 × 3 行 |
| `CELL_GAP` | 10 | 格子间距 |
| `GRID_X` | 22 | `(460 - 3*132 - 2*10) / 2`，左右对称 |
| `GRID_Y` | `HEAD_H + 4` = 60 | 三行铺到 452，底部留 8 |
| `CELL_RADIUS` | 18 | 与列表卡片同一套圆角 |

> 格子宽用 132（早期是 124）是为了放下 30px 的四字标题（"播放队列" / "在线音乐" = 120px）。

### 大列表菜单（左滑）

一列三个大卡片：播放队列 / 本地音乐 / 音乐扫描。

| 参数 | 值 | 说明 |
| --- | --- | --- |
| `ROW_W` / `ROW_H` | 412 / 96 | 一列三行，左右各留 24 |
| `ROW_GAP` | 18 | 卡片间距 |
| `ROW_RADIUS` | 20 | 比列表卡片略圆 |
| `LIST_Y` | `HEAD_H + 8` = 80 | 三行铺到 404，底部留 56 |

### 两个菜单共用的行为

| 项 | 图标 | 去哪 |
| --- | --- | --- |
| 播放队列 | `LV_SYMBOL_LIST` | 歌曲列表页（`list_ui_show_queue_from(LIST_ORIGIN_GRID_MENU)` 等），停在正在播的那首 |
| 本地音乐 | `LV_SYMBOL_AUDIO` | 歌曲列表页（`list_ui_show_from(NULL, ...)`），只列文件夹 |
| 在线音乐（仅网格） | `LV_SYMBOL_WIFI` | 在线音乐页（Wi-Fi + 网易云接口） |
| 音乐扫描（仅左滑） | `LV_SYMBOL_REFRESH` | 音乐扫描页（`ui/scan_ui.c`），退出回左滑菜单 |
| 设置（仅网格，标题「播放设置」） | `LV_SYMBOL_SETTINGS` | 播放设置页（`ui/settings_ui.c`）：音量 / 界面 / 时间调节 / Wi-Fi 设置 |
| 文件传输（仅网格） | `LV_SYMBOL_FILE` | 占位：底部弹一条「文件传输（USB 存储）：待接入」 |

"播放队列"和"本地音乐"进的是**同一个列表页**，差别只有两处：

1. 内容：`list_ui_show_queue*()` 置 `s_queue_mode = true`，列播放列表里的曲目并按 `music_player_playlist_pos_of()`
   滚到正在播的那首（往上留一行，不贴顶）；`list_ui_show*()` 列曲库，第一层只有文件夹。
2. 多选确认：本地音乐是"加入播放列表"（`music_player_playlist_append`），播放列表是"移除"（`music_player_playlist_remove`）。

### 播放列表存在卡上（`/sdcard/music/.playlist.txt`）

播放列表**不再只活在 RAM 里**：

- 每次增 / 删 / 清空后 `playlist_save()` 立刻整表重写，一行一首**完整路径**（UTF-8）。
- 开机 `scan_library()` 扫完曲库后 `playlist_load()`：**存路径而不是下标**——扫描顺序会变（FAT 目录项顺序、增删文件），
  下标一失效整张表就指向别的歌了。路径匹配不上的（文件被删/改名）跳过并 `ESP_LOGW` 汇总条数。
- **文件存在就以文件为准**，哪怕是空表：用户把列表删空是明确意图，下次开机不该又冒出"全部曲目"。
  只有文件不存在（首次开机 / 手动删掉）才回落到"全部曲目按扫描顺序"。
- 重新扫描走同一条路：`playlist_reset_all()` 先铺全曲，再 `playlist_load()` 覆盖。

### 多选的底色为什么按"行下标"存

虚拟列表每行只知道自己的行号，问的是 `sel_flags[row]`；而 `s_sel[]` 是按**曲目下标**记的。
子目录视图里第 3 行可能是第 17 首，直接拿曲目号去问就把高亮刷到别的行上了（表现为"勾了没颜色 / 颜色跑到别的卡上"）。
修法是 `sync_item_sel()`：每次刷新前把 `s_sel[]` 按 `s_items[i].kind/idx` 摊平成 `s_item_sel[ITEM_MAX]`，
再交给 `virtual_list_set_select()`。勾选状态本身仍按曲目下标保存，所以跨目录、跨视图都一致。

两页左上角都有**返回键**（`LV_SYMBOL_LEFT`，`ext_click_area=20`），按进来时的入口回退：
`list_ui_show_from(cover, LIST_ORIGIN_GRID_MENU | LIST_ORIGIN_LIST_MENU | LIST_ORIGIN_PLAYER)`
记住 `s_origin`，返回时分别是回网格菜单 / 回大列表 / 回播放页。**左滑不再离开这一页**（只有右键和返回键能走），
**上下滑只滚动列表，不触发返回**（列表页靠竖向拖动滚动，竖滑当返回会和滚动打架），多选模式下左右滑只退多选。

设置页会记住从哪一级菜单进来（`settings_ui_show_from(bool from_list)`），
退出时回原菜单而不是固定回网格。

### 播放设置页（`ui/settings_ui.c`）

网格菜单的「设置」格进来，标题为「播放设置」，共四行：

| 项 | 现在做什么 | 状态 |
| --- | --- | --- |
| 音量 | 进入「音量」独立页（`ui/settings_volume_ui.c`），三行：主音量 / 最大 dB / 最小 dB | 可用 |
| 界面 | 进入「界面」独立页（`ui/settings_display_ui.c`），歌词背景三选一 | 可用 |
| 时间调节 | 调整北京时间的年月日、时分，保存时秒数归零 | 可用 |
| Wi-Fi 设置 | 与在线音乐共用扫描和配网页，关闭后返回各自入口 | 可用 |

曲库扫描（原来也在这页）搬到了**左滑菜单的「音乐扫描」**；文件传输搬到了**网格的「文件传输」格**（占位）。
这样两个菜单各自只放自己那条路用得上的东西。

### 音乐扫描页（`ui/scan_ui.c`）

左滑大列表菜单 →「音乐扫描」直达的独立页（标题「音乐扫描」），纯黑底，与播放设置页同一套卡片风格：

| 元素 | 行为 |
| --- | --- |
| 大按钮「扫描音乐」 | `music_player_rescan()` 重扫曲库 → `music_player_write_playlist("/sdcard/music/playlist.txt")` 写一行一首 → 底部状态行回报「扫描完成：N 首」 |
| 开关「扫描时预渲染封面」 | 打开后扫描时把内嵌封面直接解码成 460x460 RGB565，写到**每首曲目所在目录的** `.cover/<文件名>.raw`（每张 423,200 字节）；状态行回报「已预渲染封面 M 张」；开关状态存 NVS（namespace `audio`，键 `scan_cover`） |
| 状态行 / 说明行 | 就地显示进度（「预渲染封面 12/64…」）与最终结果，不弹全屏提示 |

**入口只有一条**：左滑大列表菜单 → 音乐扫描；退出直接回左滑菜单页（`scan_ui_show_from(true)`，不进播放设置页）。

封面提取在 `core/music/cover_extract.c`：把文件头最多 2MB 读进 PSRAM 缓冲，按容器解析标签
（MP3/AAC 的 ID3v2.2 `PIC` 与 v2.3/2.4 `APIC`、FLAC 的 `PICTURE` 块），找到 JPEG 起始标记就把这段**原样**写出。
不解码音频——走 `espaudiocore` 要真解码一遍，扫 64 首代价太大。M4A/OGG/WAV 的内嵌图暂不处理，直接跳过。


**为什么是 raw 而不是 jpg**：播放页不会读 `.jpg`。切歌时如果没有预渲染文件，
就要现场跑 `esp_new_jpeg` 解码内嵌封面（500² 108ms / 800² 227ms / 2048² 1033ms）再裁方缩放。
预渲染文件把这一步提前到扫描时：开机后切歌只需 `fread` 423,200 字节（约 20~40ms），
且命中后不再解一次内嵌 JPEG（`cover_art_on_meta()` 开头 `if (s_raw_hit) return;`）。

**路径必须对上**：`cover_art.c` 按 `<曲目目录>/.cover/<文件名>.raw` 查找（`build_raw_path()`），
所以 `scan_ui.c` 也要写到同一个位置——曾经统一写在 `music/.cover/` 导致一律命中不上。

实测（2026-12-04，COM14，`SCAN_SELFTEST` 自测）：

```
I (46750) scan_ui: 扫描完成：64 首，预渲染封面 34 张
I (51684) cover: 封面直接取自预渲染文件：/sdcard/music/音乐/.cover/The Other Side Of Paradise (Explicit)-Glass+Animals.flac.raw
```

实测（2026-12-04，COM14）：`扫描完成：64 首，预渲染封面 34 张`，整轮约 28 秒（每首要 fopen + 读 2MB 头，再加 34 张封面解码，大头在 SD 读写）。
返回：右滑 / 左上箭头 → 按上表"入口决定出口"（`s_from_list` 记住是为哪条路进来的）。

> 扫描期间会持 LVGL 锁做阻塞扫盘，所以按钮回调里先 `lv_refr_now(NULL)` 把「扫描中…」刷出去，
> 每个文件导出前也刷一次进度；否则几十秒里屏幕上没有任何反馈。

### 字体：内置 30px 取模黑体

菜单文字用 `main/ui/font_menu_30.c`（`font_menu_30`），**编进固件**、不读 SD 卡：
`lv_font_conv` 生成的 30px bpp2 `no_compress` 黑体（simhei），GB2312 6768 字 + ASCII/标点，
源文件 9.2MB、编进 `.bin` 约 +1.5MB。生成脚本在仓库根 `gen_font_menu.js`：

```bash
node gen_font_menu.js     # → main/ui/font_menu_30.c
```

> 为什么不用卡上的 `ui26.bin`：那张要 3 秒从 SD 卡读（`dynamic_glyph_load=false` 全量读进 PSRAM），
> 菜单是开机就能滑出来的页面，不能再等一次卡读取；而且 26px 对网格卡片偏小。

图标用 LVGL 内置符号字体（`montserrat_32`，`montserrat_30` 没在 Kconfig 里打开）。

三处实现细节：

- 点进目标页时**不调 `menu_ui_hide()`**（那会先把播放页切回来，紧接着目标页又切走，
  中间闪一下），而是直接删掉菜单屏幕再开目标页（`enter_list()` 封装了这个套路）；
- 手势回调进页时装、离页时摘（`lvgl_port_set_swipe_cb`），离开时**先** `player_ui_resume()`
  **再**删自己的屏幕——删的是当前活动屏幕会让显示层瞬间没有内容。
- 切屏时**必须** `lvgl_port_reset_gesture()`：换页发生在"抬起"派发过程中，这一手的起点
  还留在旧页面的坐标上，不清掉的话紧接着那次滑动会拿旧起点算位移，被判成"没动"，
  表现就是"选完歌再左滑没反应"。`player_ui_resume()` 里已经调了，各页面离页时也各补一次。
- `menu_ui_show()` 会先检查别的页面是否在前台（列表/歌词/在线/设置），在就拒绝打开：
  菜单是整屏独立屏幕，压上去会把下面的页面盖住，而手势回调又换成了只认下滑和右滑的
  `menu_swipe_cb`，用户看到的就是"页面莫名跳回菜单、滑动全失效"。
  `main/main.c` 里那组 `MENU_SELFTEST` 定时器（6/10/13/15/38/62 秒开菜单和在线页）
  就是这种情况的来源，**收尾时必须保持 0**。

## 歌曲列表页（`ui/list_ui.c`）

控制页**左滑**进入（右滑还是歌词页），页面**纯黑底**、顶部是一条整宽的分格页签栏
（`音乐库` / `歌单`），切换时清空并重建内容容器；页面空白处右滑
回播放页。

| 页签 | 内容 |
| --- | --- |
| 歌单 | 曲目列表（默认全部；点过某个目录后只显示该目录的歌）。正在播放的那首标题用强调色 |
| 音乐库 | `root`（**只有根目录里确实有歌时才出现**）+ 每个含音乐的子目录（多级路径平铺）；点某个目录 = 切到歌单页并只看这个目录的歌 |

两个页签都有一条空态兜底：一张卡片都没放出来时补一行灰字提示
（音乐库 `（没有音乐文件）`、歌单 `（这里没有歌）`），免得用户看到一片纯黑以为死机。
提示行 `clickable = false`，点它不会触发任何跳转。

两条页签共用同一套列表渲染，差别只在"列哪些条目"：

- 页签栏高 **62px**（扁一点，把纵向空间让给列表），用**绝对像素**铺满（bar 460×62 定位在 0,0，两格各 230×62），中间一条 1px 竖线——不用百分比/flex，避免父容器内边距影响；
  选中的那格文字变 `0x4CC2FF`。
- 每项是一张 **440×64** 的居中圆角卡片（`ROW_RADIUS 14`、底色 `0x22272F`、行间距 `ROW_GAP 12`），一屏只放 3 张。
  居中不是靠 flex 交叉轴，而是让列容器宽度就等于卡片宽（`ROW_W`）再 `lv_obj_align(TOP_MID)` —— 之前用交叉轴居中被忽略，卡片贴在左边、右边空一大块；
  文字 **24px、左对齐、用 TTF**（`font_ttf_get()`，中文完整；没有 TTF 才退回内置字体）；页签文字同样走这套字体；列表容器 `pad_row 10`。
  行标签的高度必须 `lv_font_get_line_height(font)` —— **给矮了文字会自己在卡片里上下晃**：
  `lv_label.c:1275` 有一支纵向滚动分支，只要"文字比可见高度高、且没发生横向滚动"就去动 `offset.y`；
  短名字（不触发横向滚动）最容易中招。
- **长文件名循环滚动**（`LV_LABEL_LONG_MODE_SCROLL_CIRCULAR`，`MARQUEE_DURATION_MS 14000` 滚一趟，慢到能读完）：
  用 CIRCULAR 而不是 `SCROLL` —— 后者滚到末尾会**倒着退回来**（LVGL 内部是
  `bounce` 型动画：`lv_anim_set_reverse_delay` + 反向播放），CIRCULAR 才是无缝接回开头。
  滚动判定直接挂在虚拟列表的 `LV_EVENT_SCROLL_BEGIN` / `LV_EVENT_SCROLL_END` 上：
  开始滑动立刻 `virtual_list_set_marquee(list, false)` 把行切成 `LV_LABEL_LONG_MODE_CLIP` 并归零位移，
  松手后列表还有惯性滑行（`lv_obj_set_scroll_momentum(list, true)`，不开启边界回弹），
  滑行期间每个减速节拍产生的 `SCROLL_END(NULL)`（`lv_obj_scroll_by(ANIM_OFF)` 内部成对发的假结束）被忽略；
  只有 `_lv_indev_scroll_throw_handler` 收尾时带 indev 参数发的真 `SCROLL_END` 才恢复循环滚动，
  也就是"列表真正静止后立刻恢复"，不再等定时器。
  屏幕的 `LV_EVENT_PRESSED` / `LV_EVENT_RELEASED` 也同步暂停/恢复，按住不动时文字不会在指下乱跑。
  恢复时 `virtual_list_set_marquee()` 逐行切回 `LV_LABEL_LONG_MODE_SCROLL_CIRCULAR`（同一状态会直接返回，避免重复重排）。
- 最右侧是 LVGL 自带的滚动条，压成 4px 宽、贴右边缘（`LV_PART_SCROLLBAR` 样式），
  当滑动进度条用。

目录扫描在开机时做完（`music_player_init()`），与界面无关：

- 从 `CONFIG_MUSIC_DIR`（默认 `/sdcard/music`）逐层扫描，支持 **10,000 首曲目、1,024 个子目录**。同一时间只打开一个目录，跳过以 `.` 开头的文件和目录，不再逐首打开文件自检。
- 完整路径（含 `/sdcard/music/`、目录名、文件名和扩展名）最长 191 个 UTF-8 字节。超长路径跳过，不截断。容量不足或扫描不完整时标题计数带 `+`，暂停写入歌单，避免覆盖原文件。
- 曲目索引按 128 首一块从 PSRAM 分配；按完整路径恢复 `.playlist.txt`，同名不同目录不混淆。自定义播放列表不会自动加入新歌，可在本地音乐中长按添加。
- 启用 `CONFIG_LV_USE_LARGE_COORD`，列表行数达到 30 时可在右侧拖动滑条快速定位。切换多选保留滚动位置，行槽只绑定可见曲目。
- 判断目录项是不是子目录时先看 `d_type`，是 `DT_UNKNOWN` 才退回 `stat()`——FatFS 的 VFS
  对 `d_type` 支持不完整。
- 空目录（一首都没扫到）不显示，避免点进去一片空白。

点一行起播走的是 `music_player_post_play(idx)`：投递到控制任务，界面立刻退出，
**不在持 LVGL 锁的触摸回调里做 `espaudiocore_stop()`**（那样会冻屏，之前踩过）。

行标题用**卡上 TTF（24px）**，但 FreeType 是**现场栅格化**，而且位图跟字形描述分别缓存在两个池里：

- `lv_font_get_glyph_dsc()` 只做 `FT_Load_Glyph`（拿度量）；
- 真正的 `FT_Render_Glyph` + 新建 `draw_buf` + 逐行拷贝发生在
  `lv_font_get_glyph_bitmap()`（`src/font/freetype/lv_freetype_image.c:106` 的 `lv_cache_acquire_or_create`）。

所以"一次填 8 行"就是在一帧里现栅格一百多个汉字，实测那一帧 **994ms** —— 这就是"先卡后流畅"。
解法是把栅格化挪到写文字之前，分批摊平（`font_ttf_prewarm()`，`main/core/ui/font_ttf.c`）：

```c
#define WARM_TICK_MS    20   /* 预热节拍 */
#define WARM_PER_TICK    3   /* 每拍 3 个字 ≈ 25ms，低于一帧阈值 */
#define FILL_FIRST_ROWS  6   /* 前 6 行"先热后写"；其后在视口外，写文字不花钱 */
```

`font_ttf_prewarm()` 对每个字先 `lv_font_get_glyph_dsc()` 再 `lv_font_get_glyph_bitmap(&dsc, NULL)`，
最后 `lv_font_glyph_release_draw_data(&dsc)` 放掉引用（条目留在 LRU 里，绘制时直接命中）。
实测列表打开后帧时间从 **994 / 493 / 604 ms** 降到 **33~100 ms**（典型 40~60ms）。
字形缓存 `CONFIG_LV_FREETYPE_CACHE_FT_GLYPH_CNT=256` 够装当前窗口（5 行 ≈ 75 字）。
兜底顺序仍是取模位图 → Montserrat。
整个列表放在 `BAND_H` 的裁剪窗口里，靠 LVGL 自己的竖向拖动滚动（`LV_DIR_VER`），横向手势右滑返回。

进页面那阵"卡一下又正常"来自字形缓存：24px 汉字每个字形光栅化约 8~10ms，一屏七八行就有一百多个字形，
`CONFIG_LV_FREETYPE_CACHE_FT_GLYPH_CNT` 原来只有 128，边栅格化边淘汰 → 反复重算。
拉到 **256** 之后首屏填完就不再重算；同时 `build_view()` 末尾先 `marquee_pause()`，
填字期间每行只是静态 DOT 文本，不会一边填一边跑马灯重绘。


## 歌词页（`ui/lyrics_ui.c` + `core/music/lyrics.c`）

控制层唤出时在屏幕上**右滑**进入歌词页（`LV_EVENT_GESTURE` + `lv_indev_get_gesture_dir()`），
样式参照 QQ 音乐：歌词竖排居中滚动、当前行高亮放大区、上下用暗色渐隐收边。

| 层 | 内容 | 说明 |
| --- | --- | --- |
| 背景 | 歌词页背景样式 | 高斯模糊 / 黑色遮罩 / 无 |
| 压罩 | 纯色 `0x05080D`，`SCRIM_OPA=LV_OPA_60` | 白字要够清楚 |
| 顶部 | 返回箭头 + 歌名（`[ti:]` 优先，否则文件名） | 箭头可点，点击区外扩 16px |
| 中间 | **固定 11 行**（`LYRICS_UI_WINDOW`）文字窗口，优先使用 TTF | 当前行根据居中区域的背景明暗和色调自适应高亮，其余暗色 `0x6C7686` |
| 底部 | 2px 进度条（`0x2A3342` / `0x4CC2FF`） | 由播放位置驱动 |

- 歌词来源（两条，自动选）：
  1. **同目录同名 `.lrc` 侧车文件**（`lyrics_load()` 会把音频扩展名换成 `lrc/LRC/Lrc` 逐个试）；
  2. **音频标签内嵌歌词**（ID3 `USLT`/`SYLT`/v2.2 `SLT`、M4A `©lyr`），经 `espaudiocore` 的统一元数据通道送来，
     `music_player.c` 的 `on_meta()` 按 `type` 分流：图片帧给 `cover_art`，歌词帧给 `lyrics_set_embedded()`。
     侧车 `.lrc` 带时间轴时优先（它更新更及时），内嵌的那份会被忽略并打日志。
  解析支持 `[mm:ss]` / `[mm:ss.xx]` / `[mm:ss:xx]`、一行多标签、`[offset:]` 全局偏移、`[ti:]` 标题，
  解析后按时间排序；文件与行数组都在 PSRAM（192KB 上限，不占内部 RAM）。
- 内嵌歌词常常**没有时间轴**（`USLT` 就是整段散文）：这种情况下 `lyrics_index_at()` 返回 -1，
  页面只把整段文字列出来、不做高亮和滚动跟随，进度条照常走。`SYLT` 若带 LRC 风格时间标签则自动按滚动歌词处理
  （实测 `Camilla.mp3` 的 ID3 里就是 33 行带时间轴的歌词）。
- 没有歌词时页面居中显示"暂无歌词 / 把同名 .lrc 放到歌曲同一目录下"。
- 页面自己设成 `clickable` 吃掉空白点击，避免穿透到播放页把控制层收起来；**左滑返回控制页**（右滑也退出），
  返回箭头可点（点击区外扩 16px）。歌词窗口本身不可滚动、不吃手势，左滑/右滑都由页面接。
- **歌词只建 11 个 label（`LYRICS_UI_WINDOW 11`），不建整首**：
  早先用 FreeType 现场光栅化 26px 汉字，一个字约 8~10ms，整首 33 行约 500 字要 **4.2 秒**；
  现在歌词字体换成**取模的位图字体**（`ui/font_lyrics_26.c`），建 11 个 label 约 **95ms**、
  整页打开约 **110ms**，所以"只建窗口行数"已经是为了省内存/刷新，不再是性能必需。
- **窗口行数是为了"上下都有字"，不是省内存**：可视区 `LYRIC_BAND_H 270`、一行约 50px，
  屏内能露 5 行左右。窗口只留 5 行时，当前行一居中，上下各只剩 2 行（≈100px），
  band 上下会露出空白 —— 用户看到的就是"**后面的词不出现，等播到了才补上来**"。
  现在留 11 行（`LYRICS_UI_HALF 3`：上 3 行、下 7 行起），refill 一次后能前瞻 7 行，
  任何时刻 band 之外都还有字垫着。

- **歌词比声音"慢半拍"的两个来源，用一个提前量抵掉**：
  `espaudiocore` 的播放位置是**已经写进 I2S 的帧数**，而 DMA 队列里还压着没响出来的声音
  （`12×511` 帧在 48 kHz 下最长约 **128 ms**，实际压多少取决于解码快慢）；
  再加上 `TICK_MS` 的采样延迟，直接用位置取下标会稳定偏晚（用户反馈过"慢一点"）。
  现在统一走 `current_index()` = `lyrics_index_at(music_player_position_ms() + LYRIC_LEAD_MS)`
  （`LYRIC_LEAD_MS 90`），`TICK_MS` 也从 200ms 降到 **100ms**。
  想整体提前/推后就只调 `LYRIC_LEAD_MS`：还嫌慢加到 150，觉得抢拍降到 40。

- **不用 LVGL 的滚动容器，但换行有滑动动画**（`lv_obj_scroll_by` / `scroll_to_y` 一律不用）：
  滚动容器要维护 content 高度、滚动上限、弹性，跟 flex 布局和"换文字"混在一起容易算飞
  （现象就是歌词出现一瞬又被推到窗口外，修过两次）。这里 `s_band` 只负责裁剪，`s_col` 是普通容器，
  换行时自己搬 `s_col`：`move_column()` 用 `lv_anim` 改**样式 translate_y**，
  `LYRIC_SLIDE_MS 180` + `lv_anim_path_ease_out`，距离固定一行（约 96px）。
  **必须用 `lv_obj_set_style_translate_y()`，不能用 `lv_obj_set_y()`**：
  `s_band` 虽然 `lv_obj_set_scrollable(false)`，但它的内容比自身高，LVGL 的滚动/布局归一化会把子对象的
  y 抹回 0 —— 实测 `set_y(-159)` 之后 `lv_obj_get_y()` 仍然是 `0`，整列根本没动过，
  表现就是"当前行一直贴在 band 底部、下面全空"。translate 是样式偏移，布局不会重置它。
  中途又来一行会先 `lv_anim_delete(s_col, column_y_anim_cb)` 掐掉旧动画再起新的，否则两个动画抢着改 y 会抖。
  **敢开动画的前提是字体换成位图取模**（没有光栅化）、重画又只在 460×270 的 `s_band` 内（整块 44ms）。
  参考的 V8 工程里也写了"歌词滚动保留动画，曾经删过一次是错的"，但那边是**整屏**横滑（每帧重画 460×460）才删的，
  两者不是一回事。

- **只在当前行贴到窗口边缘时才重排窗口**（`LYRICS_UI_FILL_EDGE 1`）：
  窗口里 5 个 label 的文字一平移，LVGL 就会把 5 个全部重新排版，实测一次 **150~740ms**；
  而高亮切换只改两个 label 的样式，**0~1ms**。所以中间几行只挪高亮 + 搬列，
  只有当前行走到窗口边缘（每 3 行一次）才重排窗口文字。
  实测换行耗时从"每行 250ms"降到"每 3 行一次约 155ms，其余 0~1ms"。

- **不做字形预热**：位图字体的字形就在 flash 里，`lv_font_get_glyph_dsc()` 直接返回指针，
  没有光栅化开销（早先用 FreeType 时试过 `prefetch_step()` 预热，实测无效——`get_glyph_dsc()`
  不会触发光栅化，位图要到绘制阶段才生成，所以那段代码已删）。

- **歌词列表必须显式设竖向 flex 布局**（`lv_obj_set_flex_flow(s_col, LV_FLEX_FLOW_COLUMN)`）：
  早先漏了这句，所有 `lv_label` 都停在父容器左上角同一坐标上，结果是"文字全叠在一起"，
  而且 LVGL 每帧都要把 30 多段文字叠着画一遍 → 又花又卡。

- 歌词窗口固定 `LYRIC_BAND_H 270`（不是整屏 460）：整块重绘 460×270×2 = 248KB，
  实测 39ms（字形已缓存）、单行 16ms；深色压罩和背景图关掉都试过，帧时间几乎不变，
  **瓶颈就是这块区域的软件渲染 + QSPI，不是背景**。绘制缓冲也从 46 行加到 64 行
  （`lines_candidates = {64,46,38,28,20}`，每块 58,880 B，仍在内部 RAM），整块重绘从 38ms 降到 33ms。
  PSRAM 大缓冲（460 行整屏）实测会让 LVGL 任务卡死（`task_wdt`），已关掉，别开。
- **背景换图只跟封面代数走**（`cover_art_get_cover_gen()`）：歌词页的 100ms 定时器发现代数变了
  就 `lv_image_set_src()` 换成新封面。模糊模式先显示原图，计算完成后再替换。
- **不做整页淡入**：把整页 `opa` 从 0 拉到 255 会让 LVGL 每帧把 460×460 合成一个临时层
  （423KB 层分配 + 全屏混合 + QSPI），首次进入反而更卡；直接出现更快。
- 26px 歌词字体是**位图取模字体**（`main/ui/font_lyrics_26.c`，字号 26、bpp 2、**未压缩**、
  GB2312 一级汉字 3755 个 + ASCII/标点，共 3760 字形，固件里约 570KB）。
  生成方式是 `lv_font_conv`（`npx lv_font_conv@1.5.3` 已装在本机 npm 缓存里），
  用 `gen_symbols.js`（从 GBK 0xB0A1–0xD7FE 取一级汉字）→ `gen_font.js`（node 直接调库）两步，
  参数与 night-player 项目里那份能跑的字体一致；**注意两点**：
  ①`no_compress: true` 必须开 —— 用 RLE 压缩的字体在 LVGL 里要逐字形解压/分配临时位图，
     实测整块重绘 **5874ms**、单行 **1498ms**（比未压缩慢 100 倍，bpp2/bpp4 一样慢）；
  ②未压缩 bpp4 的 3760 字形会超过 `LV_FONT_FMT_TXT_LARGE` 的 1MB 偏移上限（编译报 overflow），
     所以用 bpp2；真要 bpp4 就得砍字形数量。
  对照测量：night-player 的 24px bpp2 中文位图字体、LVGL 自带 `montserrat_24`，
  在同样场景下都是整块 41~42ms、单行 12ms —— 说明硬件画中文位图字体本身没问题。

### 播放和歌词背景

播放控制页固定用原封面叠加 50% 黑色遮罩，隐藏控件时撤去遮罩。
设置 → 界面只调整歌词背景，可选高斯模糊、黑色遮罩、无。歌词页异步生成模糊图，不压暗。RGB565 按通道保留 10 位小数，缩小至 92×92 做四轮盒式滤波，
按像素中心双线性放大，最后用固定的空间抖动量化，减少渐变色带和闪烁。

顺带一条踩过的坑：背景图**不要**设 `LV_IMAGE_ALIGN_STRETCH`。尺寸本来就一致（460×460），
设了会让 LVGL 走"带变换的图像绘制"路径（每像素算采样坐标 + 通道转换），又慢又出彩色块。

### 歌词页为什么慢，后来怎么修好的（2026-11，性能三连）

"歌词滚动很卡"前后查了三轮，最后是**三个独立原因叠在一起**，缺一个都还是卡：

1. **歌词页是叠在播放页上的子对象** → 播放页的进度条/时间每 400ms 标脏一次，
   而不透明的歌词页盖在上面，LVGL 必须把被盖住的那块重画一遍。
   实测"稳态每帧 42~65ms、每 400ms 一帧"，页面在看歌词时会一直满速重绘。
   **修法：歌词页改成独立屏幕**（`lv_obj_create(NULL)` + `lv_screen_load()`，
   `lyrics_ui_hide()` 先 `player_ui_resume()` 再删自己的屏幕）。播放页整个退出渲染树，
   稳态帧耗时才掉下来。
2. **卡上的位图字体开的是 `dynamic_glyph_load = true`**（按需从 SD 卡取字形位图）。
   看着省内存，代价是每次重绘都要重新读屏上上百个字形的位图 —— SD 走 SPI，
   实测一次换行要 **330~390ms**（两帧）。**修法：改成一次性全读进 PSRAM**
   （`dynamic_glyph_load = false`，2.06MB），换行降到 **31~42ms/帧**，
   180ms 的滑动动画能正常跑 5~6 帧。
3. **`LV_FS_STDIO_CACHE_SIZE = 0`** 让上面那次全量读取变成逐字节 fread：
   加载要 **15.3 秒**；把缓存开到 **8192** 后降到 **2.9 秒**（`sdkconfig` + `sdkconfig.defaults`）。

另外两处顺手改的：`apply_current()` 里"行号没变就直接返回"，
否则 100ms 的 tick 每拍都会把整块歌词窗口标脏（10 帧/秒空转重绘）；
歌词窗口滚动区固定 270 高（`LYRIC_BAND_H`），一次整块重绘就是 460×270×2=248KB。

## PPA 图形加速（LVGL 8.4 不提供）

工程已从 LVGL 9.6.0 降回 **8.4.0**。9.6 自带 PPA 渲染器
（`components/lvgl/src/draw/espressif/ppa/`，`lv_init()` 里自动注册 draw unit），
但 8.4 的 `env_support/cmake/esp.cmake` 没有 esp32s31/PPA 分支，也没有 draw unit 体系，
所以当前**全部走软件渲染**：`CONFIG_LV_USE_PPA` 这类选项在 8.4 Kconfig 里不存在，
`main/core/ui/lvgl_port.c` 里的 PPA 日志与初始化也已去掉。

业务代码里保留 `lv_obj_*` / `lv_image_*` 等 9.x 风格的调用名字，这些名字由
`main/core/ui/lvgl_compat.h` 用 `static inline` 包装映射回 8.4 的 API
（例如 `lv_image_set_src → lv_img_set_src`、`lv_obj_delete → lv_obj_del`、
`lv_anim_set_duration → lv_anim_set_time`），彻底改到 8.4 原生名字留待后续整理。

## 音频播放（`core/hardware/audio` + `core/music`）

链路：SD 卡文件 → `espaudiocore`（本地组件 `components/espaudiocore`）解码 →
I2S1 主机 → CS43131 耳机 DAC。

| 环节 | 参数 |
| --- | --- |
| I2S | `I2S_NUM_1`，主机，BCK=GPIO52、WS=GPIO51、DOUT=GPIO50，**32bit slot** |
| DMA | `dma_desc_num=12` × `dma_frame_num=511`（511 而非 512：单描述符上限 4092B）；96 kHz 余量约 64 ms、44.1 kHz 约 139 ms |
| DAC | CS43131，I2C1 SDA=GPIO55 / SCL=GPIO54 @400kHz，地址 0x30，RESET=GPIO53 |
| MCLK | 由 DAC 板载 24.576MHz 晶振直供，ESP32 的 `mclk = I2S_GPIO_UNUSED` |
| 采样率 | DAC 只支持 32k/44.1k/48k，起播后按解码真实采样率写 `0x01000B` |
| 兜底音量 | `0x20` ≈ -16dB（`0x00`=0dB 满响、`0xFF`=最小）；真正音量由 `volume_control` 按档位写 |

模块分工：

- `core/hardware/audio/audio_out.c`：只负责 I2S 通道 + DAC 上电配置 + 采样率/音量。
  注意**必须自己 `i2s_channel_enable()`**：espaudiocore 的 sink 只在源采样率与通道当前
  采样率不同时才做 disable→reconfig→enable，48kHz 文件会走"相等直接返回"分支，
  通道就永远没启用，`i2s_channel_write` 一律 `INVALID_STATE`。
- `core/hardware/audio/cs43131.c`：完整 DAC 驱动（移植自 night-player，I2C1 总线自己建）。
- `core/music/music_player.c`：扫 `CONFIG_MUSIC_DIR`（默认 `/sdcard/music`）建列表、
  切歌、暂停/继续，并用一个 400ms 的 LVGL 定时器把进度/时间推给界面。
  espaudiocore 的事件回调跑在解码任务里，**只置标志位，绝不碰 LVGL**。

Kconfig：`音频播放（espaudiocore）` 菜单里可改 `MUSIC_DIR`。开机页面由「启动模式」决定。

### 原采样率输出（不重采样）

整条链路上**没有 SRC（采样率转换）环节**：解码器输出的是文件的原生 PCM，
`espaudiocore` 的 I2S sink 用 `i2s_channel_reconfig_std_clock()` 把 I2S 时钟改成同一个数，
`audio_out_set_sample_rate()` 再把这个数写进 CS43131 的 `ASP_SPRATE`（寄存器 `0x01000B`）。

- 能直接跟随的七档：**32k / 44.1k / 48k / 88.2k / 96k / 176.4k / 192k**
  （`cs43131_set_sample_rate()` 的 switch 就是这七档，编码 0x00…0x06）。
- 板载 MCLK 固定 24.576MHz：48k 家族（32k/48k/96k/192k）是整数分频（768x/512x/256x/128x），
  44.1k 家族（44.1k/88.2k/176.4k）靠芯片内部 PLL 派生。
- 8k/11.025k/16k/22.05k/24k 这类 DAC 追不上：I2S 仍按原速输出，DAC 就近标定并 `ESP_LOGW`
  说明"音高会偏"——不会静默假装成功。
- 日志一眼能看出走的是原速：`audio_out: 按原始采样率输出：48000 Hz（不重采样）`；
  播放页副行显示的也是这个数（`MP3 | 48.0 kHz | 16 bit`）。

### 列表页后台预建（左滑进来不再现场铺 64 行）

进入播放器后 700ms，player_ui_show() 会叫 list_ui_prebuild_soon()，在**不上屏**的隐藏屏幕里把歌曲列表页先建好：

- 页签、裁剪窗口、行容器与每张卡片都提前建好；文件名由 ill_timer_cb 分拍预热字形后写入。
- 行不一次性铺完（实测 64 行一次建完要 250ms），改成**分批**：先 10 行，之后每 30ms 补 6 行。
- 用户左滑进来时只剩 lv_screen_load()，日志会打 歌曲列表页已打开（命中后台预建）。
- 离开列表页时**不删屏幕**（留着当缓存）；只有重新扫描后 list_ui_invalidate() 使它作废、下次预建重建。
- 代价：开机稳定后背景会有一次百毫秒级的卡顿（建卡片 + 首屏字形光栅），换来的是左滑进列表几乎瞬开。

### 连续切歌后一直“解码失败”（三个叠在一起的原因）

1. **主动 stop() 的中断被当成了文件坏**：切歌时我们会 `espaudiocore_stop()`，FLAC/MP3 解码器这时以
   `FLAC__STREAM_DECODER_ABORTED` / IO 错误退出并发一个 `EVT_ERROR`。我们原来照单收下、`s_fail_streak++`，
   连续切几首后计数攒满，就会提示“全部 N 首都打不开，先停下”并不再轮转。
   修法：`music_player.c` 加 `static bool s_player_stopping`，stop() 前后置位；`on_player_event()` 里这个窗口内的 ERROR 只记 DEBUG。

2. **96 kHz 文件把 I2S 通道配置搞坏了**：`i2s_std_calculate_clock()` 要求 `mclk < sclk/1.99`。
   默认 MCLK 倍数 256 时 96 kHz 需 24.576 MHz，而本机 I2S 源时钟约 40 MHz → 40/24.576 = 1.63 < 1.99，
   报 `sample rate is too large` 并使 reconfig 失败；之后每首歌都起播失败（看上去就是“持续解码失败”）。
   修法：把 MCLK 倍数改成 **128**（`main/core/hardware/audio/audio_out.c` 初始化 +
   `components/espaudiocore/src/audio_sink_i2s.cpp` 的 `set_rate()` 两处）。96 kHz 只需 12.288 MHz，余量 3.25 倍。
   192 kHz 仍超限，`music_player.c` 里改成“不支持就跳过这首”（不计失败、不排 5 秒循环）。

3. **解码任务栈 8 KB 不够**：高采样率 FLAC 在 S31 上实测会溢出（表现为偶发重启），改成 `12 * 1024`。

4. **FreeType 字形缓存把内部 RAM 吃到只剩 30 KB**（2026-12-04 复现）：
   `CONFIG_LV_FREETYPE_CACHE_FT_GLYPH_CNT` 原本 256，24/26 px 汉字每个字形缓存几百字节，
   连续切歌时又不断有新歌名要栅格化，缓存涨到 ~170 KB 全占内部 RAM；随后
   `i2s_alloc_dma_desc()` 申请不到连续 DMA 内存 → `E i2s_common: allocate DMA buffer failed`
   → 之后每首都 `ESP_ERR_NO_MEM` 起播失败（于是又回到“解码失败，5 秒后播放下一首”）。
   实测：切成 1.2 秒一首连放 24 首，内部余量从 208 KB 一路掉到 26 KB、最大块只剩 7 KB。
   修法：`CONFIG_LV_FREETYPE_CACHE_FT_GLYPH_CNT=64`（`sdkconfig` + `sdkconfig.defaults`）后
   稳定在 72~83 KB，24 首连切零失败、零复位。代价是被淘汰的字形下次要重栅格化（只在标题/列表首次绘制时）。
   经验：**内部 RAM 是这个工程最紧的资源**，任何“按对象缓存”的功能（字形、图片、字体）都要先算内部 RAM 预算。

5. **I2S 重配失败后仍然 enable → Load access fault 复位**：`audio_sink_i2s.cpp` 的 `set_rate()` / `set_format()`
   原来是 `disable → reconfig → enable`，即使 reconfig 失败也照样 `enable`。驱动在 DMA 描述符申请失败时
   已经把描述符释放掉，`enable` 解引用空指针 → `Guru Meditation Error: Load access fault` 无限复位。
   修法：`errc == ESP_OK` 才 `i2s_channel_enable()`，失败原样返回，让上层当成“这首起播失败”跳过。
   另把 `AUDIO_DMA_FRAME_NUM` 从 511 降到 **256**（每块 1 KB，8 块共 8 KB，碎片化时更容易申请成功）。
   后来这块 DMA 内存改为**开机一次性申请**（`audio_out_init()` 只跑一次），碎片化风险消失，
   而 96 kHz 需要更深的缓冲吸收 UI 全屏重绘造成的 36~86 ms 停顿，于是又调成
   **12 × 511 帧**（96 kHz 余量 64 ms、44.1 kHz 139 ms，内部 RAM 49 KB）。

实测（自测脚本连续切 44 首，跨 MP3/FLAC/96 kHz）：修修前会报 `sample rate is too large` 并出现
`rst:0xc (SW_CPU_RESET)`；修后无 E 行、无重启，且 96 kHz 正常输出：

```
I (17707) audio_out: 按原始采样率输出：96000 Hz（不重采样）
I (17707) cs43131: sample rate -> 96000 Hz
I (17707) music: DAC 采样率同步为 96000 Hz（2 声道 / 24 bit，输出 32bit slot）
```

6. **96 kHz 只在"调出控制台"时轻微卡顿 —— 是 I2S 下溢，不是重采样**：
   链路确实不重采样（DAC 按文件采样率走），但 DMA 深度是按时间折算的：
   `8×384` 帧在 44.1 kHz 有 69.7 ms 余量、在 **96 kHz 只剩 32 ms**。
   而点屏幕唤出控制台时 `toggle_controls()` 会同时动画整屏蒙版 `bg_opa` 与 `s_ui` 的 opa，
   130 ms 内每帧整屏重绘一次（实测 **36~86 ms/帧**，QSPI 一帧 423 KB + PSRAM 带宽被打满）。
   停顿超过 32 ms 就欠载，`auto_clear=true` 补 0 → 听感就是"轻微断续"；44.1 kHz 因为有 69 ms
   余量，同样的停顿不触发。修法是把 DMA 加深到 `12×511`（96 kHz 64 ms），
   见 `main/core/hardware/audio/audio_out.c` 文件头的推导注释。

### 打不开/解不了的曲目：顶部提示 + 5 秒自动跳下一首

坏文件（编码不对、文件截断、格式不支持）不能把播放堵死：

- `music_player_play()` 里 **先把 `s_cur` 推进到这一首、再尝试 `espaudiocore_begin()`**。
  以前只在 begin 成功后才写 `s_cur`，于是失败时 `next` 永远算出同一个下标，表现就是
  "卡在一个坏文件上，怎么点下一首都没用"
- 起播失败或解码器报 `ESPAUDIOCORE_EVT_ERROR` 时：顶部弹提示条
  **"解码失败，5 秒后播放下一首"**，`MUSIC_SKIP_DELAY_MS = 5000` 后自动 `MUSIC_CMD_NEXT`；
  整盘都打不开时改成"全部 N 首都打不开，先停下"，不会无限重试
- 三个边界：①扫到 **0 首**时只提示一次"没有找到可播放的音乐"，不排 5 秒跳歌（没有下一首可跳）；
  ②`music_player_init()` 与用户手点曲目（`music_player_post_play()`）都会把 `s_fail_streak` 清零，
  所以重新扫描或手动重试能立刻恢复，不会被上一次的失败计数拦住；
  ③自动跳歌不清零，避免"全盘坏文件"时无限转圈
- 提示条是 `player_ui_show_toast(text, auto_hide_ms)`（`auto_hide_ms=0` = 常驻）：
  `LV_ALIGN_TOP_MID` 圆角深色块、`lv_obj_set_clickable(false)`（否则弹出期间按钮全点不动）、
  有 TTF 就用 TTF（中文），没有就退回 `montserrat_16`
- **控制任务绝不碰 LVGL API**：只登记 `s_toast_pending` / `s_toast_hide_pending`，
  由 400ms 的 `ui_timer_cb`（LVGL 任务上下文）真正调 UI。开机自动播放时 `main` 正持着
  LVGL 锁，控制任务再拿一次就是**非递归互斥量自锁 → FreeRTOS 断言重启**
  （`vTaskPriorityDisinheritAfterTimeout ... pxTCB != pxCurrentTCBs`）

### 中文文件名

这件事要**两个设置一起改**，只改一个会出现"能播但名字是乱码"。

1. **`CONFIG_FATFS_CODEPAGE_936=y`（GBK 代码页）**：
   默认的 437 转不出汉字，读目录时 UTF-16 长名被替换成 `?`，再拿这个坏字符串去 `fopen`
   就是 `errno=2`（ENOENT）——表现为"中文名的歌一律放不出来"，英文名的正常。
2. **`CONFIG_FATFS_API_ENCODING_UTF_8=y`（`FF_LFN_UNICODE=2`）**：
   只把代码页改成 936 时，`f_readdir()` 返回的是**GBK 字节**。`fopen` 依然能打开
   （FatFS 内部再把 GBK 转回 UTF-16），但 LVGL 是按 UTF-8 解码的 —— 歌名就渲染成
   一串错字/豆腐块。打开 UTF-8 API 编码后，目录项直接以 UTF-8 交给应用层，
   文件名匹配和界面显示两边都正确。

`music_player_init()` 启动时会把每首歌 `fopen` 试一遍，打不开的会 `ESP_LOGW` 报出来，
不用等用户点了播放才发现。

## 曲目封面（`core/music/cover_art.c`）

播放前把歌曲内嵌封面（ID3 APIC）解码成 460×460，铺在播放界面最底层，上面压一层
50% 黑色蒙版（`s_cover_scrim`）保证控件文字可读。

三段式流水，跨越三个执行上下文，任何一段都不许阻塞别段：

| 阶段 | 上下文 | 做的事 |
| --- | --- | --- |
| 收 | espaudiocore 解码任务（`on_meta`） | 只判断是否 `image/jpeg` 并 `memcpy` 进 PSRAM，然后 `xSemaphoreGive` |
| 解 | `cover_task`（**Core1**，优先级 2，栈 8KB） | `esp_new_jpeg` 软解一次出整张 RGB565，裁方+缩放到**备用画布** |
| 贴 | 同上，但拿 `lvgl_port_lock` | 无论首张还是换图，都是整块画布**一次性**换上（没有逐带揭幕） |

- **双画布**：`s_canvas`（正在显示）与 `s_work`（新图拼装），各 `460×460×2` = 423200 B，
  都在 PSRAM（共约 826 KB）。新封面先画进 `s_work`，拼完一次 `commit_canvas()`
  换指针 + 整屏重画 —— 所以**换歌空档期和整段解码时间里，屏幕上一直是上一张完整的封面**，
  不会闪黑、也不会看到半张图；**首张也走同一条路**：屏上先是占位图/纯色底，
  解完一次换上，绝不"从上往下一格格长出来"（用户明确不要那个效果）
- 为什么以前会"一格格长"：旧实现首张封面按 46 行一条带调 `player_ui_cover_invalidate()`
  推给界面，10 条带 = 10 次"渲染→等 DMA"。这条路径已连同 `reveal_rows()` /
  `player_ui_cover_invalidate()` 一起删掉
- **整屏一次上屏**：`lvgl_port.c` 的 `psram_lines` 现在首选 **460 行**（整屏高，
  双缓冲 2×423232 B ≈ 848 KB PSRAM），整屏重绘只有 1 个 DMA 段、一次连续扫描；
  内存不济才逐级降到 256/128/96/64 行
- **缩放查表**：`blit_scaled()` 预计算 `sx[460]`，内层循环不再做除法（原来每像素
  两次整数除法，460×460 次，白花十几毫秒）
- 画布是 **RGB565**（LVGL 原生字节序），和 JPEG 暂存（上限 2 MB）一起在 **PSRAM**；
  解码输出缓冲 16 字节对齐申请（优先 PSRAM）、解完就 `free()`
- **为什么用软解而不是硬件 codec**：S31 确实带 JPEG codec（`SOC_JPEG_DECODE_SUPPORTED=1`，
  驱动 `esp_driver_jpeg`，底层 DMA2D），但封面是**每首歌只解一张**的静态图，占着那台引擎
  不划算——它要留给 MJPEG 视频（每帧都得过一遍）。软解用托管组件
  `espressif/esp_new_jpeg`（1.0.x，1.0.1 起才声明支持 `esp32s31`），同一张 500×500
  封面实测 **108~218 ms**（含解码器创建），一帧画面都不耽误
- 软解侧的三个要点（都写在 `cover_art.c` 注释里）：
  1. `output_type` 取 **`JPEG_PIXEL_FORMAT_RGB565_LE`**：LE = 小端 RGB565，正好是 LVGL
     渲染缓冲的原生字节序；取 `_BE` 会让红蓝整体错位
  2. **不要开 `scale` 解码器内部缩放**：库的缩放路径实测比整解慢 5 倍还会触发看门狗
     （见上面实测），要缩小就在自己写画布时做最近邻
  3. 输出缓冲必须 **16 字节对齐**（`heap_caps_aligned_alloc(16, ...)`），大小用
     `jpeg_dec_get_outbuf_len()` 现取，不要自己按 `w*h*2` 猜
- 变换是"中心裁方 → 最近邻缩放到 460"，与解码器无关，纯粹为了封面好看
- 切歌时 `cover_art_clear()` **只丢数据、不撤画面**（屏上那张继续留着），
  等新封面解好再整体替换；这一首确实没有封面时，兜底链会把背景换成目录封面/占位图
- 尺寸上限 `COVER_MAX_DIM` **2048 px**：2048² 的 RGB565 输出是 8 MB，PSRAM 放得下；
  再大就退兜底链（4096² 要 32 MB，放不下）
- **不要用解码器的内部缩放**（`scale`）：实测同一张 2048² 封面，缩到 1024² 要
  **5926 ms 并且触发 `task_wdt: CPU 0: cover`**，而整张解出来只要 **1033 ms** ——
  这个库的 scale 路径比整解还慢，开了纯亏。缩放只在我们自己写画布那一步做（最近邻）
- 实测解码耗时（含解码器创建，PSRAM 带宽受限）：500² **108~218 ms**、800² **223 ms**、
  2048² **1033 ms**；解码期间 LVGL 任务仍在跑（封面任务优先级 2，与 LVGL 同级）

### 拿不到可用封面时的三层兜底

内嵌封面经常"看起来有、其实用不了"：PNG 封面（很多 WAV/FLAC 用它）、2 MB 以上的
大图、1024 像素以上、或者干脆没打标签。照参考项目
`night-player-fake-pod-nano-master/ideas_and_exps/COVER_ART.md` 的做法，按顺序退：

| 层 | 来源 | 触发条件 | 日志 |
| --- | --- | --- | --- |
| 1 | 内嵌封面（APIC / FLAC PICTURE / M4A `covr`） | 是 JPEG 且 ≤2 MB 且 ≤2048 px；`pic_type==3`（正面图）优先，其它类型先等 300 ms | `收到封面：type=APIC pic=3 …` |
| 2 | 同目录封面文件 | 第 1 层没送来，或送来的是 PNG/超限；先认 `cover/folder/front/album/albumart/artwork/封面` + `.jpg/.jpeg`，名字都不中时**目录里恰好一张 JPEG** 才用 | `使用同目录封面文件：/sdcard/music/cover.jpg` |
| 3 | 内置渐变占位图 | 前两层都失败：`#101826 → #1B2A3D` 竖向渐变，代码里画，不需要美术资源 | `没有可用封面，显示内置渐变占位图` |

- 触发时机：`music_player_play()` 起播时调 `cover_art_set_track(path)` 记下曲目路径；
  界面定时器在"起播 1.2 s 后仍没有封面"时调一次 `cover_art_fallback()`（同一首只试一次）。
  正常曲目文件的内嵌封面在起播后 100~200 ms 就到了，所以不会误触发
- 弱封面（`pic_type ≠ 3`，比如歌手头像）会在 `cover_task` 里先让出 300 ms，
  等真正的正面图；等不到才用它自己，避免界面先闪错图
- 完整走了一遍参考项目的取舍：**只认 JPEG**（PNG/WebP 内嵌封面这里不解，直接退第 2 层），
  不做"超限降采样软解"（软解虽然能解更大，但 2 MB / 2048 px 已经覆盖几乎全部正常封面）

## 音乐扫描（`ui/scan_ui.c`）

左滑大列表菜单 →「音乐扫描」：重扫 `music` 目录、写播放列表，可选"扫描时转码封面"
（把内嵌封面预渲染成 `<曲目目录>/.cover/<文件名>.raw`，播放时直接读，省一次解码）。

- **扫描前停播**：扫描要读 SD、还要解 JPEG，与播放抢 PSRAM 和内部 DMA 内存。
  `do_scan()` 先刷提示再调 `music_player_scan_enter()`：正在播就
  `s_player_stopping = true; espaudiocore_stop();` 把解码任务/解码器/DMA 全还回去，
  清掉 `s_paused/s_rate/s_bits/s_ch` 并让界面显示 0:00；返回"要恢复的曲目下标"。
  扫完 `music_player_scan_leave(resume_idx)` 走命令队列异步重新起播。
  暂停中触发的扫描**不会**自动续播；播在线曲目（`s_cur < 0`）也不恢复
- 界面文案会多一行"（扫描结束后继续播放）"，让用户知道播放会自己回来
- **说明行必须用中文字体**：`set_detail()` 走 `hint_font()`，顺序
  `font_ttf_get()`（卡上 24px TTF）→ `font_bitmap_get()`（26px 取模）→
  `lv_font_montserrat_16`。原来是写死的 Montserrat 16（只有拉丁字母），
  中文全是方框；`DETAIL_Y` 也从 360 提到 336 给 26px 行高留地方

## 触摸（CST820）

`core/hardware/touch.c` 建 I²C0 总线（SDA=GPIO48 / SCL=GPIO47 / 400kHz）并把
CST820 挂上去（地址 0x15，INT=GPIO45、RST=GPIO46）。CST820 输出已经是 460×460
逻辑坐标，不需要缩放或镜像。

- 总线句柄对外公开（`touch_get_i2c_bus()`），因为 AXP2101 电源键也挂在这条总线上
- 初始化含约 400ms 复位等待，所以放在首帧点亮**之后**，不挡开机画面
- LVGL 侧是 `LV_INDEV_TYPE_POINTER` 输入设备，`read_cb` 里先 `esp_lcd_touch_read_data()`
  再 `esp_lcd_touch_get_data()`（不要用已弃用的 `esp_lcd_touch_get_coordinates()`）
- 采样周期由内部读定时器决定（8.4 同样没有 `lv_indev_set_read_period()`，改用
  `s_indev_drv.read_timer` 把它设成 10ms），**只作兜底**
- **INT 立即唤醒**：GPIO45 下降沿进 ISR（`touch_int_isr`）→ 只发任务通知 →
  `touch_irq_task`（Core0，优先级 5，栈 12KB）拿 LVGL 锁后直接 `lv_indev_read()`
  把这一次触摸立刻派发出去，不用等轮询周期
- 没有改成纯中断模式（`LV_INDEV_MODE_EVENT`）：万一漏一个边沿，输入状态会一直卡在
  "按下"，所以保留 10ms 轮询自愈，中断只负责"这一次提前生效"
- 触摸任务的栈要 12KB：`lv_indev_read()` 会直接跑按钮回调（点播放键会一路进
  `music_player_play` → `espaudiocore_begin`）

## 本地播放 EQ

本地播放页右下角 → 2×2 播放菜单 → 左上角 EQ。右上角是定时播放，下排留空。点击左上角返回，菜单可右滑关闭。
五根竖直滑杆对应 80 Hz、250 Hz、1 kHz、4 kHz、12 kHz，各可调 ±6 dB。
拖动或选择原声、流行、人声、低音、摇滚预设会自动开启 EQ，原声归零。
仅在 EQ 页长按上键满 5 秒保存开关和增益到 NVS，提示后松手。退出不自动保存，未保存的调整在本次开机内有效。
若电源键关机阈值短于 8 秒，编辑时临时延至 8 秒，退出且松键后恢复。
本地解码后的 32 位 PCM 在写入 I2S 前处理，提升频段时自动预留余量。
在线流播与在线缓存播放不显示菜单且不处理 EQ，硬件音量键保持可用。

## 定时播放（到点停止）

本地播放菜单 → 定时播放。用 + / − 选择停止的时、分，点击「设定停止」后显示生效日期。
若所选时刻已到或已过，则安排在次日。点击「关闭定时」可取消。仅本次开机有效，执行一次后清除。
定时直接读取 I²C0 地址 0x51 的 PCF85063，不依赖联网或系统运行时长。
时钟无效时先在设置中手动校时或在「时间调节」中点「Wi-Fi 对时」（UTC+8）。对时按钮仅在本次请求收到新时间时写入，不在普通联网时覆盖手动设置。

## 按键与音量

两个物理键，映射和 night-player 一致：

| 键 | 位置 | 读法 | 作用 |
| --- | --- | --- | --- |
| 上键 | AXP2101 电源键 | 轮询 PMU 中断状态 `0x49`（bit3=短按） | 音量 +5 |
| 下键 | GPIO61 独立键 | 20ms 轮询 + 60ms 消抖 | 音量 -5；按住 600ms 后每 120ms 再 -5 |

上键没有接到主控 GPIO，只能通过 I²C0 上的 PMU 读：`0x41` 使能
`短按|长按|按下|松开` 四类中断，`0x48~0x4A` 是 RW1C 状态（写回原值清除）。
这里**故意不用 GPIO49 外部中断**：状态位是锁存的，20ms 轮询不会丢事件，还能避开
和触摸驱动抢 `gpio_install_isr_service` 的麻烦。

音量**只在 CS43131 的硬件音量里调**（PCM 音量寄存器 `0x090001`/`0x090002`，
`0x00` = 0dB 满响、`0xFF` = 最小，步进 0.5dB）；espaudiocore 侧固定 `volume_db = 0`，
不做样本级缩放——两级音量串联会让"到底衰减了多少"没法推理，软件缩放还白烧 CPU。

映射按 dB 线性，**行程两端可配**：`level 100 → max_db`（默认 **-12dB**）、
`level 1 → min_db`（默认 **-60dB**），中间 99 级线性铺开，再折算成寄存器步进
（`reg = round(-dB × 2)`，即 0.5dB/级）。首次开机默认 **50 级**，在默认行程下 = -36dB。
**0 级不是把音量写到 `0xFF`，而是拉 PCM_MUTE**（`0x090003` 的 bit[1:0]，
经 `audio_out_set_mute(true)` → `cs43131_set_mute()`），这是真正的数字静音、
不残留 -127.5dB 的底噪——这一条照 night-player 的做法。

为什么要有上限：0dB 满响在这套硬件上很容易削顶/爆音，默认留 12dB 余量；
为什么行程可调：高灵敏度耳机觉得 -60dB 起太小、或者想要"夜间模式"时，
把下限抬到 -40dB，同一档位整体就小一截。两个端点都在设置页里改（见下）。

短按一次走 5 级（5%），长按连发也是 5 级／120ms。

### 设置 → 音量（`ui/settings_volume_ui.c`）

设置页第一项"音量"，进去是三行：

| 行 | 默认 | 按键步进 | 说明 |
| --- | --- | --- | --- |
| 主音量 | 50% | ±5 级 | 就是平时的音量档位，改完立刻写 DAC 并弹侧边条 |
| 最大音量 | -12 dB | ±1 dB | 100 级对应的最大衰减，范围 `[-60, 0]` |
| 最小音量 | -60 dB | ±1 dB | 1 级对应的最小衰减，范围 `[-120, max-6]` |

- **点一行选中它**（选中行描边变青色），之后按音量键调的就是这一行；
  按键由 `main.c` 的 `on_key_event()` 先问 `settings_volume_ui_handle_key()`，
  页面前台时被它消费，不再走全局音量逻辑。
- 两个端点之间强制留 **6dB 以上行程**（`VOLUME_DB_MIN_SPAN`），否则每级会跳过好几档。
- 三项一起存在 NVS：`audio/vol`、`audio/vmax`、`audio/vmin`，
  离开这一页时 `volume_control_save()` 落盘一次。


### 音量存档（NVS）

音量存在 NVS 的 `audio` / `vol`（0~100 整数），音量行程存在 `audio/vmax`、`audio/vmin`（dB）：

- **读**：`volume_control_init()` 里读一次；没有存档或值越界就用默认 50 级，
  日志区分 `NVS 存档` / `首次开机默认值`；
- **写**：**不每次按键都写**（连按几下就把 flash 写穿了），而是等**音量条收起的那一刻**
  写一次——`volume_ui` 在开始淡出时回调 `volume_ui_set_hide_cb()` 注册的函数
  （`volume_control.c` 里的 `volume_save_on_hide()`），一次完整的调节只落盘一次；
- `app_main` 第 0 步做 `nvs_flash_init()`，遇到 `NO_FREE_PAGES` / `NEW_VERSION_FOUND`
  就 `nvs_flash_erase()` 重建（丢的只是音量，比开机卡死好）。`main/CMakeLists.txt`
  的 REQUIRES 里要带上 `nvs_flash`。

> 注意 `volume_control_set()` 内部会拿 LVGL 锁，所以**不能在 LVGL 回调里直接调**
> （锁是非递归的，会走"拿不到锁"的兜底分支：只改硬件、不弹条、也不落盘）。
> 按键任务里调是正确用法；写自测脚本时要另起任务。

启动会读回一次音量寄存器做自检（CS43131 的 I²C 写失败是静默的）：
`volume: 音量 50（-36 dB，行程 -60 ~ -12 dB，首次开机默认值，写入 reg 0x48，读回 0x48）`。

侧边音量条（`ui/volume_ui.c`）建在 `lv_layer_top()` 上，右侧浮出、1.6 秒后淡出，
不参与触摸命中（否则它弹出来的时候会吃掉底下按钮的点击）。

## 双核分工（改任务前先看）

两个核的分工是硬性的：**CPU0 只做界面、CPU1 只做解码和网络**。16ms 的刷新节拍
（一帧 460×460 要是被解码线程抢一次 CPU，就是肉眼可见的掉帧）靠这个划分保住。

| 任务 | 核心 | 位置 |
|---|---|---|
| LVGL 任务 | CPU0 | `core/ui/lvgl_port.c` 的 `LVGL_TASK_CORE` |
| 触摸中断任务 `touch_irq` | CPU0 | 同上（它要读坐标、喂 indev，跟 LVGL 同核省一次跨核唤醒） |
| 按键任务 `keys` | CPU0 | `core/hardware/keys.c`（回调里会动音量条） |
| 播放控制任务 `music_cmd` | CPU0 | `core/music/music_player.c` 的 `MUSIC_CMD_TASK_CORE` |
| 字形预热 | CPU0 | 跑在 LVGL 定时器里（`glyph_prewarm`），只是往 cache 里塞字形 |
| 音频解码 `espaudio_dec` | CPU1 | `CONFIG_ESPAUDIOCORE_TASK_CORE=1` / `cfg.task_core` |
| 封面解码 `cover` | CPU1 | `core/music/cover_art.c` 的 `COVER_TASK_CORE` |
| 在线音乐请求 `online` | CPU1 | `ui/online_ui.c` 的 `xTaskCreatePinnedToCore(..., 1)` |
| WiFi 协议栈 | CPU1 | `CONFIG_ESP_WIFI_TASK_PINNED_TO_CORE_1` |

开机会把这张表打一遍（`main/main.c` 的 `log_task_cores()`，用
`xTaskGetHandle()` + `xTaskGetCoreID()`），改完克隆一份日志对照：

```
I (6569) app:   cover        -> CPU1
```

蓝牙现在是关的（`CONFIG_BT_ENABLED` 未开），将来打开时要一起挪到 CPU1。

### 跨核碰 PSRAM 就要管 cache

CPU0 和 CPU1 各有自己的 L1，同一块 PSRAM 地址两边都可能有缓存行。封面画布是
"CPU1 写、CPU0 读"，所以：

1. 画布按 **64 字节对齐分配**（`heap_caps_aligned_alloc(64, COVER_ALLOC, ...)`，
   `COVER_ALLOC` 把 423200 向上取整到 64 的倍数）——不对齐的区间没法整行同步；
2. 写完在 `commit_canvas()` 里先 `esp_cache_msync(..., DIR_C2M)` 把脏行落回 PSRAM；
3. **失效必须落在"读者那个核"上**：`commit_canvas()` 在 CPU1 上跑，但读这块画布的是
   CPU0 上的 LVGL 绘制。`esp_cache_msync(M2C)` 只清调用方的 L1，在 CPU1 上执行对 CPU0
   毫无作用 —— CPU0 里留着的还是上一轮画这块画布时读进来的旧像素，表现就是"切歌后
   封面不换/碎块"，过一会儿或整屏重绘（旧行被挤出去）又自己好了。
   所以这里用
   ```c
   esp_ipc_call_blocking(0, invalidate_on_ui_core, s_work);  /* 回调里做 M2C */
   ```
   把失效送到 CPU0 执行，再做 `player_ui_set_cover()`。

这几处都不是"保险起见顺手加"：少任何一处，画面就会出现上一首歌的封面碎片，
而且是偶发的、只在切歌快的时候出现。

绘制缓冲（`lvgl_port.c`）那边同理，但方向是 C2M（CPU 画完交给 QSPI 的 DMA 读），
已经在那里做了。

## 构建与烧录

```powershell
# 本机唯一支持 esp32s31 的是 IDF v6.1.1（G:\esp-idf-v6.1.1\v6.1.1\esp-idf）
Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass -Force
. "C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1"

cd C:\Users\sunyu\Documents\ESP32-s31
idf.py set-target esp32s31     # 仅首次
idf.py build
idf.py -p COM14 flash monitor   # 端口按实际修改
```

### 导出"从 0x0 烧录"的全量固件

`idf.py merge-bin` 会把 bootloader（`0x2000`）、分区表（`0x8000`）、应用（`0x10000`）
按各自偏移拼成一个从 `0x0` 起始的镜像：

```powershell
idf.py merge-bin                                   # → build/merged-binary.bin
Copy-Item build\merged-binary.bin esp32_s31_lvgl_full_0x0.bin
```

给别人的烧录命令（换台机器、没有 IDF 也行，只要有 esptool）：

```powershell
python -m esptool --chip esp32s31 --port COM14 -b 460800 ^
  --before default-reset --after hard-reset write-flash ^
  --flash-mode dio --flash-freq 80m --flash-size 16MB ^
  0x0 esp32_s31_lvgl_full_0x0.bin
```

- 镜像大小 = `0x10000` + 应用大小（本文档这版 `0x474D80`，约 4.5 MB）；
  `flash-mode`/`flash-freq` 取自 `build/flash_args`，改板子先对一下。
- **镜像里不含 NVS / phy 初始化数据**：音量、WiFi 凭据、扫描开关这些都留在原有 NVS 里。
  要"恢复出厂"先在烧录前跑一次 `python -m esptool --chip esp32s31 --port COM14 erase-flash`
  （会清掉 NVS 并等重启后再烧），或者在菜单里把这几项手动改回默认。
- 校验：`python -m esptool --chip esp32s31 --port COM14 verify-flash 0x0 esp32_s31_lvgl_full_0x0.bin`。

## 正常启动日志关键行

```
I (951) qspi_amoled: LCD panel create success, version: 1.0.0
I (1122) display: CO5300 460x460 就绪（QSPI 40MHz，偏移 X=10）
I (1122) lvgl_port: 绘制缓冲 46 行 x2（每块 42368 字节，按 64B 对齐自 42320）
I (1130) lvgl_port: 缓冲头：460x46 stride=920 data_size=42368（需 64 对齐）
I (1164) lvgl_port: LVGL 8.4 移植层就绪（460x460，RGB565，双缓冲部分刷新）
I (1270) sd_card: SD 卡已挂载到 /sdcard，实际时钟 40000 kHz
I (1371) font_ttf:   发现字体：font.ttf
I (1424) font_ttf: 字体就绪：行高 31px，基线 7px
I (1427) font_ttf:   字形 A (U+0041)：有
I (1431) font_ttf:   字形 永 (U+6C38)：有
I (1437) font_demo: 字体演示页已显示（24px，字库 font.ttf）
I (2111) cover: 封面解码就绪（460x460 RGB565 双画布 423200 字节 x2 在 PSRAM，esp_new_jpeg 软解）
I (2172) cover: 收到封面：type=APIC pic=3 mime=image/jpeg 帧体 62562 字节，JPEG 头在偏移 0
I (2228) cover: 软件 JPEG 解码器就绪（esp_new_jpeg，输出 RGB565）
I (2319) cover: 开始解码封面 500x500（62562 字节）
I (2423) cover: 首张封面已铺满背景（软件解码，总耗时 218 ms）
```

切歌时第二张起打印的是 `新封面已整张换到背景（软件解码，总耗时 N ms）`，
说明走的是"备用画布拼好 → 一次性换上"的路径。
I (1444) app: 内部 RAM 余量 274443 B，最大连续块 208896 B
```

## 几个关键决定（改代码前先看）

- **QSPI 必须 40MHz**：一帧 423,200 B，40MHz 下传输已 >21ms；拉到 80MHz 会出现
  偶发 1px 纯黑竖线（随对象变宽累积）。`display.h` 里 `DISPLAY_QSPI_PCLK_HZ`。
- **LVGL 配置全走 Kconfig**（`sdkconfig.defaults` + `idf.py menuconfig`），
  `components/lvgl/env_support/cmake/esp.cmake` 把 `components/` 也加进了 include
  路径，放 `components/lv_conf.h` 会抢占配置，别放。
- **绘制缓冲**：`V_RES/10` = 46 行，双缓冲各 42,368 B，必须 `MALLOC_CAP_DMA`。
  `lvgl_port.c` 的 `alloc_bufs()` 会按 46→38→28→20 行逐级回退，内存不够时降高度
  而不是失败。
- **缓冲字节数必须按 64 向上取整**（踩过的最深的坑，见下一节）。
- **tick**：`lv_tick_set_cb()` 直接读 `esp_timer_get_time()`，不用 `lv_tick_inc()`
  喂钟（IDF 6.1 的 esp_timer 双派发通道会丢闹钟 → 整屏定格）。且必须在
  `lv_init()` 之后设置。
- **防白屏**：初始化命令表里 `0x51` 先写亮度 0，`main.c` 在持锁状态下画完首帧、
  `lv_refr_now()` 之后才把亮度提到 200。
- **LVGL 任务**跑在 Core0，栈 20KB（LVGL 绘制管线很深，6KB 会爆栈；开 FreeType 后
  中文字形在刷新路径里现场光栅化，12KB 不够）；非 LVGL 任务改 UI 必须
  `lvgl_port_lock()`。
- **lv_conf.h 不需要**：`CONFIG_LV_CONF_SKIP=y`，配置由 `lv_conf_kconfig.h` 生成。
- **SD 卡放在首帧之后初始化**：卡识别 + 挂载要几百毫秒，放前面会让开机画面变慢；
  失败只 WARN，不阻塞启动。`sd_card_deinit()` 会先发 CMD7 让卡进 Standby 再卸载
  （省 10~15mA，深睡场景需要）。
- **FreeType 字体也在首帧之后加载**：`lv_freetype_font_create()` 要读几十 KB 的
  ttf 并建字形缓存，放前面同样拖慢开机。
- **LVGL 8.4 下没有 PPA 渲染器**：9.6 的 PPA 只在 9.x 上可用，降级后所有绘制走
  软件渲染；之前为 PPA 做的日志与配置已移除。
- **按压反馈用样式过渡而非 lv_anim**：状态由 LVGL 维护，手指滑出（`PRESS_LOST`）
  时能自动回弹；`transform_scale` 要先把 pivot 改成 `LV_PCT(50)`，否则从左上角缩放。
- **封面用双画布 + 一次性换上，而不是解完直接贴**：换歌时新封面先拼在备用画布
  （`s_work`）里，拼完才换指针整屏重画；整个解码期间屏上一直是上一张完整封面，
  不闪黑也不露半张。只有第一张封面走"挂黑画布 → 按 46 行一条带逐带揭幕"的效果。
  两块画布（RGB565 各 423200 B）与 JPEG 暂存都在 PSRAM，内部 RAM 不留大块。
- **封面用 `esp_new_jpeg` 软解，把硬件 JPEG codec 留给 MJPEG**：封面每首歌只解一张，
  硬解省下的那几十毫秒远不如"引擎不被长期占用"重要。软解直接出
  `JPEG_PIXEL_FORMAT_RGB565_LE`（= LVGL 原生字节序），不用猜字节序
  （见「曲目封面」一节）。
- **播放/切歌命令走队列**：按钮回调跑在持 LVGL 锁的触摸任务里，`espaudiocore_stop()`
  会阻塞到解码任务退出，直接在回调里切歌会让整屏卡住；改成 post 给
  `music_cmd_task`（不持锁做 stop/begin，完成后短锁回写图标），图标也立刻更新，
  不再等 400ms 的进度定时器。

## 历史方案：取模字体放在卡上（已停用）

26px 汉字 6768 字（GB2312 一级 + 二级）编进固件要 573KB 以上，分区只剩 9%。改用 LVGL 的二进制字体（黑体 simhei、bpp4、7701 字）：

```bash
node gen_symbols.js           # 生成字符表 build_symbols.txt（GB2312 全字集 + ASCII/Latin/标点/符号）
node gen_font_bin.js          # -> fonts/ui26.bin（约 2.1MB，黑体 bpp4，7701 字）
copy fonts\ui26.bin E:\fonts\ui26.bin     # 拷到 TF 卡 /fonts/ 下
```

固件侧 `main/core/ui/font_bitmap.c` 在第一次需要时 `lv_binfont_create("A:/sdcard/fonts/ui26.bin")`
（`A` 是 `LV_FS_STDIO_LETTER=65` 的盘符，`CONFIG_LV_USE_FS_STDIO=y`），失败只告警一次并让调用方
退回 Montserrat——不会崩，但中文会显示成空心方块。

代价：固件从 `0x2bb060` 瘦到 `0x228bd0`，分区空闲从 9% 回到 **28%**。

三条硬约束（都踩过）：
1. 字库超过 1MB 必须开 `CONFIG_LV_FONT_FMT_TXT_LARGE=y`，否则位图偏移被截断 → 满屏乱码（`lv_font_conv` 只在生成 C 文件时报错，生成 bin 时静默）；
2. 用 `dynamic_glyph_load = true`（`lv_binfont_create_ex`），只解析索引、位图绘制时再取，否则一次性把 3MB + 两万条描述符读进内部 RAM；
3. **符号表要显式给**（`symbols`），用 `range: [0x4E00, 0x9FFF]` 这种大区间生成的 bin 在设备上会缺字（实测 `歌`/`情` 查不到）。

## 三个踩死人的坑（改这块代码前必读）

### 1. 绘制缓冲字节数没按 64 对齐 → 插卡显示中文就崩机

`lv_display_set_buffers()` 用 `h = buf_size / stride` 反推行数，
`lv_draw_buf_reshape()` 判断"这块缓冲能不能装下这次刷新区域"用的是
`size = LV_ROUND_UP(stride * h, LV_DRAW_BUF_ALIGN)`，再和 `data_size`（= 传进去的
`buf_size`）比。

460 宽 RGB565 的 stride = 920，46 行 = 42,320 B，而
`LV_ROUND_UP(42320, 64) = 42368 > 42320` → **reshape 永远失败**。失败时 LVGL 只
`LV_ASSERT_NULL`（默认不开断言就什么都不做），`draw_buf->header` 停留在**上一次脏区**
的尺寸上：先刷整屏（460×46）没事，接着刷某个 13×17 的小标签成功，header 就被改成
13×17/stride 26；下一次大脏区 reshape 失败 → header 还是 13×17 →
`lv_draw_buf_goto_xy()` 判越界返回 NULL → 混合函数拿 `dest_buf = NULL` 写像素 →
`Load access fault`，表现为**插卡加载中文才反复重启**（不插卡永远画不到那条路径）。

修法：`alloc_bufs()` 里把每块缓冲补齐到 64 的整数倍（42368），并把它作为 `buf_size`。

排查过程（值得复用）：开 `CONFIG_ESP_SYSTEM_PANIC_PRINT_HALT=y` 让 panic 停在原地
（芯片不重启，USB-Serial-JTAG 就不会反复重枚举），再开
`CONFIG_LV_USE_LOG=y` + `CONFIG_LV_USE_ASSERT=y/ASSERT_NULL/MALLOC`，用
`riscv32-esp-elf-addr2line` 解 `MEPC`，另可用 `esptool read-flash 0x310000 0x10000`
读出 coredump 分区（前 12 字节是 `esp_core_dump` 头，ELF 从偏移 12 开始），
再用 `espcoredump.py info_corefile -c <core> -t elf build/xxx.elf` 解析。

### 2. FreeType 光栅化器默认要 16KB 栈

`src/smooth/ftgrays.c` 的 `gray_raster_render()` 有 `TCell buffer[FT_MAX_GRAY_POOL]`，
`FT_RENDER_POOL_SIZE` 默认 **16384**，等于每渲染一个字形就要 16KB 栈。修法是把池
压到 4KB：`main/core/ui/ftoption_lvgl.h` 里 `#define FT_RENDER_POOL_SIZE 4096L`，
再由 `components/lvgl/env_support/cmake/esp.cmake` 用
`target_compile_definitions(freetype PUBLIC FT_CONFIG_OPTIONS_H="<绝对路径>")` 注入给
freetype 目标。池子不够时 `ftgrays` 会把字形切成水平带多次光栅化，**位图结果不变**，
只是笔画复杂的字首次稍慢。

### 3. S31 的 ROM 里带同名 `jd_prepare` / `jd_decomp`，LVGL 自带的 tjpgd 用不了

`G:\...\esp-idf\components\esp_rom\esp32s31\ld\esp32s31.rom.ld` 里写的是

```
jd_prepare = 0x2f800110;
jd_decomp  = 0x2f800114;
```

这是**强定义绝对符号**（不是 `PROVIDE`）。链接期它已经"定义"了这两个符号，于是
`liblvgl.a(tjpgd.c.obj)` 里的那份实现直接被丢进 "Discarded input sections"，
`nm` 只能看到 `2f800110 A jd_prepare`。运行时跳进 ROM 那一份，而 ROM 版的 `JDEC`
结构体布局和 TJpgDec R0.03 不同 → `jd_prepare` 永远返回 `JDR_FMT1(6)`，
任何调试日志、任何字段转储都不会出现（因为跑的压根不是我们的代码），
`CONFIG_LV_USE_TJPGD` 打开的 LVGL JPEG 图片解码器同样不可用。

这就是封面的解码不再走 LVGL 自带 tjpgd 的原因。我们现在的做法是换一个库：封面用
托管组件 **`espressif/esp_new_jpeg`**（独立的软解实现，符号不叫 `jd_*`，与 ROM 无冲突），
硬件 JPEG codec 留给 MJPEG 视频用。如果哪天必须用 TJpgDec，唯一的修法是复制一份到
自己组件里并改名避让：

```c
#define jd_prepare   tjpgd_prepare
#define jd_decomp    tjpgd_decomp
#define jd_mcu_load   tjpgd_mcu_load
#define jd_mcu_output tjpgd_mcu_output
#define jd_restart    tjpgd_restart
```

（后三个 ROM 里没有，但 LVGL 那份 `tjpgd.c` 仍会被 `lv_tjpgd.c` 拉进来，不一起改名
就是 `multiple definition`。）同时 `CONFIG_LV_USE_TJPGD` 保持关闭。

### 4. SPI DMA 完成中断里绝对不能打日志

`lvgl_port_flush_ready_cb()` 是 QSPI 传输完成中断。里面写 `ESP_LOGI(...)` 会在中断
上下文里 `vfprintf` → `__flockfile(&__stdout)` → 拿 newlib 的**递归**互斥锁，
而 `esp_libc` 的 `lock_acquire_generic()` 在 ISR 里遇到递归锁直接
`abort()`（`locks.c:145`）。现象：开机固定时刻 `abort() was called at PC …`，
coredump 里栈顶是 `panic_abort ← esp_system_abort ← abort ← lock_acquire_generic
← __flockfile ← vfprintf ← esp_log`，而真正想打的那行日志永远看不到。

这个坑是"整屏一次上屏"之后才踩到的：以前 128 行缓冲时单片传输只要 6~7ms，
诊断日志有 `>12ms` 的门限不会触发；换成 460 行后一次 21ms，门限被踩中，
于是每次整屏重绘都在中断里 printf。**诊断计时要放在任务上下文里做**
（`flush_cb` 里算好写进全局，由 LVGL 定时器打印）。

## 已知遗留

- 中文字形只靠 SD 卡里的 ttf（FreeType）；没插卡时仍是 Montserrat 拉丁字库。
  若要脱卡显示中文，得把字库放进 flash 分区（参考项目用 spiffs）。
- 封面只认内嵌的 JPEG（`image/jpeg` 的 APIC）与同目录 `.jpg/.jpeg`；PNG/WebP 会退到
  占位图；多张内嵌图时按 `pic_type==3` 优先，其余类型只等 300ms。
- TE 同步未启用。
- SD 卡只做了挂载与读吞吐，未做写测试、热插拔检测（本板无卡检测脚）。
- 字体加载是"一次性选一个文件"，没有做多字库回退（缺字会画成方框）。
- 封面软解 500×500 约 108ms，且在 PSRAM 里做最近邻缩放，还没做过性能优化。
- MJPEG 视频解码（硬件 JPEG codec + PPA）尚未实现，引擎目前空着。
- 解码失败的提示条还没有真实坏文件样本可验证（现盘上 38 首都能 `fopen` 成功，
  中文名问题已由代码页 936 解决），逻辑本身按"起播失败/解码错误"两条路径实现。
- 复位后若屏幕保持黑屏但日志正常，先确认 VCI_EN 时序与 40MHz 时钟。

### 列表页帧率（实测与取舍）

滚动时每帧耗时（`lv_timer_handler` 计时，460×398 的列表区整块重绘）：

| 版本 | 每帧 | 强制刷新一帧（基准） | 静止时的慢帧 |
|---|---|---|---|
| 初版（64 行缓冲、长名字循环滚动） | 34~37 ms | ~190 ms | 12 秒内 40+ 次 |
| 长名字改省略号 + 滚动条 AUTO | 34~37 ms | ~190 ms | 12 秒内 5 次 |
| 再把缓冲提到 80 行 | 34~37 ms | **153 ms** | 5 次 |
| 再打开 `LV_USE_PPA_IMG`（图像也走 PPA） | 34~37 ms | 159 ms | 5 次 |
| 长名字恢复循环滚动（周期拉到 9s） | 34~37 ms | 159 ms | 回到 30+ 次 |

结论：
- **34~37 ms/帧（约 28fps）是这台硬件的整屏滚动上限**：460×398 ≈ 183K 像素，软件渲染吞吐约 5M 像素/秒，跟卡片圆角、字号、PPA 都无关（把圆角改成 0 实测帧时间一点没变）。
- 真正能省的是"别烧无用的帧"：长名字的循环滚动是**常驻动画**，列表静止时也在每帧把自己标脏重绘，
  所以现在滑列表时由 `SCROLL_BEGIN` 暂停、`SCROLL_END` 立刻恢复（不再用 1.2 秒定时器）。
- 绘制缓冲放到 PSRAM（**双缓冲** 128 行 ×2，`alloc_bufs()` 的 `psram_lines` 首项）后，块数降下来，
  而且渲染下一块时上一块正被 DMA 往屏上送 —— 渲染和 QSPI 传输重叠，整屏耗时明显下降。
- 想再往上只有减像素：缩短列表区高度，或者改成翻页滚动（一次手势只画一帧）。
### 拖动滚动（列表页跟着手指走）

```c
lv_obj_set_scroll_dir(s_band, LV_DIR_VER);   /* 只竖向：列表跟手指走，松手后 LVGL 自己算惯性 */
```

- 竖向交给 LVGL 原生拖动滚动：`LV_DIR_VER` + `LV_SCROLLBAR_MODE_AUTO`，拖动中点哪行都不会误触发点击
  （`on_selected` 用 `lvgl_port_touch_moved()` 早退）。
- **惯性滑行**：`virtual_list_create()` 里 `lv_obj_set_scroll_momentum(list, true)`（不回弹）。
  松手后列表按抬手速度继续减速滑行；滑行中手指再按下去是"刹车"，
  `touch_read_cb()` 在新按下时检测到 `lv_indev_get_scroll_obj()!=NULL` 就把这次触摸记成"移动过"，
  松手时不会把刹车这一下变成行点击切歌。
- 横向仍然交给共享手势：`list_swipe_cb` 只处理 `LV_DIR_RIGHT`（`go_back()`：
  按 `s_origin` 回菜单或播放页），**左滑什么都不做**（设置类页面一律不准左滑离开），
  上下方向**不触发返回**——列表靠竖向拖动滚动，竖滑当返回会和滚动打架（一次竖滑既滚列表又退出）。
- 一帧 30~35ms（双缓冲后渲染与 QSPI 重叠），跟手性可用；惯性由 LVGL 按抬起时的速度算。
- `s_vlist` 的 `LV_EVENT_SCROLL_BEGIN` 暂停行标题跑马灯；`LV_EVENT_SCROLL_END` 只认带 indev 参数的真结束
  （惯性滑行中 `lv_obj_scroll_by(ANIM_OFF)` 每拍发的那对 `END(NULL)` 被忽略），列表静止后立刻恢复。
## 列表页上屏：虚拟列表 + TTF 文件缓存

正文和标题共享一份 TTF。文件不超过 6 MiB 且可保留至少 6 MiB PSRAM 时，启动时将文件读入 PSRAM，避免滚动时和音频争用 SD 卡。分配或读取失败时仍使用文件方式打开 TTF。FreeType 字形缓存预算不变。

COM14 实测：播放 MP3 时对 34 首歌曲的队列往返滚动 80 帧，每步 23 px，计时包含滚动和 `lv_refr_now()`。平均耗时 52.7 → 42.2 ms，最大耗时 161.3 → 44.7 ms，超过 50 ms 的帧数 16 → 0。该测试不含手指输入及调度等待。

### 虚拟列表（`main/ui/virtual_list.c`）

- 结构：一个透明占位对象撑出 `item_count * item_height` 的内容高度，容器里只放
  `row_count = 可视行数 + 2` 个行槽；`LV_EVENT_SCROLL` 里按 `scroll_y` 算出
  `[first, last]`，把出界的行槽回收、按新下标重新绑定。
- 行高必须固定（`ITEM_H 74` = 卡片 64 + 间隙 10），否则没法用下标算 y 坐标。
- 行槽下标存在 `lv_obj_set_user_data(row, (void *)(index + 1))` —— 不存 `index` 本身，
  因为 0 会变成 NULL，点击回调里就没法区分"没绑定"和"第 0 行"。
- 绑定由页面提供的 `bind_cb` 填文字/颜色，点击由 `selected_cb` 回传下标；
  当前播放行用强调色，目录行、返回行、根目录行各是一种 `kind`。
- `virtual_list_set_marquee()` 统一开关行标题的循环滚动：`SCROLL_BEGIN` 暂停，真 `SCROLL_END`（带 indev 参数）立刻恢复（无延迟定时器）。
- 行标题字体用 TTF（`font_ttf_get()`，中文完整），TTF 不可用时退回内置字体。行槽创建时设置尺寸和样式，滚动仅更新行内容与颜色；标题直接引用曲库数据，序号只在对应行首次可见时格式化。

### 字形缓冲进 PSRAM（`main/core/ui/lvgl_font_mem.c`，仅 LVGL 9.6 时期有效）

> LVGL 降回 8.4 后该模块已删除（8.4 没有 draw_buf 体系），下面是 9.6 时期的历史记录。

`lv_draw_buf_get_font_handlers()` 拿到的是**只给字体用**的一组 draw_buf 回调，把其中
`buf_malloc_cb` / `buf_free_cb` 换成走 `heap_caps_aligned_alloc(MALLOC_CAP_SPIRAM)` 即可，
字形 LRU 缓存（`LV_FREETYPE_CACHE_FT_GLYPH_CNT`）仍然照常按数量淘汰。预算 4MB，
超了或 PSRAM 分配失败就退回原来的回调（宁可占内部 RAM，也不让字消失）。

三个必须记住的细节：

1. **PSRAM 指针必须用 `heap_caps_free()` 还**。交给 LVGL 原来的 free（最终 newlib
   `free()`）会把外部 RAM 指针当内部堆处理，堆直接写坏，几秒后随机崩。
2. **零字节请求必须返回 NULL**。宽或高为 0 的空字形 `size == 0`，如果给它一块非 NULL
   缓冲，`lv_draw_buf_create_ex()` 会造出一个 `data == NULL` 的 draw_buf。
3. **LVGL 会对"被裁空的区域"调用 `lv_memzero(NULL, 0)`**。`lv_draw_buf_clear()` 里
   `lv_draw_buf_goto_xy()` 先返回 NULL，接着 `lv_memzero(buf, 0)` 命中
   `LV_ASSERT(dst != NULL)`，整机卡死在 LVGL 里（表现为 task_wdt）。
   `components/lvgl/src/stdlib/clib/lv_string_clib.c` 的 `lv_memset()` 已加本地补丁：
   零长度 + NULL 直接返回，其余情况仍然断言。

实机日志：

```
I (1663) font_mem: 字形缓冲已改到 PSRAM（预算 4096 KB，对齐 64 字节）
I (2366) app: 加载字体前：内部 RAM 余量 290383 B，PSRAM 余量 16533068 B
I (2432) app: 字体加载后：内部 RAM 余量 263147 B
I (12512) vlist: 虚拟列表：64 项 × 74 px（行槽 8，可视高 398）
```

## 在线音乐（WiFi + 网易云接口）

在线音乐服务器：`https://music.api.yezau.com/`（443），由 `main/core/network/online_api.h`
中的 `ONLINE_API_HOST` 统一配置。使用 api-enhanced 风格的网易云接口，音质 `exhigh`（320k）。
API 请求校验 HTTPS 证书链和主机名。

| 模块 | 作用 |
| --- | --- |
| `core/network/wifi_mgr.c` | IDF 原生 STA：成功获取 IP 后保存至 NVS（`wifi/station`），按需重连 |
| `core/network/online_api.c` | `esp_http_client` + 自写极简 JSON 取值（IDF 6.1 没有 `json` 组件，抠三个字段不值得加依赖） |
| `ui/online_ui.c` | 页面：搜索条 + 输入面板、结果列表、WiFi 状态行、配网弹层 |
| `ui/player_ui.c`、`ui/lyrics_ui.c` | 本地和在线共用播放页与全屏歌词页 |
| `core/music/music_player.c` | 新增 `music_player_play_path()`：播网络下载来的文件，歌名/歌手来自接口 |

### 数据流

```
进在线音乐页 → music_player_release()（停本地播放、释放解码任务/DMA）
点搜索条 → 键盘输入英文关键词 → 搜索(/search) → 列表
点一首 → 先查 SD 缓存，命中直接播放，无需请求播放地址
       → 未命中：取直链 → HTTP → PSRAM 环形缓冲 → 解码 → I2S，同时写入 SD 临时文件
       → 播放进度超过 250 ms 后再补封面和歌词，不阻塞起播
```

MP3、FLAC、AAC、WAV 使用 512 KiB 环形缓冲，预缓冲 96 KiB 后起播，短文件收完即播。
暂停或缓冲区满时网络任务等待，不覆盖未读数据。网络抖动时解码器等待后续数据。
SD 卡写入失败不打断流播；完整收取并成功关闭临时文件后才改名为 `track.<ext>`。
兼容已有大于 64 KiB 的缓存，其他格式仍需先下载完整文件。缓存目录为 `/sdcard/online/<id>/`。

**一首歌一个子目录**（`online/<id>/`）不是为了好看：`cover_art` 的兜底链会给"同目录的图"
当封面、`lyrics_load()` 会给"与音频同名的 `.lrc`"当侧车歌词，把三样东西放在一起就都不用额外接线，
也不会串到别的歌上。

### 必须带 `realIP`（否则"全网都没版权"）

服务端部署在境外，网易云按请求的来源 IP 判区域版权。不带 `realIP` 时实测抽 36 首**只有 5 首**能出直链，
`/check/music` 对能播的歌也回 `"亲爱的,暂无版权"`；带上任一国内 IPv4（`online_api.c` 的
`ONLINE_API_REAL_IP`，当前 `116.25.146.177`）后同一批 **16/16** 全部出链。

这不是音质/会员问题：`fee=0` 的免费曲不带 `realIP` 一样 404，降到 `standard`/`br=128000` 也还是 `null`。
VIP 曲目即使带 `realIP`，`exhigh` 仍会 `null`、只能拿 128k，所以降级链保留。

### 没版权怎么办：音质逐级降级

这台设备没登录，`exhigh`（320k）对很多曲目直接回 `url: null`（版权/会员限制），
但同一首歌的 `standard`（128k）通常是免费的。所以 `online_api_get_url()` 按
`exhigh → higher → standard` 逐档试，拿到哪档就用哪档，日志会打：

```
W (61230) online: 歌曲 3342319503 的 exhigh 直链不可用（code=404），降一档再试
I (62110) online: 歌曲 3342319503 降到 standard 才拿到直链
```

只有明确拿不到播放地址时才降低音质。搜索和取直链遇到连接或读取超时会自动重试一次，
失败后保留原列表，不再把网络故障当成版权限制，也不会擅自切换到其他歌曲。

### 搜索输入（纯英文）

页面上是一条圆角搜索条，点一下从底部升起输入面板：一行 `lv_textarea` + `lv_keyboard`
（`LV_KEYBOARD_MODE_TEXT_LOWER`）+ 右上角"取消"。

- **只收 ASCII**：`lv_textarea_set_accepted_chars()` 限定字母数字和 ` -_&.+()'`。
  中文得靠拼音输入法，LVGL 内置键盘没有，所以中文歌名要用歌手拼音或英文关键词搜
  （接口本身支持中文，`urlencode` 那层没动，将来接上中文输入法即可）。
- 点键盘右下角的 **√（`LV_EVENT_READY`）** 才发起搜索；面板右上角"取消"收起面板。
- 面板是页面上的浮层，打开时会 `lvgl_port_set_swipe_cb(NULL)` 把滑动关掉（打字时别把页面带走），
  收起时重新装回 `page_swipe_cb` —— 这一步漏了就会重演歌词页"滑过一次之后整页失灵"的老毛病。


### 在线播放导航

从左到右为搜索列表、播放页、全屏歌词。点歌后进入播放页，左滑看歌词、右滑返回列表，保留搜索结果和滚动位置。列表左滑返回当前歌曲，右滑或点返回退出在线模式并停止播放。

播放页的上一首、下一首按当前搜索结果循环切换，左下角列表按钮返回搜索页。播放结束后点播放键可重播。歌词稍后下载完成时，已打开的歌词页会自动显示并同步到播放位置。

### WiFi 配网

从「设置 → Wi-Fi 设置」或在线音乐的 Wi-Fi 按钮选择热点并输入密码。固件不预置网络，获取 IP 后才保存凭据，连接失败保留上次成功的配置。兼容读取旧版 `wifi/ssid` 和 `wifi/pass`。

配网、在线列表、对时和网络请求按需使用 Wi-Fi。离开列表或列表空闲 30 秒后，等待流播接收和后台下载结束，再延迟约 2.5 秒释放驱动；播放页切歌命中缓存无需重新联网。

### 内存：带 WiFi 之后的四次让步（重要）

16 MB 板使用单个 8 MiB factory 应用分区（0x10000 至 0x80FFFF），不支持双槽 OTA。保留原板 NVS、SPIFFS、assets、coredump 地址，原 OTA 元数据区 0xE000–0xFFFF 留空。旧双槽板须先核对并更新分区表，不能直接 app-flash 超过 4 MiB 的应用。
WiFi 协议栈 + mbedTLS + esp_http_client 一共吃掉约 760KB flash，
更要紧的是**内部 RAM** —— 加完 WiFi 后 LVGL 的绘制缓冲把 DMA 池吃光，
SD 卡连 512B 的临时 DMA 缓冲都申请不到，正在放的歌会直接断（`allocate_dma_buf: not enough mem`），
HTTPS 握手也会因为 `mbedtls` 申请不到内部缓冲而 `-0x6E00`。为此做了四件事：

1. **LVGL 绘制缓冲整块搬进 PSRAM**（`main/core/ui/lvgl_port.c` 的 `alloc_bufs()`）：
   **双缓冲** 128 行 ×2（每块 117,760 B）放外部 RAM，内部 RAM 立刻从 51KB 回到 140KB；
   双缓冲还能让"渲染下一块"和"上一块正在 DMA"重叠，这是列表翻页不那么卡的主要原因。
   两个前提缺一不可：
   - `main/core/hardware/display.c` 的 `io_config.flags.psram_dma_direct = 1`，让 SPI 直接把
     PSRAM 当 DMA 缓冲用，不再往内部 RAM 申请等大的临时缓冲（S31 走 MSPI+GDMA，
     `SOC_PSRAM_DMA_CAPABLE=1`，IDF 的 `esp_lcd_io_spi.h:42` 有这一位）；
   - `flush_cb` 里**必须**先 `esp_cache_msync(..., ESP_CACHE_MSYNC_FLAG_DIR_C2M)` 再调
     `esp_lcd_panel_draw_bitmap`。S31 的 PSRAM 在 cache 后面，驱动不做回写，
     少了这一步就会刷出旧像素（花屏 / 竖向黑带）。缓冲在内部 RAM 时不走这条路（`esp_ptr_external_ram()` 判断）。
   代价是 PSRAM 带宽受限，所以高度只给到 128 行而不是整屏。
2. **WiFi/mbedTLS 省着用**：静态接收缓冲 2 个、动态接收 8 个、静态发送最多 8 个、`RX_BA_WIN 4`
   （不能大于静态接收缓冲的两倍，否则 `wifi_init.c` 里直接 `#error`）、`SSL_IN_CONTENT_LEN` 4KB。
3. `espaudiocore` 的文件读缓冲回到 PSRAM 优先（之前为躲 sdmmc 报错挪进内部 RAM，反而白吃 64KB）。
4. 联网请求前后调 `music_player_net_enter()` / `net_leave()`，让正在播的歌先让出内部 RAM，
   请求结束再恢复 —— TLS 峰值期间少一个 SD 读任务在抢缓冲。


### 实测（2026-11-21，COM14）

```
I (22893) wifi: 拿到 IP：192.168.1.83（RSSI -51 dBm）
I (44041) online: HTTP 开始：内部 RAM 80955 B（最大块 31744）
I (61237) online: 搜索响应 18856 字节
I (61260) online: 搜索「华语流行」拿到 24 首
I (68043) online: HTTP 开始：内部 RAM 60323 B（最大块 31744）
I (109175) online: 已下载 6659178 字节 → /sdcard/online/3342319503/track.mp3
I (109178) online: 封面已下载 41233 字节
I (109180) online: 歌词已写入 2841 字节
I (109200) music: play_external → /sdcard/online/3342319503/track.mp3
I (109252) music: 开始播放在线曲目：明知故犯
I (109282) music: DAC 采样率同步为 44100 Hz（2 声道 / 16 bit，输出 32bit slot）
```

整条链路（配网 → 搜索 → 点行取直链 → 下载 6.6MB → 播放，原始 44.1kHz 直出）跑通，
全程没有 `allocate_dma_buf` 报错、没有看门狗、没有 assert。

### 已知限制

- 目录 `歌单1` 之类空目录不会列出来；在线缓存目录 `/sdcard/online/<id>/` 首次播放时自动创建。
- 搜索结果只取前 24 条；不支持翻页。
- 页面里没有中文输入法，搜索框只收 ASCII（要搜中文歌请用歌手拼音或英文关键词）。
