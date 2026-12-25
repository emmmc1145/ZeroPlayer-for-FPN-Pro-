import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\core\music\cover_extract.h"
s = io.open(P, "r", encoding="utf-8", newline="").read()

add = """
/**
 * @brief \u9884\u6e32\u67d3\uff1a\u628a\u5185\u5d4c\u5c01\u9762\u89e3\u6210 460x460 RGB565 \u539f\u59cb\u50cf\u7d20\u5199\u5230 out_path\uff08423,200 \u5b57\u8282\uff09
 *
 * \u64ad\u653e\u9875\u8bfb\u8fd9\u4e2a\u6587\u4ef6\u5c31\u662f fread + memcpy\uff0c\u4e0d\u9700\u8981\u518d\u89e3\u7801/\u7f29\u653e\uff0c\u6362\u6b4c\u65f6\u5c01\u9762\u51fa\u56fe\u5feb\u5f97\u591a\u3002
 * @return ESP_OK / ESP_ERR_NOT_FOUND\uff08\u6ca1\u6709\u5185\u5d4c\u5c01\u9762\uff09/ ESP_ERR_NOT_SUPPORTED\uff08\u5bb9\u5668\u4e0d\u652f\u6301\uff09
 */
esp_err_t cover_render_raw(const char *audio_path, const char *out_path);

"""
if "cover_render_raw" not in s:
    marker = "#ifdef __cplusplus"
    i = s.index(marker)
    s = s[:i] + add.lstrip("\n") + s[i:]

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("ok")
