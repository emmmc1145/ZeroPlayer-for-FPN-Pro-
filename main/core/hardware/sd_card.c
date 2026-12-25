/**
 * @file sd_card.c
 * @brief SD 卡驱动实现（SDMMC 4-bit + FATFS）
 */
#include "core/hardware/sd_card.h"

#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "sdkconfig.h"
#include "sd_protocol_defs.h"
#include "sd_protocol_types.h"

static const char *TAG = "sd_card";

/* ---------------- 引脚（硬件说明 §8，与 S31 槽位 0 的 IOMUX 一致） ---------------- */
#define SD_MMC_D0_PIN  GPIO_NUM_20
#define SD_MMC_D1_PIN  GPIO_NUM_21
#define SD_MMC_D2_PIN  GPIO_NUM_22
#define SD_MMC_D3_PIN  GPIO_NUM_23
#define SD_MMC_CLK_PIN GPIO_NUM_24
#define SD_MMC_CMD_PIN GPIO_NUM_25

/* 目标时钟：menuconfig 配置，缺省 40MHz（高速模式上限） */
#ifndef CONFIG_SD_CARD_MAX_FREQ_KHZ
#define CONFIG_SD_CARD_MAX_FREQ_KHZ 40000
#endif

#define SD_BENCH_BLOCK_BYTES 32768 /* 单次多块读 32KB（卡单次最多 64 个 512B 扇区） */
#define SD_BENCH_TOTAL_BYTES (512 * 1024)
#define SD_BENCH_ROUNDS      (SD_BENCH_TOTAL_BYTES / SD_BENCH_BLOCK_BYTES)

static bool s_mounted = false;
static sdmmc_card_t *s_card = NULL;
static uint32_t s_real_freq_khz = 0;

/* 列出目录内容（最多 20 项），确认挂载后可读 */
static void sd_card_list_dir(const char *path)
{
    DIR *dir = opendir(path);
    if (dir == NULL) {
        ESP_LOGW(TAG, "opendir %s 失败", path);
        return;
    }
    struct dirent *entry;
    int count = 0;
    while ((entry = readdir(dir)) != NULL && count < 20) {
        ESP_LOGI(TAG, "  %s", entry->d_name);
        count++;
    }
    closedir(dir);
    /* 根目录超过 20 项时提示一下，避免误以为只列了这么点 */
    if (count >= 20) {
        ESP_LOGI(TAG, "  …（只列了前 20 项）");
    }
}

/* 挂载失败后清掉主机状态，否则下一次 host.init() 会报已初始化 */
static void sd_card_release_host(int slot)
{
    sdmmc_host_deinit_slot(slot);
    sdmmc_host_deinit();
}

/**
 * 按给定频率尝试挂载一次。
 *
 * esp_vfs_fat_sdmmc_mount 内部会完成 host.init → slot 配置 → 400kHz 识别卡
 * → 切到 max_freq_khz → 挂 FATFS，是全流程入口。
 */
// Exclusive block access in USB mode. Never register a local filesystem.
esp_err_t sd_card_raw_init(sdmmc_card_t *card)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = CONFIG_SD_CARD_MAX_FREQ_KHZ;
    host.flags |= SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF;
    host.unaligned_multi_block_rw_max_chunk_size = 32;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = SD_MMC_CLK_PIN;
    slot.cmd = SD_MMC_CMD_PIN;
    slot.d0 = SD_MMC_D0_PIN;
    slot.d1 = SD_MMC_D1_PIN;
    slot.d2 = SD_MMC_D2_PIN;
    slot.d3 = SD_MMC_D3_PIN;
    esp_err_t err = host.init();
    if (err == ESP_OK) err = sdmmc_host_init_slot(host.slot, &slot);
    if (err == ESP_OK) err = sdmmc_card_init(&host, card);
    return err;
}

static esp_err_t sd_card_try_mount(uint32_t freq_khz, sdmmc_card_t **out_card)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = freq_khz;
    host.unaligned_multi_block_rw_max_chunk_size = 16;
    size_t dma_bytes = host.unaligned_multi_block_rw_max_chunk_size * 512;
    host.dma_aligned_buffer = heap_caps_aligned_alloc(64, dma_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!host.dma_aligned_buffer) {
        host.flags |= SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF;
        host.unaligned_multi_block_rw_max_chunk_size = 1;
    }

    /* 4-bit 引脚（DAT0-3/CMD 板上已有外部上拉，保持关掉内部弱上拉以匹配走线） */
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 4;
    slot_config.clk = SD_MMC_CLK_PIN;
    slot_config.cmd = SD_MMC_CMD_PIN;
    slot_config.d0 = SD_MMC_D0_PIN;
    slot_config.d1 = SD_MMC_D1_PIN;
    slot_config.d2 = SD_MMC_D2_PIN;
    slot_config.d3 = SD_MMC_D3_PIN;

    /* 不自动格式化：误格式化会毁掉用户整卡数据 */
    esp_vfs_fat_mount_config_t mount_config = VFS_FAT_MOUNT_DEFAULT_CONFIG();
    mount_config.format_if_mount_failed = false;
    mount_config.max_files = 8;
    mount_config.allocation_unit_size = 0; /* 0 = 按扇区大小自动选簇 */

    sdmmc_card_t *card = NULL;
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_CARD_MOUNT_POINT, &host, &slot_config,
                                            &mount_config, &card);
    if (ret != ESP_OK) {
        heap_caps_free(host.dma_aligned_buffer);
        sd_card_release_host(host.slot);
        return ret;
    }
    ESP_LOGI(TAG, "SDMMC reserved DMA buffer: %u bytes",
             (unsigned)heap_caps_get_allocated_size(card->host.dma_aligned_buffer));

    /* 记录驱动真正给出的时钟（分频取整后可能与请求值不同） */
    int real_khz = 0;
    if (sdmmc_host_get_real_freq(host.slot, &real_khz) == ESP_OK) {
        s_real_freq_khz = (uint32_t)real_khz;
    } else {
        s_real_freq_khz = freq_khz;
    }

    *out_card = card;
    return ESP_OK;
}

esp_err_t sd_card_init(void)
{
    if (s_mounted) {
        return ESP_OK; /* 幂等：重复调用直接返回 */
    }

    /* 频率回退链：配置值 → 40MHz → 20MHz。去重且必须递减，
       否则同一频率会被反复尝试，白白多花几百毫秒。 */
    const uint32_t candidates[] = {CONFIG_SD_CARD_MAX_FREQ_KHZ, 40000, 20000};
    uint32_t last_tried = 0;

    sdmmc_card_t *card = NULL;
    esp_err_t ret = ESP_FAIL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        uint32_t freq = candidates[i];
        if (freq == 0 || freq == last_tried) {
            continue;
        }
        last_tried = freq;

        ESP_LOGI(TAG, "尝试挂载 SD 卡（4-bit，目标时钟 %" PRIu32 " kHz）", freq);
        ret = sd_card_try_mount(freq, &card);
        if (ret == ESP_OK) {
            break;
        }

        if (ret == ESP_FAIL) {
            /* ESP_FAIL 是"物理层通了但文件系统不认识"，换频率没有意义，
               直接停在这里（卡没插/卡是 exFAT 未支持的分区也会落到这里） */
            ESP_LOGE(TAG, "挂载失败：卡不存在或不是 FAT 文件系统（换时钟也无法解决）");
            break;
        }
        ESP_LOGW(TAG, "%" PRIu32 " kHz 挂载失败（%s），降频重试",
                 freq, esp_err_to_name(ret));
    }

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD 卡不可用：%s", esp_err_to_name(ret));
        return ret;
    }

    s_card = card;
    s_mounted = true;

    ESP_LOGI(TAG, "SD 卡已挂载到 %s，实际时钟 %" PRIu32 " kHz", SD_CARD_MOUNT_POINT,
             s_real_freq_khz);
    /* 卡信息走 stdout 打印（沿用 IDF 示例格式：名称/容量/速度等级） */
    sdmmc_card_print_info(stdout, card);

    sd_card_list_dir(SD_CARD_MOUNT_POINT);
    return ESP_OK;
}

bool sd_card_is_mounted(void)
{
    return s_mounted;
}

sdmmc_card_t *sd_card_get_handle(void)
{
    return s_card;
}

uint32_t sd_card_get_real_freq_khz(void)
{
    return s_mounted ? s_real_freq_khz : 0;
}

uint64_t sd_card_get_total_bytes(void)
{
    if (!s_mounted || s_card == NULL) {
        return 0;
    }
    /* csd.capacity 的单位是 512 字节扇区 */
    return (uint64_t)s_card->csd.capacity * 512ULL;
}

uint64_t sd_card_get_free_bytes(void)
{
    if (!s_mounted) {
        return 0;
    }
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    if (esp_vfs_fat_info(SD_CARD_MOUNT_POINT, &total, &free_bytes) != ESP_OK) {
        return 0;
    }
    return free_bytes;
}

uint64_t sd_card_get_id(void)
{
    if (!s_mounted || s_card == NULL) {
        return 0;
    }

    /* CID 各字段一起做 FNV-1a 64 位散列：厂商/型号/序列号/生产日期都参与，
       避免只取 serial（部分卡 serial 为 0）导致不同卡撞 ID。 */
    uint64_t h = 1469598103934665603ULL; /* FNV-1a offset basis */
    const uint8_t *p;
    size_t n;

    p = (const uint8_t *)&s_card->cid.mfg_id;
    n = sizeof(s_card->cid.mfg_id);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.oem_id;
    n = sizeof(s_card->cid.oem_id);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    /* name 是定长 8 字节，可能没有 NUL，不能按字符串处理 */
    for (size_t i = 0; i < sizeof(s_card->cid.name); i++) {
        h ^= (uint8_t)s_card->cid.name[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.revision;
    n = sizeof(s_card->cid.revision);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.serial;
    n = sizeof(s_card->cid.serial);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    p = (const uint8_t *)&s_card->cid.date;
    n = sizeof(s_card->cid.date);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

uint32_t sd_card_benchmark_read_kb_s(void)
{
    if (!s_mounted || s_card == NULL) {
        return 0;
    }

    /* 读卡尾部的一段原始扇区：这里不会碰到 FAT 表/目录，只读不写，
       即使卡里有重要数据也无风险（读操作不会改动任何内容）。 */
    const size_t sectors_per_block = SD_BENCH_BLOCK_BYTES / 512;
    const size_t total_sectors = (size_t)s_card->csd.capacity;
    if (total_sectors < (SD_BENCH_TOTAL_BYTES / 512) + 64) {
        ESP_LOGW(TAG, "卡容量太小，跳过吞吐量自测");
        return 0;
    }
    const size_t start_sector = total_sectors - 64 - SD_BENCH_ROUNDS * sectors_per_block;

    /* SDMMC 走 DMA：缓冲必须是内部 RAM 且 DMA 可访问，并做 64 字节对齐 */
    void *buf = heap_caps_aligned_alloc(64, SD_BENCH_BLOCK_BYTES,
                                        MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (buf == NULL) {
        ESP_LOGW(TAG, "吞吐量自测缓冲分配失败（%d 字节）", SD_BENCH_BLOCK_BYTES);
        return 0;
    }

    int64_t t_start = esp_timer_get_time();
    esp_err_t ret = ESP_OK;
    for (int i = 0; i < SD_BENCH_ROUNDS; i++) {
        ret = sdmmc_read_sectors(s_card, buf, start_sector + i * sectors_per_block,
                                 sectors_per_block);
        if (ret != ESP_OK) {
            break;
        }
    }
    int64_t elapsed_us = esp_timer_get_time() - t_start;
    heap_caps_free(buf);

    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "吞吐量自测读失败：%s", esp_err_to_name(ret));
        return 0;
    }
    if (elapsed_us <= 0) {
        return 0;
    }

    /* KiB/s = 字节 ÷ 微秒 × 1e6 ÷ 1024（注意是 1e6 不是 1e3，否则差 1000 倍） */
    uint32_t kb_s = (uint32_t)(((uint64_t)SD_BENCH_TOTAL_BYTES * 1000000ULL) / (uint64_t)elapsed_us / 1024ULL);
    ESP_LOGI(TAG, "读吞吐量 %" PRIu32 " KB/s（%d KB / %lld ms，%d-bit @ %" PRIu32 " kHz）",
             kb_s, SD_BENCH_TOTAL_BYTES / 1024, (long long)(elapsed_us / 1000), 4,
             s_real_freq_khz);
    return kb_s;
}

esp_err_t sd_card_deinit(void)
{
    if (!s_mounted || s_card == NULL) {
        return ESP_OK;
    }

    /* 先取消选中（CMD7，RCA=0）→ 卡进入 Standby 态。
       Transfer 态的卡待命电流比 Standby 高约 10~15mA，深睡前必须做。 */
    sdmmc_command_t cmd = {
        .opcode = MMC_SELECT_CARD,
        .arg = 0,
        .flags = SCF_RSP_R1,
        .timeout_ms = 1000,
    };
    esp_err_t ret = s_card->host.do_transaction(s_card->host.slot, &cmd);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "卡已取消选中（CMD7 → Standby）");
    } else {
        ESP_LOGW(TAG, "CMD7 取消失败：%s", esp_err_to_name(ret));
    }

    void *dma_buffer = (s_card->host.flags & SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF) ? NULL : s_card->host.dma_aligned_buffer;
    ret = esp_vfs_fat_sdcard_unmount(SD_CARD_MOUNT_POINT, s_card);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "卸载 FATFS 失败：%s", esp_err_to_name(ret));
        return ret;
    }
    heap_caps_free(dma_buffer);
    sdmmc_host_deinit();

    s_mounted = false;
    s_card = NULL;
    s_real_freq_khz = 0;
    ESP_LOGI(TAG, "SD 卡已卸载，SDMMC 主机已释放");
    return ESP_OK;
}
