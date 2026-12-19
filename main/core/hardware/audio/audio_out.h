#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2s_types.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 板载音频输出：I2S1 主机 + CS43131 耳机 DAC
 *
 * 硬件（见 hw_pod_nano_s31_v1_开发者硬件说明.md §6）：
 *  - I2S1 只做输出：BCK=GPIO52、WS=GPIO51、DIN(数据)=GPIO50
 *  - MCLK 由 CS43131 板载 24.576MHz 晶振直供，ESP32 不输出 MCLK
 *  - CS43131 走独立 I2C1：SDA=GPIO55、SCL=GPIO54、RESET=GPIO53（低有效）
 *  - I2S0 留给 PDM 麦克风，两条总线互不占用
 *
 * 数据格式：32bit / sample（CS43131 的 ASP 配置 0x05000A/B=0x07/0x0F 要求），
 * Philips 标准 I2S 时序，主机模式。解码库按 32bit slot 写入 int32 左对齐采样。
 */

/**
 * @brief 初始化 I2S 输出通道（不启动 CS43131）
 *
 * @param[out] tx_out 返回的发送通道句柄，供解码库写入 PCM
 * @return ESP_OK 成功
 */
esp_err_t audio_out_init(i2s_chan_handle_t *tx_out);

/**
 * @brief 初始化 CS43131（复位 → 探测 → 完整寄存器配置）
 *
 * 必须在 audio_out_init() 之后调用：DAC 上电序列需要 ASP 时钟存在。
 *
 * @return ESP_OK 成功；ESP_ERR_NOT_FOUND 未探测到 DAC
 */
esp_err_t audio_out_dac_init(void);

/**
 * @brief 按解码出的采样率同步 CS43131 的 ASP 采样率
 *
 * 解码库会自己重配 I2S 时钟，但 DAC 不会自己跟着变，
 * 所以每首歌起播后拿到真实采样率时要调一次本函数。
 *
 * @param rate 采样率（32000/44100/48000，其它值会就近取整）
 * @return ESP_OK 成功
 */
esp_err_t audio_out_set_sample_rate(uint32_t rate);

/**
 * @brief 设置 DAC 数字音量
 *
 * @param vol 0x00 = 0dB（最大），0xFF = 数字静音
 * @return ESP_OK 成功
 */
esp_err_t audio_out_set_volume(uint8_t vol);


/**
 * @brief 读回 DAC 当前数字音量寄存器
 *
 * 用于启动自检：CS43131 的 I²C 写失败是静默的，读一次才能确认真的生效。
 *
 * @param[out] vol 读到的寄存器值（0x00 = 0dB，0xFF = 最小）
 * @return ESP_OK 成功
 */
esp_err_t audio_out_get_volume(uint8_t *vol);

/**
 * @brief DAC 数字静音（PCM_MUTE，0x090003 的 bit[1:0]）
 *
 * 与"把音量写到 0xFF"不同：mute 是真正的数字静音，不残留底噪，
 * 切歌/调零时用它，恢复时传 false。
 *
 * @param mute true = 静音
 * @return ESP_OK 成功
 */
esp_err_t audio_out_set_mute(bool mute);

/** @brief 取 I2S 发送通道句柄（未初始化时为 NULL） */
i2s_chan_handle_t audio_out_get_i2s(void);

/** @brief CS43131 是否已就绪（未探测到 DAC 时为 false，播放仍会走 I2S 但听不到声） */
bool audio_out_dac_ready(void);

#ifdef __cplusplus
}
#endif
