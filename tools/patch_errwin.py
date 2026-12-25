import io

P = r"C:\Users\sunyu\Documents\ESP32-s31\main\core\music\music_player.c"
s = io.open(P, "r", encoding="utf-8", newline="").read()
NL = "\r\n" if "\r\n" in s else "\n"

def rep(old, new, cnt=1):
    global s
    assert old in s, old[:60]
    s = s.replace(old, new, cnt)

# 1) include timer
rep('#include "esp_log.h"', '#include "esp_log.h"' + NL + '#include "esp_timer.h"')

# 2) 静态量
rep("static bool s_player_stopping;   /* 正在主动 stop()：这期间解码器的 ERROR 是正常中断，不是文件坏 */",
    "static bool s_player_stopping;   /* 正在主动 stop()：这期间解码器的 ERROR 是正常中断，不是文件坏 */" + NL
    + "static int64_t s_ignore_err_until_us;  /* stop() 之后的一小段时间内，迟到的 ERROR 也当噪声（见 on_player_event） */")

# 3) ERROR 判定加"迟到窗口"
old_err = NL.join([
"        if (s_player_stopping) {",
"            ESP_LOGD(TAG, \"忽略停止过程中的解码器中断：%s\", msg ? msg : \"(无描述)\");",
"            break;",
"        }",
])
new_err = NL.join([
"        /* 除了 stop() 期间的 ERROR，还有一种迟到的：stop() 已经返回、",
"           解码任务在退出尾段才把 ERROR 抛出来。连按切歌时这类错误一串一串来，",
"           被当成文件坏 → 弹\"解码失败\"并 5 秒轮转，正是用户看到的症状。",
"           所以 stop() 之后再留 800ms 的静默窗，窗内的 ERROR 只记 DEBUG。 */",
"        if (s_player_stopping || esp_timer_get_time() < s_ignore_err_until_us) {",
"            ESP_LOGD(TAG, \"忽略停止过程中的解码器中断：%s\", msg ? msg : \"(无描述)\");",
"            break;",
"        }",
])
rep(old_err, new_err)

# 4) 两处 stop() 之后开窗
old_stop = NL.join([
"        s_player_stopping = true;",
"        espaudiocore_stop();",
"        s_player_stopping = false;",
])
new_stop = NL.join([
"        s_player_stopping = true;",
"        espaudiocore_stop();",
"        s_ignore_err_until_us = esp_timer_get_time() + 800 * 1000;  /* 迟到 ERROR 的静默窗 */",
"        s_player_stopping = false;",
])
assert s.count(old_stop) == 2
s = s.replace(old_stop, new_stop, 2)

# 5) 命令合并：连点时只执行最后一条
old_recv = NL.join([
"        if (xQueueReceive(s_cmd_q, &msg, portMAX_DELAY) != pdTRUE) {",
"            continue;",
"        }",
])
new_recv = NL.join([
"        if (xQueueReceive(s_cmd_q, &msg, portMAX_DELAY) != pdTRUE) {",
"            continue;",
"        }",
"        /* 连点时把攒下的命令合并成最后一条：它们最终都落到\"再切一首\"，",
"           逐条执行只会反复 stop()/begin()，把解码器拖进中断风暴。 */",
"        music_cmd_msg_t newer;",
"        int merged = 0;",
"        while (merged < MUSIC_CMD_QUEUE_LEN && xQueueReceive(s_cmd_q, &newer, 0) == pdTRUE) {",
"            msg = newer;",
"            merged++;",
"        }",
"        if (merged > 0) {",
"            ESP_LOGI(TAG, \"合并了 %d 条积压命令，只执行最后一条\", merged);",
"        }",
])
rep(old_recv, new_recv)

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("patched")
