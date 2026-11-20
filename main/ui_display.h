/*
 * ui_display.h - 1.54" ST7789 240x240 SPI status display.
 *
 * Driver: ESP-IDF esp_lcd (SPI2 + DMA). Rendering: dirty regions through one
 * shared 240x16 strip buffer (7.7 KB, static). A low-priority task polls the
 * radio state every APP_TFT_REFRESH_MS and redraws only the regions whose
 * content changed. Audio tasks never touch the display.
 */
#pragma once

#include "esp_err.h"

esp_err_t ui_display_init(void);
