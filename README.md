# ZeroPlayer for FPN Pro · ESP32-S31 随身音乐播放器

面向 **POD NANO S31** 的触屏音乐播放器固件。可以离线浏览 SD 卡曲库，也可以连接 Wi-Fi 搜歌、边播边缓存。播放页把封面、曲目和同步歌词放在相邻屏幕，左右滑动就能切换。
目前仍处于测试阶段，仅完成本地播放和在线播放的开发，后续会继续扩展功能。
感谢由ZYFDroid开发的NightPlayer为本项目提供技术参考https://gitee.com/ZYFDroid/night-player-fake-pod-nano/

## 功能
⚠️在线音乐仍处于测试阶段，可能会频繁更换服务器及接口调用方式，不保证百分百可用，可自行尝试替换为自己的网易云API接口
| 模块 | 使用体验 |
| --- | --- |
| 本地音乐 | 按文件夹或播放列表浏览 MP3、FLAC、WAV、AAC、OGG 等音乐。曲库上限 10,000 首，虚拟列表按需绘制可见行。支持顺序、单曲循环和随机播放。 |
| 在线音乐 | 搜索歌曲，通过环形缓冲区（RingBuf）流式播放，并可缓存到 SD 卡。依赖第三方服务 `music.api.yezau.com`，可用性取决于服务和曲目权限。 |
| 封面与歌词 | 读取同名 LRC 歌词，随播放进度滚动。背景可选原图、压暗或模糊，当前歌词根据背景亮度和色调调整高亮颜色。 |
| 本地均衡器 | 在音频解码后进行多段 EQ 调节。可选择预设或拖动竖直滑条 |
| 时钟与定时停止 | 按板载 RTC 的时间停止播放。可手动调整时间，联网后自动校时，使用北京时间（UTC+8）。 |
| 网络与启动 | 从设置或在线音乐进入 Wi-Fi 配置，连接成功后将凭据保存在设备 NVS。网络按需启停。默认开机显示播放列表，不自动播放。 |

## 操作速查

- **播放页左右滑**：左滑查看歌词，右滑返回列表。在线模式左侧是搜索结果。
- **点按进度条**：原位放大，拖动查看目标时间，松手跳转并同步歌词。再次点击进度条或空白处收起。暂停时跳转仍保持暂停。
- **跳转范围**：支持本地文件和完成缓存后重新播放的在线文件；未缓存的顺序流不支持跳转。
- **上滑**：打开九宫格，末项可选择启动页。下滑优先关闭九宫格。
- **下滑**：在非滚动列表区域打开快捷面板，查看时间、电量，控制播放、亮度和音量。
- **本地播放页右下角菜单**：进入 EQ 或定时停止。在线模式不显示该入口。

## 硬件与存储卡

目标为 ESP32-S31，配备 16 MiB Flash、16 MiB PSRAM、460 × 460 CO5300 QSPI AMOLED、CST820 触控和 CS43131 DAC。其他板型需核对引脚、电源和外设配置。

SD 卡根目录示例（固件挂载点为 `/sdcard`）：

```text
music/
  专辑名/
    歌曲名.flac
fonts/
  font.ttf（测试使用的是官方固件同个字体文件）
```

建议在 `fonts/` 中放入含中文字符的 TTF 字体，界面通过 FreeType 加载。歌词与音频放在同一目录，文件名仅扩展名不同。

## 从源码构建

使用 ESP-IDF 6.1.1、Node.js 和 npm。工程已固定目标 `esp32s31`，包含 LVGL 8.4 和本地组件；首次构建需联网获取 FreeType 和 JPEG 组件。
请确保解码库组件等也安装完成，附在文字末尾

仓库不分发系统字体。先准备一份有权使用、含中文字符的 TTF，替换下方字体路径，在已激活 ESP-IDF 的终端中从项目根目录运行：

```sh
npm install --no-save --package-lock=false lv_font_conv@1.5.3
node gen_symbols.js
node gen_font_menu.js "path/to/Chinese.ttf"
idf.py build
```

生成的 `main/ui/font_menu_30.c` 用于部分菜单及缺少 SD 卡字体时的回退。更换内置字体后需重新生成并编译。SD 卡上的运行时字体可单独更换。

**烧录前先备份并核对分区表。** 本工程的 [分区表](partitions.csv) 在 `0x10000` 处使用单个 8 MiB `factory` 应用分区，不支持双槽 OTA 回滚。旧版双 4 MiB 分区不能直接写入超过 4 MiB 的应用。仅在板卡、引导程序和分区表均匹配时使用 `idf.py -p PORT app-flash` 更新应用，`PORT` 替换为实际串口。

## 代码导航

- [音乐引擎](main/core/music)：曲库、队列、封面、同步歌词和 EQ。
- [网络](main/core/network)：Wi-Fi、在线接口与流式缓存。
- [硬件](main/core/hardware)：显示、触控、按键、时钟、SD 卡和音频输出。
- [界面](main/ui)：播放器、虚拟列表、快捷面板与设置。
- [组件](components)：本地驱动、LVGL 和音频解码组件。第三方代码的许可说明见各组件目录及 [解码库许可清单](components/espaudiocore/THIRD_PARTY_LICENSES)。

## 使用的部分第三方库
https://github.com/kanfandelong/espaudiocore

https://github.com/espressif/esp-adf-libs/blob/master/esp_new_jpeg

https://github.com/espressif/esp-iot-solution/tree/master/components/display/tools/esp_lvgl_adapter

