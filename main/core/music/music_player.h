#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 极简本地音乐播放器：扫 SD 卡目录 → espaudiocore 解码 → I2S/DAC → 播放器界面
 *
 * 分工：
 *  - 解码全部交给 espaudiocore（文件 → I2S，内部自建解码任务并自己重配 I2S 时钟）
 *  - 本模块只做「选文件、切歌、暂停/继续、把进度和时间推给 UI」
 *
 * 线程模型：espaudiocore 的事件回调跑在解码任务里，绝对不能碰 LVGL；
 * 本模块只置标志位，真正的 UI 刷新放在 LVGL 定时器（LVGL 任务上下文）里做。
 */

/**
 * @brief 初始化：扫描曲目目录，创建一个只刷新界面的 LVGL 定时器
 *
 * 不自动播放，由调用方决定播哪首（见 music_player_play）。
 *
 * @return ESP_OK 表示目录可访问（哪怕是空目录）
 */
esp_err_t music_player_init(void);
// Call once before creating the player UI, outside the LVGL lock.
void music_player_prepare_library(void);

/**
 * @brief 重新扫描曲库（设置 → 扫描音乐）
 *
 * 与 music_player_init() 用同一份扫描逻辑：清空曲目表与目录表后重新扫
 * 根目录及多级子目录。只扫表，不断开正在播的歌。
 */
esp_err_t music_player_rescan(void);

/**
 * @brief 取第 idx 首的完整路径（含子目录）
 * @return ESP_OK / ESP_ERR_INVALID_ARG（越界或缓冲太小）
 */
esp_err_t music_player_build_path(int idx, char *out, size_t out_len);

/**
 * @brief 把当前曲目表写成播放列表文件（一行一首的完整路径）
 *
 * 设置 → 扫描音乐 里"扫描后创建播放列表"用；覆盖写。
 */
esp_err_t music_player_write_playlist(const char *file_path);

/** @brief 可播放曲目数量 */
int music_player_track_count(void);
bool music_player_library_incomplete(void);

/** @brief 第 idx 首的文件名（不含路径），越界返回 NULL */
const char *music_player_track_name(int idx);

/** @brief 当前曲目下标，无曲目时为 -1 */
int music_player_current(void);

/**
 * @brief 当前曲目元数据里的歌名（ID3 TIT2 / Vorbis TITLE / M4A Title）
 *
 * 文件标签，解码器打开文件后才读得到，所以起播瞬间可能还是空串；
 * 界面可以先用 music_player_track_name() 兜底，看到这个变成非空再换。
 * 在线曲目不走这里（用接口给的歌名）。
 */
const char *music_player_meta_title(void);

/** @brief 当前曲目元数据里的演唱者，未标注时为空串 */
const char *music_player_meta_artist(void);

/** @brief 子目录数量（根目录本身不算，它用 folder == -1 表示） */
int music_player_folder_count(void);

/** @brief 第 idx 个子目录相对路径，越界返回 NULL */
const char *music_player_folder_name(int idx);

/** @brief 第 idx 首曲目所属目录下标；-1 表示根目录 */
int music_player_track_folder(int idx);

/** @brief 某个目录下的曲目数（folder 传 -1 即根目录） */
int music_player_folder_track_count(int folder);

/**
 * @brief 请求播放第 idx 首（异步：投递到控制任务，不阻塞调用者）
 *
 * 界面线程调用它而不是 music_player_play()：后者会阻塞到解码任务退出，
 * 在持 LVGL 锁的触摸任务里调用会让整屏冻住。
 */
void music_player_post_play(int idx);
bool music_player_post_stop(void);

/**
 * @brief 播放第 idx 首（同时同步 DAC 采样率与界面总时长）
 *
 * @return ESP_OK 起播成功
 */
esp_err_t music_player_play(int idx);

/**
 * @brief 播放指定路径的文件（在线音乐下载到卡上的临时文件，不在扫描列表里）
 *
 * 歌名/歌手来自接口，只有它们和本地曲目不同（顶部信息显示歌名 + ONLINE）。
 * 注意：会阻塞到旧解码任务退出，界面线程请用 music_player_post_play_path()。
 */
esp_err_t music_player_play_path(const char *path, const char *title, const char *artist);

/**
 * @brief 异步投递"播放这个文件"（界面线程安全）
 */
void music_player_post_play_path(const char *path, const char *title, const char *artist);

struct online_stream;
bool music_player_post_stream(struct online_stream *stream, const char *path,
                              const char *title, const char *artist, int duration_ms);

/** @brief 播放/暂停切换（未起播时无动作） */
esp_err_t music_player_toggle_pause(void);

/** @brief 下一首（循环），没有曲目时返回 ESP_ERR_INVALID_STATE */
esp_err_t music_player_next(void);

/** @brief 上一首（循环） */
esp_err_t music_player_prev(void);

/**
 * @brief 播放顺序（左下角循环图标控制的三种模式）
 *
 * 顺序播放：一首放完接下一首，末尾回到第一首；
 * 单曲循环：一首放完重放这一首（用户手动点下一首仍然会换歌）；
 * 随机播放：把"无限播放序列"切成"每 N 首一块"，每块用块号做种子做
 *           Fisher-Yates 洗牌（同 nightplayer 的 shuffle_player），位置
 *           只需一个 uint64，所以上一首/断点都能精确回退。
 */
typedef enum {
    MUSIC_ORDER_SEQ = 0,      /**< 顺序播放 */
    MUSIC_ORDER_LOOP_ONE = 1, /**< 单曲循环 */
    MUSIC_ORDER_SHUFFLE = 2,  /**< 随机播放 */
} music_order_t;

/** @brief 当前播放顺序 */
music_order_t music_player_order(void);

/** @brief 设置播放顺序（会写 NVS，下次开机沿用） */
void music_player_set_order(music_order_t order);

/** @brief 顺序 → 单曲 → 随机 → 顺序，返回切换后的模式 */
music_order_t music_player_cycle_order(void);

/** @brief 模式的中文名（"顺序播放"/"单曲循环"/"随机播放"） */
const char *music_player_order_name(music_order_t order);

/** @brief 仅供自测：登记一条提示条（走与真实按键相同的 post_toast 通道） */
void music_player_test_toast(const char *text);

/**
 * @brief 播放列表（顺序播放走这张表；默认 = 全部曲目按扫描顺序）
 *
 * 列表页长按多选后点"确定"会把选中的曲目追加进来；扫库后整表复位。
 * 序号 pos 是"表内位置"，不是曲目下标。
 */
#define MUSIC_MAX_TRACKS 10000

int music_player_playlist_count(void);

/** @brief 表内第 pos 位的曲目下标；越界返回 -1 */
int music_player_playlist_at(int pos);

/** @brief 曲目下标在表内的位置；不在表里返回 -1 */
int music_player_playlist_pos_of(int track_idx);

/** @brief 追加一组曲目下标（已在表里的跳过，满了截断）；只记表，不改当前播放 */
esp_err_t music_player_playlist_append(const int *idx, int n);

/** @brief 清空播放列表（空表时顺序播放取不到下一首） */
esp_err_t music_player_playlist_clear(void);

/** @brief 从播放列表里移除一组曲目（不在表里的跳过）；只改表，不动当前播放 */
esp_err_t music_player_playlist_remove(const int *idx, int n);

/** @brief 当前是否在播放（暂停时返回 false，用户主动停止也返回 false） */
bool music_player_is_playing(void);
void music_player_remote_key(bool play, int skip);

/**
 * @brief 联网请求前调用：本来在播就暂停，避免 TLS 握手抢内部 RAM 把 SD 读搞崩
 *
 * 现象：HTTPS 握手期间 mbedtls 与 SDMMC 抢内部 DMA 内存，播放会刷
 * `allocate_dma_buf: not enough mem`，声音断断续续。暂停一下既省内存也省事。
 */
void music_player_net_enter(void);

/** @brief 联网请求后调用：只有 net_enter 真的暂停过才恢复播放 */
void music_player_net_leave(void);

/**
 * @brief 扫描前调用：正在播就停掉解码任务，把解码器/任务栈/DMA 全释放掉
 *
 * 扫描本身要读 SD、还可能解 JPEG 预渲染封面，与播放抢同一套 PSRAM 与
 * 内部 DMA 内存。这里直接把播放会话结束掉最省事，扫描完再从头起播。
 *
 * @note 只能从界面线程调用（内部会碰 player_ui_*）。
 * @return 扫描结束后应该恢复的曲目下标；-1 表示不恢复（本来没播、暂停中、
 *         或播的是在线曲目）
 */
int music_player_scan_enter(void);

/**
 * @brief 扫描后调用：resume_idx >= 0 时异步重新起播
 * @param resume_idx music_player_scan_enter() 的返回值
 * @note 只能从界面线程调用；投递走命令队列，不会在调用处阻塞。
 */
void music_player_scan_leave(int resume_idx);

/** @brief 播放器当前曲目进度百分比 0..100（供界面外部查询） */
uint8_t music_player_progress_percent(void);

/** @brief 当前播放位置（毫秒），歌词滚动用；没在播放时为 0 */
int64_t music_player_position_ms(void);
uint32_t music_player_seek_session(void);
bool music_player_post_seek(uint32_t session, int32_t target_ms);
bool music_player_seek_pending(void);

/** @brief 当前曲目时长（毫秒）；解码器还没报出来时为 0 */
int64_t music_player_duration_ms(void);

/** @brief 当前播的是不是"外部路径"的曲目（在线音乐下载的临时文件） */
bool music_player_is_external(void);
bool music_player_stream_starting(void);
bool music_player_external_finished(void);

/**
 * @brief 停掉当前播放并释放解码资源（解码任务 / 解码器 / DMA）
 *
 * 在线音乐页进入时调用：那边要下载、TLS 握手，跟本地播放抢内部 RAM 和 PSRAM，
 * 干脆把会话整个结束掉。与 music_player_scan_enter() 的区别是不返回续播下标、
 * 也不管暂停态 —— 进入在线音乐就是"不要放本地了"。
 *
 * @note 只能从界面线程调用：内部会碰 player_ui_*，并且阻塞到解码任务退出
 *       （通常几十毫秒）。
 */
void music_player_release(void);

#ifdef __cplusplus
}
#endif
