import io

def patch(P, pairs):
    s = io.open(P, "r", encoding="utf-8", newline="").read()
    NL = "\r\n" if "\r\n" in s else "\n"
    for old, new in pairs:
        old = old.replace("\n", NL)
        new = new.replace("\n", NL)
        assert old in s, (P, old[:60])
        s = s.replace(old, new, 1)
    io.open(P, "w", encoding="utf-8", newline="").write(s)

# 1) espaudiocore：采样率重配时用 APLL
patch(r"C:\Users\sunyu\Documents\ESP32-s31\components\espaudiocore\src\audio_sink_i2s.cpp", [
    ("        i2s_std_clk_config_t clk = {};\n"
     "        clk.sample_rate_hz = hz;\n"
     "        clk.clk_src        = I2S_CLK_SRC_DEFAULT;",
     "        i2s_std_clk_config_t clk = {};\n"
     "        clk.sample_rate_hz = hz;\n"
     "        /* 音频时钟一律走 APLL：默认时钟源（PLL_160M）分频出 96 kHz 所需的 6.144 MHz\n"
     "         * BCLK 除不尽（160 / 6.144 = 26.04），实际采样率会偏、抖动大，听感是卡顿加噪点。\n"
     "         * APLL 能给 44.1k / 48k / 96k 家族精确时钟。 */\n"
     "        clk.clk_src        = I2S_CLK_SRC_APLL;"),
])

# 2) audio_out：初始化同样用 APLL，并把每块帧数提到 384
patch(r"C:\Users\sunyu\Documents\ESP32-s31\main\core\hardware\audio\audio_out.c", [
    ("    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_128;",
     "    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_128;\n"
     "    /* 时钟源改 APLL：默认源分频不出精确的 96 kHz（160/6.144 = 26.04），\n"
     "     * 实测 96 kHz 曲目卡顿且有噪点；APLL 下 44.1k/48k/96k 都是整数分频。 */\n"
     "    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;"),
    ("#define AUDIO_DMA_FRAME_NUM 256", "#define AUDIO_DMA_FRAME_NUM 384"),
])
print("ok")
