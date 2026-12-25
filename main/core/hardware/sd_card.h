/**
 * @file sd_card.h
 * @brief SD 卡驱动（SDMMC 4-bit + FATFS 挂载）
 *
 * 硬件（hw_pod_nano_s31_v1_开发者硬件说明.md §8）：
 *   D0=20 D1=21 D2=22 D3=23 CLK=24 CMD=25，4-bit，非 UHS。
 *   S31 的 SDMMC 槽位 0 的 IOMUX 正好就是这 6 个脚（见 IDF
 *   sdmmc_default_configs.h 的 SDMMC_SLOT_CONFIG_DEFAULT），下面仍显式写出，
 *   避免以后改板时忘记同步。
 *
 * 速率：目标时钟由 menuconfig 的 SD_CARD_MAX_FREQ_KHZ 决定（默认 40MHz）。
 *   满载一条 4-bit 总线在 40MHz 下理论 ~20MB/s，是这块板的天花板：
 *   - 硬件文档明确"不使用 UHS 模式"，而超过 40MHz 只能靠 UHS-I（1.8V 信号，
 *     需要外部电平/电源切换），本板没有做，所以 Kconfig 上限就是 40000。
 *   - 40MHz 已是"高速模式(High Speed)"的上限，再往上对 PCB 走线的等长/阻抗
 *     要求陡增；若换板后走线更短更直，可把 Kconfig 打到 52000 试，挂载失败会
 *     自动回退到 40MHz / 20MHz。
 *
 * 所有函数都不是线程安全的（FATFS 本身线程安全，但本模块的挂载状态不是），
 * 约定在 app_main 里单线程使用。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 挂载点（POSIX 路径，直接用 fopen/opendir 访问） */
#define SD_CARD_MOUNT_POINT "/sdcard"

/**
 * @brief 初始化 SDMMC 主机并按 FATFS 挂载到 @ref SD_CARD_MOUNT_POINT
 *
 * 内部带频率回退：按 SD_CARD_MAX_FREQ_KHZ → 40000 → 20000 依次尝试，
 * 卡不支持高速模式时不会卡死在初始化阶段。
 *
 * @return ESP_OK 挂载成功；其它值为失败原因（未插卡/非 FAT/时序错误…）
 * @note 失败不是致命错误：调用方应继续启动，界面显示"无 SD 卡"即可。
 */
esp_err_t sd_card_init(void);
esp_err_t sd_card_raw_init(sdmmc_card_t *card);

/** @brief 是否已挂载 FATFS */
bool sd_card_is_mounted(void);

/** @brief 挂载成功后的卡句柄（未挂载返回 NULL） */
sdmmc_card_t *sd_card_get_handle(void);

/**
 * @brief 由 CID 派生的 64 位卡标识（FNV-1a 散列厂商/型号/序列号/日期）
 *
 * 用于"换了另一张卡"的判断，比只取 serial 可靠（部分卡 serial 为 0）。
 * @return 0 表示未挂载
 */
uint64_t sd_card_get_id(void);

/** @brief 卡容量（字节，来自 CSD）；0 表示未挂载 */
uint64_t sd_card_get_total_bytes(void);

/** @brief 文件系统剩余空间（字节，来自 FATFS）；0 表示未挂载或查询失败 */
uint64_t sd_card_get_free_bytes(void);

/** @brief 实际生效的卡时钟（kHz，驱动除以分频后的真实值）；0 表示未挂载 */
uint32_t sd_card_get_real_freq_khz(void);

/**
 * @brief 读吞吐量自测（读卡尾部的原始扇区，不碰 FAT 结构，只读不写）
 *
 * @return 实测吞吐 KB/s；0 表示未挂载或读失败
 */
uint32_t sd_card_benchmark_read_kb_s(void);

/**
 * @brief 卸载 FATFS 并释放 SDMMC 主机
 *
 * 卸载前会先发 CMD7(RCA=0) 让卡回到 Standby 态，降低待机电流。
 */
esp_err_t sd_card_deinit(void);

#ifdef __cplusplus
}
#endif
