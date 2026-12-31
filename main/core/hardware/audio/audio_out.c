#include "core/hardware/audio/audio_out.h"
#include "core/network/wireless_mode.h"
#include "core/hardware/usb_disk.h"

#include <stdbool.h>
#include <string.h>

#include "core/hardware/audio/cs43131.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "audio_out";

/* ---- 引脚（与硬件说明 §6 一致） ---- */
#define AUDIO_I2S_PORT     I2S_NUM_1      /* I2S0 留给 PDM 麦克风 */
#define AUDIO_PIN_BCK      GPIO_NUM_52
#define AUDIO_PIN_WS       GPIO_NUM_51
#define AUDIO_PIN_DOUT     GPIO_NUM_50

/* DMA 链参数：每帧 = 左右各 1 个 32bit slot = 8 字节。
   511 而不是 512：单个 DMA 描述符缓冲上限 4092 字节（512x8=4096 会被驱动截断告警），
   511x8=4088 是安全上限。 */
#define AUDIO_DMA_FRAME_NUM 511

#define AUDIO_DEFAULT_RATE 48000

/* 起播默认音量（参见 cs43131_set_volume 的编码：0x00=0dB，越大约衰减） */
#define AUDIO_DAC_DEFAULT_VOL 0x20

static i2s_chan_handle_t s_tx;
static bool s_dac_ready;

esp_err_t audio_out_init(i2s_chan_handle_t *tx_out)
{
    if (s_tx != NULL) {
        if (tx_out) {
            *tx_out = s_tx;
        }
        return ESP_OK;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_PORT, I2S_ROLE_MASTER);
    /* 必须在 i2s_new_channel 之前覆盖默认的 6x240，否则改了也不生效 */
    chan_cfg.dma_desc_num = wireless_enabled() ? 6 : 9;
    chan_cfg.dma_frame_num = boot_mode_get() == BOOT_UAC ? 96 : (wireless_enabled() ? 256 : AUDIO_DMA_FRAME_NUM);
    chan_cfg.auto_clear = true; /* 下溢时自动补 0，避免重复播放最后一段旧数据 */

    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建 I2S 通道失败：%s", esp_err_to_name(err));
        return err;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_DEFAULT_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED, /* MCLK 由 CS43131 板载晶振提供 */
            .bclk = AUDIO_PIN_BCK,
            .ws = AUDIO_PIN_WS,
            .dout = AUDIO_PIN_DOUT,
            .din = I2S_GPIO_UNUSED,
            /* CS43131 ASP 从机模式配 SCPOL_IN=1（SCLK 下降沿采样），
               ESP32 主机输出标准 Philips 时序，不反相即可匹配 */
            .invert_flags = { .bclk_inv = false, .mclk_inv = false, .ws_inv = false },
        },
    };
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    /* MCLK 倍数必须压到 128：默认 256 时 96 kHz 要 24.576 MHz 的 MCLK，
       而本机 I2S 源时钟（40 MHz XTAL）要求 mclk < sclk/1.99 ≈ 20 MHz，
       会报 "sample rate is too large" 并把通道配置弄坏（96k 文件之后全部起播失败）。
       128 倍下 96 kHz 只需 12.288 MHz，留足余量；192 kHz 仍超限，由 music_player 跳过。 */
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_128;
    /* 时钟源改 APLL：默认源分频不出精确的 96 kHz（160/6.144 = 26.04），
     * 实测 96 kHz 曲目卡顿且有噪点；APLL 下 44.1k/48k/96k 都是整数分频。 */
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;

    err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S 标准模式初始化失败：%s", esp_err_to_name(err));
        i2s_del_channel(s_tx);
        s_tx = NULL;
        return err;
    }

    i2s_chan_info_t info = {0};
    if (i2s_channel_get_info(s_tx, &info) == ESP_OK) {
        ESP_LOGI(TAG, "I2S1 就绪：BCK=52 WS=51 DOUT=50，DMA %dx%d 帧（%u 字节）",
                 (int)chan_cfg.dma_desc_num, (int)chan_cfg.dma_frame_num, (unsigned)info.total_dma_buf_size);
    }

    /* 这里必须自己 enable：
       espaudiocore 的 I2S sink 只在「源采样率 != 当前通道采样率」时才做
       disable -> reconfig -> enable，48kHz 文件与通道默认 48kHz 相同时它会直接返回，
       通道就永远停在未启用状态，i2s_channel_write 一律返回 INVALID_STATE。
       提前启用没有副作用：auto_clear 打开后 DMA 自动补 0，输出的是静音。 */
    err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S 通道启用失败：%s", esp_err_to_name(err));
        return err;
    }
    if (tx_out) {
        *tx_out = s_tx;
    }
    return ESP_OK;
}

esp_err_t audio_out_dac_init(void)
{
    esp_err_t err = cs43131_init();
    if (err != ESP_OK) {
        /* 没有 DAC 也要让 I2S 继续跑：便于用示波器/逻辑分析仪看数据 */
        ESP_LOGW(TAG, "CS43131 初始化失败（%s），I2S 仍然输出但没有声音", esp_err_to_name(err));
        s_dac_ready = false;
        return err;
    }
    s_dac_ready = true;

    /* 先给一个保守的默认音量（0x20 ≈ -16dB），避免第一次试机就是满响——
       真正的音量随后由 volume_control_init() 按用户档位统一写，
       这里只是"DAC 就绪到音量模块接管"之间的安全值。 */
    esp_err_t vol_ret = cs43131_set_volume(AUDIO_DAC_DEFAULT_VOL);
    if (vol_ret != ESP_OK) {
        ESP_LOGW(TAG, "设置默认音量失败：%s", esp_err_to_name(vol_ret));
    }
    ESP_LOGI(TAG, "CS43131 就绪（I2C1 SDA=55 SCL=54，RESET=53，兜底音量 0x%02X）",
             AUDIO_DAC_DEFAULT_VOL);
    return ESP_OK;
}

/** DAC 能直接跟随的采样率（CS43131 的 ASP_SPRATE 表就是这么几档） */
static bool dac_rate_supported(uint32_t rate)
{
    switch (rate) {
    case 32000:
    case 44100:
    case 48000:
    case 88200:
    case 96000:
    case 176400:
    case 192000:
        return true;
    default:
        return false;
    }
}

esp_err_t audio_out_set_sample_rate(uint32_t rate)
{
    if (!s_dac_ready) {
        return ESP_ERR_NOT_FOUND;
    }

    /* 原采样率输出：I2S 的时钟由 espaudiocore 的 sink 按文件真实采样率重配，
       这里只把同一个数告诉 DAC，全程不做重采样（没有 SRC 环节）。
       DAC 内部 MCLK 固定 24.576MHz，48k 家族整数分频、44.1k 家族走内部 PLL。 */
    if (dac_rate_supported(rate)) {
        ESP_LOGI(TAG, "按原始采样率输出：%u Hz（不重采样）", (unsigned)rate);
        return cs43131_set_sample_rate(rate);
    }

    /* 8k/11.025k/16k/22.05k/24k 这类 DAC 追不上：I2S 仍是原速，只能就近告知 DAC，
       音高会不对 —— 打日志说明，别让用户以为是文件坏了。 */
    uint32_t nearest = (rate < 32000) ? 32000 : 48000;
    ESP_LOGW(TAG, "DAC 不支持 %u Hz（只支持 32k/44.1k/48k/88.2k/96k/176.4k/192k），"
                  "I2S 仍按原速输出，DAC 就近按 %u Hz 标定，音高会偏",
             (unsigned)rate, (unsigned)nearest);
    return cs43131_set_sample_rate(nearest);
}

esp_err_t audio_out_set_volume(uint8_t vol)
{
    if (!s_dac_ready) {
        return ESP_ERR_NOT_FOUND;
    }
    return cs43131_set_volume(vol);
}


esp_err_t audio_out_get_volume(uint8_t *vol)
{
    if (!s_dac_ready || vol == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    return cs43131_get_volume(vol);
}

esp_err_t audio_out_set_mute(bool mute)
{
    if (!s_dac_ready) {
        return ESP_ERR_NOT_FOUND;
    }
    return cs43131_set_mute(mute);
}

i2s_chan_handle_t audio_out_get_i2s(void)
{
    return s_tx;
}

bool audio_out_dac_ready(void)
{
    return s_dac_ready;
}
