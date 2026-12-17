/*
 * ui_epaper.c - Waveshare 1.54" e-Paper V2 (200x200, SSD1681) "Audio Card" UI.
 *
 * Layout (same as the ESP32S3-Radio-Eink reference):
 *   Top bar      : Wi-Fi dot + IP/AP                      | battery % + icon
 *   Upper header : rounded 56x56 station logo (left) + genre/#idx + station name
 *   Player card  : rounded card with state . rate . kbps, song / artist,
 *                  circular knob-mode badge (VOL/STA), Prev / Play-Pause / Next,
 *                  speaker icon, volume bar and Wi-Fi RSSI.
 *
 * Rotation 0/90/180/270 is applied in the pixel plotter, so the whole frame
 * buffer is rendered in the chosen orientation and the panel RAM layout never
 * changes. Changing the rotation forces a full refresh.
 *
 * Wiring (APP_EPD_* in app_config.h): DIN=MOSI, CLK=SCK, CS, DC, RST, BUSY.
 * SPI mode 0, 4 MHz. BUSY is HIGH while the controller works; every wait has
 * a timeout so a missing BUSY wire cannot hang the task.
 */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "app_config.h"
#include "app_status.h"
#include "station_list.h"
#include "station_logos.h"
#include "stream_manager.h"
#include "wifi_manager.h"
#include "ui_epaper.h"

static const char *TAG = "epd";

#define EPD_W           200
#define EPD_H           200
#define EPD_STRIDE      (EPD_W / 8)
#define EPD_FB_SIZE     (EPD_STRIDE * EPD_H)
#define EPD_WHITE       1
#define EPD_BLACK       0

/* ---- 5x7 font, ASCII 0x20..0x7E (column major) --------------------------- */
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

/* ---- UI model ------------------------------------------------------------ */
typedef struct {
    char     ip[16];
    bool     wifi_connected;
    bool     ap_active;
    uint8_t  knob_mode;
    bool     mono;
    char     station[64];
    char     genre[32];
    char     title[128];
    playback_state_t playback;
    uint32_t rate;
    uint16_t kbps;
    uint8_t  volume;
    uint8_t  buffer_pct;
    int      station_index;
    int      rssi;
    uint16_t rotation;
    uint8_t  battery_pct;
} ui_model_t;

static DMA_ATTR uint8_t    s_fb[EPD_FB_SIZE];
static spi_device_handle_t s_spi = NULL;
static TaskHandle_t        s_task = NULL;
static uint16_t            s_rot = 0;
static volatile bool       s_sleep_req = false;
static SemaphoreHandle_t   s_sleep_done = NULL;
static StaticSemaphore_t   s_sleep_done_buf;

/* ---- string helpers ------------------------------------------------------ */
static int text_width(const char *s, int scale)
{
    size_t n = strlen(s);
    return n == 0 ? 0 : (int)(n * 6 * scale - scale);
}

static void scopy(char *dst, size_t dst_sz, const char *src)
{
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* "Artist - Song" -> artist + song; bare titles stay as the song. */
static void split_title(const ui_model_t *m, char *song, size_t song_sz, char *artist, size_t art_sz)
{
    const char *raw = m->title;
    artist[0] = '\0';
    if (raw[0] == '\0') {
        scopy(song, song_sz, m->playback == PB_PLAYING ? "Live broadcast" :
              (m->playback == PB_STOPPED ? "Paused / Stopped" : "Connecting stream..."));
        return;
    }
    const char *sep = strstr(raw, " - ");
    if (sep != NULL && sep > raw && sep[3] != '\0') {
        size_t alen = (size_t)(sep - raw);
        if (alen >= art_sz) alen = art_sz - 1;
        memcpy(artist, raw, alen);
        artist[alen] = '\0';
        scopy(song, song_sz, sep + 3);
    } else {
        scopy(song, song_sz, raw);
    }
}

/* Word-wrap: fills up to max_lines lines of at most max_chars characters. */
static int wrap_lines(const char *src, int max_chars, int max_lines, char lines[][48])
{
    int count = 0;
    const char *p = src;
    while (*p && count < max_lines) {
        while (*p == ' ') p++;
        if (*p == '\0') break;
        int len = (int)strlen(p);
        if (len <= max_chars) {
            scopy(lines[count], 48, p);
            count++;
            break;
        }
        int cut = max_chars;
        if (count < max_lines - 1) {
            int sp = cut;
            while (sp > 0 && p[sp] != ' ') sp--;
            if (sp > max_chars / 3) cut = sp;
        }
        if (cut >= 47) cut = 47;
        memcpy(lines[count], p, (size_t)cut);
        lines[count][cut] = '\0';
        count++;
        p += cut;
    }
    return count;
}

static void model_capture(ui_model_t *m)
{
    app_status_t st;
    app_status_get(&st);
    wifi_manager_get_ip(m->ip, sizeof(m->ip));
    m->wifi_connected = wifi_manager_is_connected();
    m->ap_active = wifi_manager_is_ap_active();
    m->knob_mode = st.encoder_mode;
    m->mono = st.mono;
    memcpy(m->station, st.station_name, sizeof(m->station));
    memcpy(m->genre, st.genre, sizeof(m->genre));
    memcpy(m->title, st.stream_title, sizeof(m->title));
    m->playback = st.playback;
    m->rate = st.sample_rate;
    m->kbps = st.bitrate_kbps;
    m->volume = st.volume;
    size_t cap = stream_manager_capacity();
    m->buffer_pct = cap ? (uint8_t)(stream_manager_bytes_available() * 100 / cap) : 0;
    m->station_index = st.station_index;
    m->rssi = wifi_manager_get_rssi();
    m->rotation = st.display_rot;
    m->battery_pct = st.battery_pct;
}

static bool model_changed(const ui_model_t *a, const ui_model_t *b)
{
    return strcmp(a->ip, b->ip) != 0 ||
           a->wifi_connected != b->wifi_connected ||
           a->ap_active != b->ap_active ||
           a->knob_mode != b->knob_mode ||
           a->mono != b->mono ||
           strcmp(a->station, b->station) != 0 ||
           strcmp(a->title, b->title) != 0 ||
           a->playback != b->playback ||
           a->volume != b->volume ||
           a->station_index != b->station_index ||
           (a->rssi / 10) != (b->rssi / 10) ||
           a->rotation != b->rotation ||
           a->battery_pct != b->battery_pct;
}

/* ---- SSD1681 low level ----------------------------------------------------- */
static void epd_cmd(uint8_t cmd)
{
    spi_transaction_t t = { .length = 8, .tx_buffer = &cmd };
    gpio_set_level(APP_EPD_DC_GPIO, 0);
    spi_device_polling_transmit(s_spi, &t);
}

static void epd_data(const uint8_t *data, size_t len)
{
    if (len == 0) return;
    spi_transaction_t t = { .length = len * 8, .tx_buffer = data };
    gpio_set_level(APP_EPD_DC_GPIO, 1);
    spi_device_polling_transmit(s_spi, &t);
}

static void epd_byte(uint8_t b)
{
    epd_data(&b, 1);
}

/* BUSY is HIGH while the controller works. */
static bool epd_wait_busy(uint32_t timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (gpio_get_level(APP_EPD_BUSY_GPIO) == 1) {
        if (esp_timer_get_time() > deadline) {
            ESP_LOGW(TAG, "BUSY timeout (%lu ms)", (unsigned long)timeout_ms);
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
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_set_level(APP_EPD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    epd_wait_busy(2000);
}

static void epd_set_window_and_cursor(void)
{
    const uint8_t x_win[2] = { 0x00, EPD_STRIDE - 1 };
    const uint8_t y_win[4] = { 0x00, 0x00, (EPD_H - 1) & 0xFF, ((EPD_H - 1) >> 8) & 0xFF };
    const uint8_t y_cur[2] = { 0x00, 0x00 };
    epd_cmd(0x44); epd_data(x_win, sizeof(x_win));      /* RAM X start/end (bytes) */
    epd_cmd(0x45); epd_data(y_win, sizeof(y_win));      /* RAM Y start/end          */
    epd_cmd(0x4E); epd_byte(0x00);                      /* X counter                */
    epd_cmd(0x4F); epd_data(y_cur, sizeof(y_cur));      /* Y counter                */
}

static void epd_init_panel(void)
{
    const uint8_t drv_out[3] = { (EPD_H - 1) & 0xFF, ((EPD_H - 1) >> 8) & 0xFF, 0x00 };
    epd_hw_reset();
    epd_cmd(0x12);                                      /* SW reset                 */
    epd_wait_busy(2000);
    epd_cmd(0x01); epd_data(drv_out, sizeof(drv_out));  /* driver output control    */
    epd_cmd(0x11); epd_byte(0x03);                      /* data entry X+, Y+        */
    epd_set_window_and_cursor();
    epd_cmd(0x3C); epd_byte(0x05);                      /* border waveform          */
    epd_cmd(0x18); epd_byte(0x80);                      /* internal temp sensor     */
    epd_wait_busy(2000);
}

/* Full refresh (black/white flashing, ~1.5 s): also loads the base image. */
static void epd_display_full(void)
{
    epd_init_panel();
    epd_cmd(0x24); epd_data(s_fb, EPD_FB_SIZE);
    epd_set_window_and_cursor();
    epd_cmd(0x26); epd_data(s_fb, EPD_FB_SIZE);
    epd_cmd(0x22); epd_byte(0xF7);
    epd_cmd(0x20);
    epd_wait_busy(5000);
}

/* Partial refresh (~0.3 s, no flashing). */
static void epd_display_partial(void)
{
    epd_hw_reset();
    epd_cmd(0x3C); epd_byte(0x80);
    epd_cmd(0x11); epd_byte(0x03);
    epd_set_window_and_cursor();
    epd_cmd(0x24); epd_data(s_fb, EPD_FB_SIZE);
    epd_cmd(0x22); epd_byte(0xFF);
    epd_cmd(0x20);
    epd_wait_busy(3000);
}

/* ---- 1-bpp drawing with rotation ------------------------------------------- */
static inline void put_pixel(int x, int y, uint8_t col)
{
    if (x < 0 || x >= EPD_W || y < 0 || y >= EPD_H) return;
    int px, py;
    switch (s_rot) {
    case 90:  px = EPD_W - 1 - y; py = x;             break;
    case 180: px = EPD_W - 1 - x; py = EPD_H - 1 - y; break;
    case 270: px = y;             py = EPD_H - 1 - x; break;
    default:  px = x;             py = y;             break;
    }
    size_t idx = (size_t)py * EPD_STRIDE + (size_t)(px >> 3);
    uint8_t mask = (uint8_t)(0x80U >> (px & 7));
    if (col) s_fb[idx] |= mask;
    else     s_fb[idx] &= (uint8_t)~mask;
}

static void fill_rect(int x, int y, int w, int h, uint8_t col)
{
    for (int dy = 0; dy < h; dy++)
        for (int dx = 0; dx < w; dx++) put_pixel(x + dx, y + dy, col);
}

static void draw_hline(int x, int y, int w, uint8_t col)
{
    for (int dx = 0; dx < w; dx++) put_pixel(x + dx, y, col);
}

static void draw_rect(int x, int y, int w, int h, uint8_t col)
{
    draw_hline(x, y, w, col);
    draw_hline(x, y + h - 1, w, col);
    for (int dy = 0; dy < h; dy++) {
        put_pixel(x, y + dy, col);
        put_pixel(x + w - 1, y + dy, col);
    }
}

static void fill_circle(int cx, int cy, int r, uint8_t col)
{
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r2) put_pixel(cx + dx, cy + dy, col);
}

static void draw_circle(int cx, int cy, int r, uint8_t col)
{
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        put_pixel(cx + x, cy + y, col); put_pixel(cx + y, cy + x, col);
        put_pixel(cx - y, cy + x, col); put_pixel(cx - x, cy + y, col);
        put_pixel(cx - x, cy - y, col); put_pixel(cx - y, cy - x, col);
        put_pixel(cx + y, cy - x, col); put_pixel(cx + x, cy - y, col);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x + 1); }
    }
}

static void draw_round_rect(int x, int y, int w, int h, int r, uint8_t col)
{
    draw_hline(x + r, y, w - 2 * r, col);
    draw_hline(x + r, y + h - 1, w - 2 * r, col);
    for (int dy = r; dy < h - r; dy++) {
        put_pixel(x, y + dy, col);
        put_pixel(x + w - 1, y + dy, col);
    }
    int px = r, py = 0, err = 1 - r;
    int cx0 = x + r, cx1 = x + w - r - 1;
    int cy0 = y + r, cy1 = y + h - r - 1;
    while (px >= py) {
        put_pixel(cx0 - px, cy0 - py, col); put_pixel(cx0 - py, cy0 - px, col);
        put_pixel(cx1 + px, cy0 - py, col); put_pixel(cx1 + py, cy0 - px, col);
        put_pixel(cx0 - px, cy1 + py, col); put_pixel(cx0 - py, cy1 + px, col);
        put_pixel(cx1 + px, cy1 + py, col); put_pixel(cx1 + py, cy1 + px, col);
        py++;
        if (err < 0) err += 2 * py + 1;
        else { px--; err += 2 * (py - px + 1); }
    }
}

static void draw_line(int x0, int y0, int x1, int y1, uint8_t col)
{
    int dx = x1 - x0, dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    int steps = adx > ady ? adx : ady;
    if (steps == 0) { put_pixel(x0, y0, col); return; }
    for (int i = 0; i <= steps; i++) put_pixel(x0 + dx * i / steps, y0 + dy * i / steps, col);
}

static void draw_text(int x, int y, const char *s, int scale, uint8_t col)
{
    for (size_t i = 0; s[i] != '\0'; i++) {
        int cx = x + (int)i * 6 * scale;
        if (cx >= EPD_W) break;
        if (cx + 5 * scale < 0) continue;
        uint8_t ch = (uint8_t)s[i];
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        const uint8_t *glyph = kFont5x7[ch - 0x20];
        for (int gx = 0; gx < 5; gx++) {
            uint8_t bits = glyph[gx];
            for (int gy = 0; gy < 7; gy++)
                if (bits & (1U << gy)) fill_rect(cx + gx * scale, y + gy * scale, scale, scale, col);
        }
    }
}

static void draw_battery(int x, int y, uint8_t pct)
{
    draw_rect(x, y, 15, 8, EPD_BLACK);
    fill_rect(x + 15, y + 2, 2, 4, EPD_BLACK);
    int fill_w = (11 * pct + 50) / 100;
    if (fill_w > 11) fill_w = 11;
    if (fill_w > 0) fill_rect(x + 2, y + 2, fill_w, 4, EPD_BLACK);
}

static void draw_speaker(int x, int y, uint8_t vol)
{
    fill_rect(x, y + 3, 3, 5, EPD_BLACK);
    draw_line(x + 3, y + 3, x + 6, y, EPD_BLACK);
    draw_line(x + 3, y + 7, x + 6, y + 10, EPD_BLACK);
    fill_rect(x + 6, y, 1, 11, EPD_BLACK);
    if (vol == 0) {
        draw_line(x + 8, y + 3, x + 12, y + 7, EPD_BLACK);
        draw_line(x + 8, y + 7, x + 12, y + 3, EPD_BLACK);
    } else {
        fill_rect(x + 8, y + 3, 1, 5, EPD_BLACK);
        if (vol > 50) fill_rect(x + 10, y + 2, 1, 7, EPD_BLACK);
    }
}

/* ---- Audio Card frame ------------------------------------------------------- */
static void render_frame(const ui_model_t *m)
{
    s_rot = m->rotation;
    memset(s_fb, 0xFF, sizeof(s_fb));
    const bool playing = (m->playback == PB_PLAYING);

    /* 1. Top status bar (y = 0..14) */
    if (m->wifi_connected) {
        fill_circle(6, 7, 3, EPD_BLACK);
        draw_text(12, 4, m->ip, 1, EPD_BLACK);
    } else if (m->ap_active) {
        draw_circle(6, 7, 3, EPD_BLACK);
        draw_text(12, 4, "AP 192.168.4.1", 1, EPD_BLACK);
    } else {
        draw_circle(6, 7, 3, EPD_BLACK);
        draw_text(12, 4, "connecting...", 1, EPD_BLACK);
    }
    char bat_txt[8];
    snprintf(bat_txt, sizeof(bat_txt), "%u%%", (unsigned)m->battery_pct);
    draw_battery(EPD_W - 21, 3, m->battery_pct);
    draw_text(EPD_W - 24 - text_width(bat_txt, 1), 4, bat_txt, 1, EPD_BLACK);
    draw_hline(6, 14, EPD_W - 12, EPD_BLACK);

    /* 2. Upper header: rounded station logo (left) + genre/#idx + station name */
    const int art_x = 8, art_y = 20, art_s = 56;
    int logo_idx = m->station_index;
    if (logo_idx < 0 || logo_idx >= (int)(sizeof(kStationLogos) / sizeof(kStationLogos[0]))) logo_idx = 0;
    const uint8_t *logo = kStationLogos[logo_idx];
    for (int ly = 0; ly < STATION_LOGO_H; ly++) {
        for (int lx = 0; lx < STATION_LOGO_W; lx++) {
            /* clip the 4x4 corners for a rounded-square look */
            int cx = lx < 4 ? 3 - lx : (lx >= art_s - 4 ? lx - (art_s - 4) : -1);
            int cy = ly < 4 ? 3 - ly : (ly >= art_s - 4 ? ly - (art_s - 4) : -1);
            if (cx >= 0 && cy >= 0 && cx * cx + cy * cy > 12) continue;
            uint8_t bit = (logo[ly * STATION_LOGO_STRIDE + (lx >> 3)] >> (7 - (lx & 7))) & 1U;
            put_pixel(art_x + lx, art_y + ly, bit ? EPD_WHITE : EPD_BLACK);
        }
    }
    draw_round_rect(art_x, art_y, art_s, art_s, 6, EPD_BLACK);

    char meta[64];
    snprintf(meta, sizeof(meta), "%s . #%d/%u", m->genre[0] ? m->genre : "Radio",
             m->station_index + 1, (unsigned)station_list_count());
    if (text_width(meta, 1) > 122) meta[122 / 6] = '\0';
    draw_text(72, 22, meta, 1, EPD_BLACK);

    char st_lines[2][48];
    int st_scale = (text_width(m->station, 2) <= 120) ? 2 : 1;
    int st_chars = (st_scale == 2) ? 10 : 20;
    int n_st = wrap_lines(m->station[0] ? m->station : "ESP32-C5 Radio", st_chars, 2, st_lines);
    for (int i = 0; i < n_st; i++) {
        int ty = 35 + i * (st_scale == 2 ? 17 : 10);
        draw_text(72, ty, st_lines[i], st_scale, EPD_BLACK);
        if (st_scale == 1) draw_text(73, ty, st_lines[i], st_scale, EPD_BLACK);   /* faux bold */
    }

    /* 3. Player card (x = 6, y = 84, w = 188, h = 110) */
    draw_round_rect(6, 84, 188, 110, 8, EPD_BLACK);

    const char *st_str;
    switch (m->playback) {
    case PB_PLAYING:    st_str = "Playing";    break;
    case PB_BUFFERING:  st_str = "Buffering";  break;
    case PB_CONNECTING: st_str = "Connecting"; break;
    case PB_ERROR:      st_str = "Error";      break;
    default:            st_str = "Stopped";    break;
    }
    char sub_line[40];
    if (m->rate > 0 && m->kbps > 0) {
        snprintf(sub_line, sizeof(sub_line), "%s . %luHz . %uk", st_str, (unsigned long)m->rate, (unsigned)m->kbps);
    } else {
        snprintf(sub_line, sizeof(sub_line), "%s . %s", st_str, m->mono ? "Mono" : "Stereo");
    }
    if (text_width(sub_line, 1) > 172) sub_line[172 / 6] = '\0';
    draw_text(14, 92, sub_line, 1, EPD_BLACK);

    char song[96], artist[48], song_lines[2][48];
    split_title(m, song, sizeof(song), artist, sizeof(artist));
    int n_song = wrap_lines(song, 28, 2, song_lines);
    for (int i = 0; i < n_song; i++) {
        draw_text(14, 104 + i * 10, song_lines[i], 1, EPD_BLACK);
        draw_text(15, 104 + i * 10, song_lines[i], 1, EPD_BLACK);                 /* faux bold */
    }
    if (n_song == 1 && artist[0] != '\0') {
        if (text_width(artist, 1) > 172) artist[172 / 6] = '\0';
        draw_text(14, 115, artist, 1, EPD_BLACK);
    }

    /* Transport row (y = 148) */
    const int cy = 148;
    draw_circle(28, cy, 11, EPD_BLACK);                                           /* knob badge */
    const char *km = (m->knob_mode == 0) ? "VOL" : "STA";
    draw_text(28 - text_width(km, 1) / 2, cy - 3, km, 1, EPD_BLACK);

    fill_rect(60, cy - 4, 2, 9, EPD_BLACK);                                       /* |<  */
    draw_line(63, cy, 68, cy - 4, EPD_BLACK);
    draw_line(63, cy, 68, cy + 4, EPD_BLACK);
    draw_line(68, cy - 4, 68, cy + 4, EPD_BLACK);

    fill_circle(100, cy, 14, EPD_BLACK);                                          /* play/pause */
    if (playing) {
        fill_rect(95, cy - 5, 3, 11, EPD_WHITE);
        fill_rect(102, cy - 5, 3, 11, EPD_WHITE);
    } else {
        for (int dx = 0; dx < 8; dx++) {
            int half = (7 - dx) / 2;
            fill_rect(97 + dx, cy - half, 1, half * 2 + 1, EPD_WHITE);
        }
    }

    draw_line(132, cy - 4, 132, cy + 4, EPD_BLACK);                               /* >|  */
    draw_line(132, cy - 4, 137, cy, EPD_BLACK);
    draw_line(132, cy + 4, 137, cy, EPD_BLACK);
    fill_rect(138, cy - 4, 2, 9, EPD_BLACK);

    draw_speaker(166, cy - 5, m->volume);

    /* Volume bar + RSSI (y = 176) */
    char left_v[12], right_v[12];
    if (m->playback == PB_BUFFERING || m->playback == PB_CONNECTING) {
        snprintf(left_v, sizeof(left_v), "BUF%u%%", (unsigned)m->buffer_pct);
    } else {
        snprintf(left_v, sizeof(left_v), "%u%%", (unsigned)m->volume);
    }
    if (m->wifi_connected) snprintf(right_v, sizeof(right_v), "%ddB", m->rssi);
    else                   snprintf(right_v, sizeof(right_v), "--dB");
    draw_text(14, 174, left_v, 1, EPD_BLACK);
    int rw = text_width(right_v, 1);
    draw_text(186 - rw, 174, right_v, 1, EPD_BLACK);

    const int bar_x0 = 44, bar_x1 = 180 - rw, bar_w = bar_x1 - bar_x0;
    if (bar_w > 20) {
        draw_hline(bar_x0, 177, bar_w, EPD_BLACK);
        int fill_w = bar_w * m->volume / 100;
        if (fill_w > 0) fill_rect(bar_x0, 176, fill_w, 3, EPD_BLACK);
    }
}

/* ---- task ------------------------------------------------------------------- */
/* Runs in epd_task, the only user of the SPI device. The image stays visible. */
static void epd_enter_sleep(void)
{
    static const char *const kTitle = "SLEEP";
    static const char *const kHint = "Press knob to wake";
    fill_rect(0, 0, EPD_W, EPD_H, EPD_WHITE);
    draw_text((EPD_W - text_width(kTitle, 4)) / 2, 72, kTitle, 4, EPD_BLACK);
    draw_text((EPD_W - text_width(kHint, 1)) / 2, 116, kHint, 1, EPD_BLACK);
    epd_display_full();
    epd_cmd(0x10); epd_byte(0x01);                      /* deep sleep mode 1        */
    gpio_set_level(APP_EPD_RST_GPIO, 1);
    gpio_hold_en(APP_EPD_RST_GPIO);                     /* a LOW would wake the panel */
}

static void epd_task(void *arg)
{
    (void)arg;
    static ui_model_t cur, last;
    memset(&cur, 0, sizeof(cur));
    model_capture(&cur);
    render_frame(&cur);
    epd_display_full();
    last = cur;
    ESP_LOGI(TAG, "initial full frame drawn (rotation %u)", (unsigned)cur.rotation);

    uint32_t partial_cnt = 0;
    int64_t last_update_us = esp_timer_get_time();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(APP_EPD_REFRESH_MS));
        if (s_sleep_req) {
            epd_enter_sleep();
            xSemaphoreGive(s_sleep_done);
            vTaskSuspend(NULL);
        }
        model_capture(&cur);
        if (!model_changed(&cur, &last)) continue;
        int64_t now_us = esp_timer_get_time();
        if ((now_us - last_update_us) < (int64_t)APP_EPD_MIN_UPDATE_MS * 1000 && cur.rotation == last.rotation) {
            continue;                                   /* debounce rapid knob changes */
        }
        render_frame(&cur);
        partial_cnt++;
        bool full = partial_cnt >= APP_EPD_FULL_EVERY_N || cur.rotation != last.rotation;
        if (full) {
            epd_display_full();
            partial_cnt = 0;
        } else {
            epd_display_partial();
        }
        last = cur;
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
    gpio_set_level(APP_EPD_DC_GPIO, 0);
    gpio_set_level(APP_EPD_RST_GPIO, 1);
    gpio_hold_dis(APP_EPD_RST_GPIO);            /* latched HIGH during deep sleep */

    gpio_reset_pin(APP_EPD_BUSY_GPIO);
    gpio_config_t in = {
        .pin_bit_mask = (1ULL << APP_EPD_BUSY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,      /* reads idle if the wire is missing */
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
    s_sleep_done = xSemaphoreCreateBinaryStatic(&s_sleep_done_buf);
    if (xTaskCreate(epd_task, "epd_ui", APP_TASK_STACK_EPD, NULL, APP_TASK_PRIO_EPD, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "1.54\" e-Paper 200x200 Audio Card UI: DIN=%d CLK=%d CS=%d DC=%d RST=%d BUSY=%d, %u MHz",
             APP_EPD_DIN_GPIO, APP_EPD_CLK_GPIO, APP_EPD_CS_GPIO, APP_EPD_DC_GPIO, APP_EPD_RST_GPIO,
             APP_EPD_BUSY_GPIO, (unsigned)(APP_EPD_SPI_HZ / 1000000));
    return ESP_OK;
}

esp_err_t ui_epaper_sleep(uint32_t timeout_ms)
{
    if (s_task == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_sleep_req = true;
    return xSemaphoreTake(s_sleep_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
