#pragma once

#include <time.h>
#include "driver/i2c_master.h"

void board_clock_init(i2c_master_bus_handle_t bus);
esp_err_t board_clock_read(time_t *wall);
esp_err_t board_clock_write(time_t wall);
time_t board_clock_date(int year, int month, int day, int hour, int minute);
int board_clock_month_days(int year, int month);
