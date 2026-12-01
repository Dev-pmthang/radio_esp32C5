/*
 * ui_epaper.h - Waveshare 1.54" e-Paper V2 (200x200, SSD1681 class) status UI.
 *
 * Static dashboard (station, title, state, volume, IP, knob mode) rendered
 * into a 5000-byte 1-bpp frame buffer. Partial refreshes (~0.3 s) are rate
 * limited and coalesced; a full refresh clears ghosting every N partials or
 * every few minutes. The panel never drives the audio path: a low priority
 * task polls app_status just like the TFT UI.
 */
#pragma once

#include "esp_err.h"

esp_err_t ui_epaper_init(void);
