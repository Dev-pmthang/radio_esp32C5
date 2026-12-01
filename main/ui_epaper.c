/*
 * ui_epaper.c - SSD1681 driver (Waveshare 1.54" V2 command set) + static UI.
 *
 * Wiring (APP_EPD_* in app_config.h): DIN=MOSI, CLK=SCK, CS, DC, RST, BUSY.
 * SPI mode 0, 4 MHz. BUSY is HIGH while the controller works; every command
 * that starts a refresh waits for it with a timeout so a missing BUSY wire
 * cannot hang the task.
 *
 * Frame buffer: 200 x 200 / 8 = 5000 bytes, row major, MSB = leftmost pixel,
 * 1 = white, 0 = black (controller convention).
 */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "app_config.h"
#include "app_status.h"
#include "station_list.h"
#include "wifi_manager.h"
#include "ui_epaper.h"

static const char *TAG = "epd";

#define EPD_W           200
#define EPD_H           200
#define EPD_ROW_BYTES   (EPD_W / 8)
#define EPD_FB_SIZE     (EPD_ROW_BYTES * EPD_H)

/* SSD1681 commands */
#define CMD_DRIVER_OUTPUT       0x01
#define CMD_DEEP_SLEEP          0x10
#define CMD_DATA_ENTRY          0x11
#define CMD_SW_RESET            0x12
#define CMD_TEMP_SENSOR         0x18
#define CMD_MASTER_ACTIVATE     0x20
#define CMD_DISPLAY_UPDATE_CTRL 0x22
#define CMD_WRITE_RAM_BW        0x24
#define CMD_WRITE_RAM_RED       0x26
#define CMD_BORDER_WAVEFORM     0x3C
#define CMD_RAM_X_RANGE         0x44
#define CMD_RAM_Y_RANGE         0x45
#define CMD_RAM_X_COUNTER       0x4E
#define CMD_RAM_Y_COUNTER       0x4F

#define UPDATE_FULL             0xF7
#define UPDATE_PARTIAL          0xFF

/* ---- 5x7 font, ASCII 0x20..0x7E --------------------------------------- */
static const uint8_t kFont5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00},
    {0x14,0x7F,0x14,0x7F,0x14}, {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00}, {0x00,0x1C,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1C,0x00}, {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00},
    {0x20,0x10,0x08,0x04,0x02}, {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31}, {0x18,0x14,0x12,0x7F,0x10},
    {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00},
    {0x00,0x56,0x36,0x00,0x00}, {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06}, {0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00}, {0x04,0x02,0x01,0x02,0x04},
    {0x40,0x40,0x40,0x40,0x40}, {0x00,0x01,0x02,0x04,0x00}, {0x20,0x54,0x54,0x54,0x78},
    {0x7F,0x48,0x44,0x44,0x38}, {0x38,0x44,0x44,0x44,0x20}, {0x38,0x44,0x44,0x48,0x7F},
    {0x38,0x54,0x54,0x54,0x18}, {0x08,0x7E,0x09,0x01,0x02}, {0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78}, {0x00,0x44,0x7D,0x40,0x00}, {0x20,0x40,0x44,0x3D,0x00},
    {0x7F,0x10,0x28,0x44,0x00}, {0x00,0x41,0x7F,0x40,0x00}, {0x7C,0x04,0x18,0x04,0x78},
    {0x7C,0x08,0x04,0x04,0x78}, {0x38,0x44,0x44,0x44,0x38}, {0x7C,0x14,0x14,0x14,0x08},
    {0x08,0x14,0x14,0x18,0x7C}, {0x7C,0x08,0x04,0x04,0x08}, {0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20}, {0x3C,0x40,0x40,0x20,0x7C}, {0x1C,0x20,0x40,0x20,0x1C},
    {0x3C,0x40,0x30,0x40,0x3C}, {0x44,0x28,0x10,0x28,0x44}, {0x0C,0x50,0x50,0x50,0x3C},
    {0x44,0x64,0x54,0x4C,0x44}, {0x00,0x08,0x36,0x41,0x00}, {0x00,0x00,0x7F,0x00,0x00},
    {0x00,0x41,0x36,0x08,0x00}, {0x08,0x04,0x08,0x10,0x08}
};

/* ---- state -------------------------------------------------------------- */
static DMA_ATTR uint8_t s_fb[EPD_FB_SIZE];
static spi_device_handle_t s_spi = NULL;
static TaskHandle_t s_task = NULL;
static int s_partials_since_full = 0;
static int64_t s_last_full_us = 0;

typedef struct {
    char     ip[16];
    bool     wifi_connected;
    bool     ap_active;
    uint8_t  knob_mode;
    bool     mono;
    char     station[64];
    char     title[128];
    playback_state_t playback;
    uint8_t  volume;
    int      station_index;
} epd_model_t;

/* ---- low level ----------------------------------------------------------- */
static esp_err_t epd_cmd(uint8_t cmd)
{
    gpio_set_level(APP_EPD_DC_GPIO, 0);
    spi_transaction_t t = { .length = 8, .tx_buffer = &cmd };
    return spi_device_polling_transmit(s_spi, &t);
}

static esp_err_t epd_data(const uint8_t *data, size_t len)
{
    gpio_set_level(APP_EPD_DC_GPIO, 1);
    spi_transaction_t t = { .length = len * 8, .tx_buffer = data };
    return len <= 64 ? spi_device_polling_transmit(s_spi, &t) : spi_device_transmit(s_spi, &t);
}

static esp_err_t epd_cmd_data(uint8_t cmd, const uint8_t *data, size_t len)
{
    esp_err_t err = epd_cmd(cmd);
    if (err == ESP_OK && len > 0) {
        err = epd_data(data, len);
    }
    return err;
}

/* BUSY is HIGH while the controller is working. */
static bool epd_wait_busy(uint32_t timeout_ms)
{
    int64_t t0 = esp_timer_get_time();
    while (gpio_get_level(APP_EPD_BUSY_GPIO) == 1) {
        if ((esp_timer_get_time() - t0) / 1000 > timeout_ms) {
            ESP_LOGW(TAG, "BUSY timeout after %lu ms", (unsigned long)timeout_ms);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

static void epd_hw_reset(void)
{
    gpio_set_level(APP_EPD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(APP_EPD_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(APP_EPD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
}

static esp_err_t epd_set_window_full(void)
{
    /* Data entry X increment, Y increment -> row 0 is the top of the panel. */
    const uint8_t entry = 0x03;
    const uint8_t xr[2] = { 0x00, EPD_ROW_BYTES - 1 };
    const uint8_t yr[4] = { 0x00, 0x00, EPD_H - 1, 0x00 };
    const uint8_t xc = 0x00;
    const uint8_t yc[2] = { 0x00, 0x00 };
    esp_err_t err = epd_cmd_data(CMD_DATA_ENTRY, &entry, 1);
    if (err == ESP_OK) err = epd_cmd_data(CMD_RAM_X_RANGE, xr, 2);
    if (err == ESP_OK) err = epd_cmd_data(CMD_RAM_Y_RANGE, yr, 4);
    if (err == ESP_OK) err = epd_cmd_data(CMD_RAM_X_COUNTER, &xc, 1);
    if (err == ESP_OK) err = epd_cmd_data(CMD_RAM_Y_COUNTER, yc, 2);
    return err;
}

static esp_err_t epd_panel_init(void)
{
    epd_hw_reset();
    epd_wait_busy(2000);
    esp_err_t err = epd_cmd(CMD_SW_RESET);
    if (err != ESP_OK) return err;
    epd_wait_busy(2000);

    const uint8_t drv[3] = { EPD_H - 1, 0x00, 0x00 };      /* 199 gate lines */
    const uint8_t border = 0x05;
    const uint8_t temp = 0x80;                             /* internal temperature sensor */
    err = epd_cmd_data(CMD_DRIVER_OUTPUT, drv, 3);
    if (err == ESP_OK) err = epd_set_window_full();
    if (err == ESP_OK) err = epd_cmd_data(CMD_BORDER_WAVEFORM, &border, 1);
    if (err == ESP_OK) err = epd_cmd_data(CMD_TEMP_SENSOR, &temp, 1);
    if (err == ESP_OK) {
        const uint8_t load_lut = 0xB1;                     /* load temperature + waveform from OTP */
        err = epd_cmd_data(CMD_DISPLAY_UPDATE_CTRL, &load_lut, 1);
        if (err == ESP_OK) err = epd_cmd(CMD_MASTER_ACTIVATE);
        epd_wait_busy(2000);
    }
    return err;
}

/* Push the frame buffer and trigger a full (flashing, ~2 s) or partial refresh. */
static esp_err_t epd_show(bool full)
{
    esp_err_t err = epd_set_window_full();
    if (err == ESP_OK) err = epd_cmd_data(CMD_WRITE_RAM_BW, s_fb, EPD_FB_SIZE);
    if (err == ESP_OK && full) {
        err = epd_cmd_data(CMD_WRITE_RAM_RED, s_fb, EPD_FB_SIZE);   /* base image for later partials */
    }
    if (err != ESP_OK) return err;
    const uint8_t mode = full ? UPDATE_FULL : UPDATE_PARTIAL;
    err = epd_cmd_data(CMD_DISPLAY_UPDATE_CTRL, &mode, 1);
    if (err == ESP_OK) err = epd_cmd(CMD_MASTER_ACTIVATE);
    epd_wait_busy(full ? 6000 : 3000);
    if (!full && err == ESP_OK) {
        /* keep the "previous image" RAM in sync so the next diff is correct */
        err = epd_set_window_full();
        if (err == ESP_OK) err = epd_cmd_data(CMD_WRITE_RAM_RED, s_fb, EPD_FB_SIZE);
    }
    if (full) {
        s_partials_since_full = 0;
        s_last_full_us = esp_timer_get_time();
    } else {
        s_partials_since_full++;
    }
    return err;
}

/* ---- 1-bpp drawing --------------------------------------------------------- */
static inline void fb_pixel(int x, int y, bool black)
{
    if (x < 0 || x >= EPD_W || y < 0 || y >= EPD_H) return;
    uint8_t *b = &s_fb[y * EPD_ROW_BYTES + (x >> 3)];
    uint8_t mask = (uint8_t)(0x80 >> (x & 7));
    if (black) *b &= (uint8_t)~mask; else *b |= mask;
}

static void fb_fill_rect(int x, int y, int w, int h, bool black)
{
    for (int yy = y; yy < y + h; yy++) {
        for (int xx = x; xx < x + w; xx++) {
            fb_pixel(xx, yy, black);
        }
    }
}

static int text_width(const char *s, int scale)
{
    size_t n = strlen(s);
    return n == 0 ? 0 : (int)(n * 6 * scale - scale);
}

static void fb_text(int x, int y, const char *s, int scale)
{
    for (size_t i = 0; s[i] != '\0'; i++) {
        int cx = x + (int)i * 6 * scale;
        if (cx >= EPD_W) break;
        uint8_t ch = (uint8_t)s[i];
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        const uint8_t *glyph = kFont5x7[ch - 0x20];
        for (int gx = 0; gx < 5; gx++) {
            for (int gy = 0; gy < 7; gy++) {
                if (glyph[gx] & (1U << gy)) {
                    fb_fill_rect(cx + gx * scale, y + gy * scale, scale, scale, true);
                }
            }
        }
    }
}

static void fb_text_centered(int y, const char *s, int scale)
{
    int x = (EPD_W - text_width(s, scale)) / 2;
    fb_text(x < 0 ? 0 : x, y, s, scale);
}

/* Copy at most max_chars chars, preferring a word boundary. Returns consumed. */
static size_t take_line(const char *src, char *dst, size_t max_chars)
{
    size_t len = strlen(src);
    if (len <= max_chars) {
        strcpy(dst, src);
        return len;
    }
    size_t cut = max_chars;
    for (size_t i = max_chars; i > max_chars / 2; i--) {
        if (src[i] == ' ') { cut = i; break; }
    }
    memcpy(dst, src, cut);
    dst[cut] = '\0';
    while (src[cut] == ' ') cut++;
    return cut;
}

/* ---- page layout (200 x 200) -------------------------------------------- */
static void render(const epd_model_t *m)
{
    memset(s_fb, 0xFF, sizeof(s_fb));                      /* white */
    char line[40];

    /* header: IP left, knob mode right, rule below */
    if (m->wifi_connected) {
        fb_text(2, 2, m->ip, 1);
    } else if (m->ap_active) {
        fb_text(2, 2, "AP 192.168.4.1", 1);
    } else {
        fb_text(2, 2, "wifi...", 1);
    }
    snprintf(line, sizeof(line), "%s%s", m->mono ? "M " : "", m->knob_mode == 0 ? "KNOB:VOL" : "KNOB:STA");
    fb_text(EPD_W - 2 - text_width(line, 1), 2, line, 1);
    fb_fill_rect(0, 11, EPD_W, 1, true);

    /* station: up to two lines, scale 2 (16 chars per line) */
    const char *st = m->station[0] ? m->station : "---";
    size_t used = take_line(st, line, 16);
    fb_text_centered(16, line, 2);
    if (st[used] != '\0') {
        take_line(st + used, line, 16);
        fb_text_centered(34, line, 2);
    }

    /* title: up to four lines, scale 1 (33 chars per line) */
    const char *t = m->title[0] ? m->title : (m->playback == PB_PLAYING ? "(live stream)" : "");
    int y = 58;
    for (int i = 0; i < 4 && *t; i++) {
        used = take_line(t, line, 33);
        fb_text_centered(y, line, 1);
        y += 10;
        t += used;
    }

    /* state */
    const char *state;
    switch (m->playback) {
    case PB_PLAYING:    state = "PLAYING";    break;
    case PB_BUFFERING:  state = "BUFFERING";  break;
    case PB_CONNECTING: state = "CONNECTING"; break;
    case PB_ERROR:      state = "ERROR";      break;
    default:            state = "STOPPED";    break;
    }
    fb_fill_rect(0, 104, EPD_W, 1, true);
    fb_text(4, 112, state, 2);

    /* volume bar */
    snprintf(line, sizeof(line), "VOL %3u%%", (unsigned)m->volume);
    fb_text(4, 140, line, 2);
    fb_fill_rect(110, 142, 86, 12, true);                     /* frame */
    fb_fill_rect(112, 144, 82, 8, false);                     /* hollow */
    fb_fill_rect(112, 144, 82 * m->volume / 100, 8, true);    /* fill */

    /* footer */
    fb_fill_rect(0, 170, EPD_W, 1, true);
    snprintf(line, sizeof(line), "STATION %d/%u", m->station_index + 1, (unsigned)station_list_count());
    fb_text(4, 178, line, 1);
    fb_text(EPD_W - 2 - text_width("ESP32-C5 RADIO", 1), 178, "ESP32-C5 RADIO", 1);
    fb_text(4, 189, "hold knob 3s: reset wifi", 1);
}

static void model_capture(epd_model_t *m)
{
    app_status_t st;
    app_status_get(&st);
    memset(m, 0, sizeof(*m));
    wifi_manager_get_ip(m->ip, sizeof(m->ip));
    m->wifi_connected = wifi_manager_is_connected();
    m->ap_active = wifi_manager_is_ap_active();
    m->knob_mode = st.encoder_mode;
    m->mono = st.mono;
    memcpy(m->station, st.station_name, sizeof(m->station));
    memcpy(m->title, st.stream_title, sizeof(m->title));
    m->playback = st.playback;
    m->volume = st.volume;
    m->station_index = st.station_index;
}

static bool model_changed(const epd_model_t *a, const epd_model_t *b)
{
    return strcmp(a->ip, b->ip) || a->wifi_connected != b->wifi_connected || a->ap_active != b->ap_active ||
           a->knob_mode != b->knob_mode || a->mono != b->mono || strcmp(a->station, b->station) ||
           strcmp(a->title, b->title) || a->playback != b->playback || a->volume != b->volume ||
           a->station_index != b->station_index;
}

static void epd_task(void *arg)
{
    (void)arg;
    static epd_model_t cur, shown;
    model_capture(&cur);
    render(&cur);
    epd_show(true);
    shown = cur;
    ESP_LOGI(TAG, "first frame shown (full refresh)");

    int64_t last_update_us = esp_timer_get_time();
    bool dirty = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        model_capture(&cur);
        if (model_changed(&cur, &shown)) {
            dirty = true;
        }
        int64_t now = esp_timer_get_time();
        bool interval_ok = (now - last_update_us) >= (int64_t)APP_EPD_MIN_UPDATE_MS * 1000;
        if (!dirty || !interval_ok) {
            continue;
        }
        /* Transitional states change again within seconds: wait for them to settle
         * unless they persist, to save panel cycles. */
        if ((cur.playback == PB_CONNECTING || cur.playback == PB_BUFFERING) &&
            (now - last_update_us) < (int64_t)APP_EPD_MIN_UPDATE_MS * 3000) {
            continue;
        }
        bool full = s_partials_since_full >= APP_EPD_FULL_EVERY_N ||
                    (now - s_last_full_us) >= (int64_t)APP_EPD_FULL_INTERVAL_MS * 1000;
        render(&cur);
        esp_err_t err = epd_show(full);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "refresh failed: %s", esp_err_to_name(err));
        }
        shown = cur;
        dirty = false;
        last_update_us = esp_timer_get_time();
        ESP_LOGI(TAG, "%s refresh: %s / %s", full ? "full" : "partial", cur.station, cur.title);
    }
}

esp_err_t ui_epaper_init(void)
{
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << APP_EPD_DC_GPIO) | (1ULL << APP_EPD_RST_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&out);
    if (err != ESP_OK) return err;
    gpio_reset_pin(APP_EPD_BUSY_GPIO);
    gpio_config_t in = {
        .pin_bit_mask = (1ULL << APP_EPD_BUSY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,      /* reads LOW (idle) if the wire is missing */
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&in);
    if (err != ESP_OK) return err;

    spi_bus_config_t bus = {
        .mosi_io_num = APP_EPD_DIN_GPIO,
        .miso_io_num = -1,
        .sclk_io_num = APP_EPD_CLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = EPD_FB_SIZE + 16,
    };
    err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize: %s", esp_err_to_name(err));
        return err;
    }
    spi_device_interface_config_t dev = {
        .mode = 0,
        .clock_speed_hz = APP_EPD_SPI_HZ,
        .spics_io_num = APP_EPD_CS_GPIO,
        .queue_size = 2,
    };
    err = spi_bus_add_device(SPI2_HOST, &dev, &s_spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device: %s", esp_err_to_name(err));
        return err;
    }

    err = epd_panel_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "panel init: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(epd_task, "epd_ui", APP_TASK_STACK_TFT, NULL, APP_TASK_PRIO_TFT, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "1.54\" e-Paper 200x200: DIN=%d CLK=%d CS=%d DC=%d RST=%d BUSY=%d, %u MHz, partial >= %d s, full every %d",
             APP_EPD_DIN_GPIO, APP_EPD_CLK_GPIO, APP_EPD_CS_GPIO, APP_EPD_DC_GPIO, APP_EPD_RST_GPIO, APP_EPD_BUSY_GPIO,
             (unsigned)(APP_EPD_SPI_HZ / 1000000), APP_EPD_MIN_UPDATE_MS / 1000, APP_EPD_FULL_EVERY_N);
    return ESP_OK;
}
