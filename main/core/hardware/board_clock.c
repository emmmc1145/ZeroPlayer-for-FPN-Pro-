#include "core/hardware/board_clock.h"

#include "esp_log.h"

#define CLOCK_ADDRESS 0x51
#define CLOCK_STOP 0x20
#define CLOCK_12H 0x02
#define CLOCK_OS 0x80
#define CLOCK_SECONDS 0x04

static i2c_master_dev_handle_t s_clock;

static int unpack(uint8_t value)
{
    if ((value & 15) > 9 || (value >> 4) > 9) return -1;
    return 10 * (value >> 4) + (value & 15);
}

static uint8_t pack(int value)
{
    return (value / 10) * 16 + value % 10;
}

int board_clock_month_days(int year, int month)
{
    static const uint8_t days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (month < 1 || month > 12) return 0;
    return days[month - 1] + (month == 2 && year % 4 == 0);
}

time_t board_clock_date(int year, int month, int day, int hour, int minute)
{
    if (year < 2000 || year > 2099 || day < 1 || day > board_clock_month_days(year, month) ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59) return -1;
    int years = year - 2000;
    int days = 365 * years + (years + 3) / 4 + day - 1;
    for (int index = 1; index < month; ++index) days += board_clock_month_days(year, index);
    return 946684800LL + days * 86400LL + hour * 3600 + minute * 60;
}

esp_err_t board_clock_read(time_t *wall)
{
    if (!s_clock) return ESP_ERR_NOT_FOUND;
    uint8_t reg = 0;
    uint8_t data[11];
    esp_err_t err = i2c_master_transmit_receive(s_clock, &reg, 1, data, sizeof(data), 30);
    if (err != ESP_OK) return err;
    if ((data[0] & CLOCK_STOP) || (data[CLOCK_SECONDS] & CLOCK_OS)) return ESP_ERR_INVALID_STATE;
    int second = unpack(data[4] & 0x7f);
    int minute = unpack(data[5] & 0x7f);
    int hour = unpack(data[6] & 0x3f);
    if (data[0] & CLOCK_12H) {
        hour = unpack(data[6] & 0x1f);
        if (hour < 1 || hour > 12) return ESP_ERR_INVALID_STATE;
        hour = hour % 12 + ((data[6] & 0x20) ? 12 : 0);
    }
    time_t date = board_clock_date(2000 + unpack(data[10]), unpack(data[9] & 0x1f),
                                   unpack(data[7] & 0x3f), hour, minute);
    if (date < 0 || second < 0 || second > 59) return ESP_ERR_INVALID_STATE;
    *wall = date + second;
    return ESP_OK;
}

esp_err_t board_clock_write(time_t wall)
{
    if (!s_clock) return ESP_ERR_NOT_FOUND;
    struct tm date;
    if (!gmtime_r(&wall, &date) || date.tm_year < 100 || date.tm_year > 199) return ESP_ERR_INVALID_ARG;
    uint8_t ctrl[] = {0, 0};
    esp_err_t err = i2c_master_transmit_receive(s_clock, ctrl, 1, &ctrl[1], 1, 30);
    if (err != ESP_OK) return err;
    if (ctrl[1] & (CLOCK_STOP | CLOCK_12H)) {
        ctrl[1] &= ~(CLOCK_STOP | CLOCK_12H);
        err = i2c_master_transmit(s_clock, ctrl, sizeof(ctrl), 30);
        if (err != ESP_OK) return err;
    }
    uint8_t data[] = {CLOCK_SECONDS, pack(date.tm_sec), pack(date.tm_min), pack(date.tm_hour),
                      pack(date.tm_mday), date.tm_wday, pack(date.tm_mon + 1), pack(date.tm_year - 100)};
    err = i2c_master_transmit(s_clock, data, sizeof(data), 30);
    if (err != ESP_OK) return err;
    time_t check;
    err = board_clock_read(&check);
    if (err != ESP_OK) return err;
    return check == wall || check == wall + 1 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

void board_clock_init(i2c_master_bus_handle_t bus)
{
    if (!bus || s_clock) return;
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CLOCK_ADDRESS,
        .scl_speed_hz = 400000,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &config, &s_clock);
    time_t wall = 0;
    if (err == ESP_OK) err = board_clock_read(&wall);
    ESP_LOGI("clock", "PCF85063: %s, wall=%lld", esp_err_to_name(err), (long long)wall);
}
