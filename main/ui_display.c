/*
 * ui_display.c - "Vinyl Player" UI on a 1.54" ST7789 240x240 (esp_lcd, SPI2).
 *
 * Layout (ported from Dev-pmthang/esp32wroom_radio, re-sized for the C5):
 *    0.. 15  top bar  : wifi dot + IP                       | MONO / KNOB mode
 *   16..147  vinyl    : 148x132 record, spins while PLAYING, tonearm lifts on stop
 *  148..179  title    : song (scale 2, marquee when long) + "station . artist"
 *  180..199  slider   : playback state + volume line + VOL %
 *  200..239  bottom   : station n/N | prev / play-pause / next | RSSI
 *
 * Rendering: every region is drawn through ONE shared 3840-byte DMA buffer
 * (240x8 or 148x12 pixels per strip); nothing else is allocated. The task
 * runs at 12.5 FPS while playing (disc + marquee) and 5 Hz otherwise, always
 * below the audio and network tasks in priority.
 */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_system.h"
#include "esp_attr.h"

#include "app_config.h"
#include "app_status.h"
#include "station_list.h"
#include "stream_manager.h"
#include "wifi_manager.h"
#include "ui_display.h"

static const char *TAG = "tft";

#define TFT_W           240
#define TFT_H           240
#define SURF_PIXELS     1920            /* 3840 B: 240x8 or 148x12 */

/* RGB565 stored big-endian: the panel reads the high byte first over SPI. */
#define RAW565(r, g, b) ((uint16_t)((((r) & 0xF8U) << 8) | (((g) & 0xFCU) << 3) | (((b) & 0xF8U) >> 3)))
#define BE565(r, g, b)  ((uint16_t)((RAW565(r, g, b) >> 8) | (RAW565(r, g, b) << 8)))

/* Warm retro palette (reference project) */
#define COL_BG          BE565(244, 241, 234)
#define COL_SHADOW      BE565(212, 207, 196)
#define COL_SHADOW_SOFT BE565(228, 224, 215)
#define COL_VINYL       0x0000U
#define COL_RIM         BE565(26, 26, 26)
#define COL_SHEEN       BE565(18, 18, 18)
#define COL_GROOVE      BE565(50, 50, 50)
#define COL_GLINT1      BE565(82, 82, 82)
#define COL_GLINT2      BE565(115, 115, 115)
#define COL_LABEL       BE565(194, 75, 56)
#define COL_LABEL_DARK  BE565(166, 58, 42)
#define COL_LABEL_RING  BE565(224, 152, 136)
#define COL_LABEL_TEXT  BE565(250, 245, 238)
#define COL_ARM         BE565(192, 162, 102)
#define COL_ARM_EDGE    BE565(156, 128, 72)
#define COL_TEXT        BE565(28, 28, 28)
#define COL_MUTED       BE565(132, 126, 118)
#define COL_TRACK       BE565(208, 203, 194)
#define COL_BTN         BE565(228, 224, 215)
#define COL_OK          BE565(46, 148, 74)
#define COL_WARN        BE565(200, 140, 20)
#define COL_ERR         BE565(190, 50, 50)
#define COL_WHITE       0xFFFFU

/* ---- regions ---------------------------------------------------------------- */
#define TOP_Y           0
#define TOP_H           16
#define VINYL_X         46
#define VINYL_Y         16
#define VINYL_W         148
#define VINYL_H         132
#define VINYL_CX        74              /* centre in vinyl-local coordinates */
#define VINYL_CY        58
#define VINYL_R         54
#define LABEL_R         21
#define HOLE_R          3
#define TITLE_Y         148
#define TITLE_H         32
#define SLIDER_Y        180
#define SLIDER_H        20
#define BOTTOM_Y        200
#define BOTTOM_H        40

#define FRAME_MS_PLAY   80              /* 12.5 FPS while the disc spins */
#define FRAME_MS_IDLE   200
#define DISC_STEP_DEG   12              /* 150 deg/s ~ 25 RPM */
#define MARQUEE_PX      2
#define MARQUEE_PAUSE_MS 2000

/* ---- sin/cos LUT, Q10 (round(sin(deg) * 1024)) ---------------------------- */
static const int16_t sin_lut[360] = {
       0,   18,   36,   54,   71,   89,  107,  125,  143,  160,  178,  195,  213,  230,  248,  265,
     282,  299,  316,  333,  350,  367,  384,  400,  416,  433,  449,  465,  481,  496,  512,  527,
     543,  558,  573,  587,  602,  616,  630,  644,  658,  672,  685,  698,  711,  724,  737,  749,
     761,  773,  784,  796,  807,  818,  828,  839,  849,  859,  868,  878,  887,  896,  904,  912,
     920,  928,  935,  943,  949,  956,  962,  968,  974,  979,  984,  989,  994,  998, 1002, 1005,
    1008, 1011, 1014, 1016, 1018, 1020, 1022, 1023, 1023, 1024, 1024, 1024, 1023, 1023, 1022, 1020,
    1018, 1016, 1014, 1011, 1008, 1005, 1002,  998,  994,  989,  984,  979,  974,  968,  962,  956,
     949,  943,  935,  928,  920,  912,  904,  896,  887,  878,  868,  859,  849,  839,  828,  818,
     807,  796,  784,  773,  761,  749,  737,  724,  711,  698,  685,  672,  658,  644,  630,  616,
     602,  587,  573,  558,  543,  527,  512,  496,  481,  465,  449,  433,  416,  400,  384,  367,
     350,  333,  316,  299,  282,  265,  248,  230,  213,  195,  178,  160,  143,  125,  107,   89,
      71,   54,   36,   18,    0,  -18,  -36,  -54,  -71,  -89, -107, -125, -143, -160, -178, -195,
    -213, -230, -248, -265, -282, -299, -316, -333, -350, -367, -384, -400, -416, -433, -449, -465,
    -481, -496, -512, -527, -543, -558, -573, -587, -602, -616, -630, -644, -658, -672, -685, -698,
    -711, -724, -737, -749, -761, -773, -784, -796, -807, -818, -828, -839, -849, -859, -868, -878,
    -887, -896, -904, -912, -920, -928, -935, -943, -949, -956, -962, -968, -974, -979, -984, -989,
    -994, -998,-1002,-1005,-1008,-1011,-1014,-1016,-1018,-1020,-1022,-1023,-1023,-1024,-1024,-1024,
   -1023,-1023,-1022,-1020,-1018,-1016,-1014,-1011,-1008,-1005,-1002, -998, -994, -989, -984, -979,
    -974, -968, -962, -956, -949, -943, -935, -928, -920, -912, -904, -896, -887, -878, -868, -859,
    -849, -839, -828, -818, -807, -796, -784, -773, -761, -749, -737, -724, -711, -698, -685, -672,
    -658, -644, -630, -616, -602, -587, -573, -558, -543, -527, -512, -496, -481, -465, -449, -433,
    -416, -400, -384, -367, -350, -333, -316, -299, -282, -265, -248, -230, -213, -195, -178, -160,
    -143, -125, -107,  -89,  -71,  -54,  -36,  -18
};

static inline int32_t cos_q10(int deg)
{
    return sin_lut[(deg + 90) % 360];
}

/* ---- 5x7 font, ASCII 0x20..0x7E (classic glcd font, column major) ------ */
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

/* ---- shared surface -------------------------------------------------------- */
static DMA_ATTR uint16_t s_buf[SURF_PIXELS];
static int s_sx0, s_sy0, s_sw, s_sh;         /* current surface: screen origin + size */

static esp_lcd_panel_io_handle_t s_io = NULL;
static esp_lcd_panel_handle_t    s_panel = NULL;
static SemaphoreHandle_t         s_dma_done = NULL;
static StaticSemaphore_t         s_dma_done_buf;
static TaskHandle_t              s_task = NULL;

typedef struct {
    char     ip[16];
    bool     wifi_connected;
    bool     ap_active;
    uint8_t  knob_mode;
    bool     mono;
    char     station[64];
    char     title[128];
    playback_state_t playback;
    char     error[64];
    uint32_t rate;
    uint16_t kbps;
    uint8_t  volume;
    uint8_t  buffer_pct;
    int      station_index;
    int      rssi;
    /* animation state (task owned) */
    int      disc_deg;
    int      marquee_px;
} ui_model_t;

static bool IRAM_ATTR on_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ev, void *ctx)
{
    (void)io;
    (void)ev;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_done, &woken);
    return woken == pdTRUE;
}

static void surface_begin(int x0, int y0, int w, int h, uint16_t bg)
{
    s_sx0 = x0;
    s_sy0 = y0;
    s_sw = w;
    s_sh = h;
    int n = w * h;
    for (int i = 0; i < n; i++) {
        s_buf[i] = bg;
    }
}

static void surface_flush(void)
{
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, s_sx0, s_sy0, s_sx0 + s_sw, s_sy0 + s_sh, s_buf);
    if (err == ESP_OK) {
        if (xSemaphoreTake(s_dma_done, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "DMA completion timeout");
        }
    } else {
        ESP_LOGW(TAG, "draw_bitmap: %s", esp_err_to_name(err));
    }
}

/* Paint a screen region through the shared buffer, strip by strip. */
static void render_region(int x0, int y0, int w, int h, uint16_t bg, void (*paint)(const ui_model_t *),
                          const ui_model_t *m)
{
    int max_rows = SURF_PIXELS / w;
    for (int y = y0; y < y0 + h; y += max_rows) {
        int rows = (y0 + h - y) < max_rows ? (y0 + h - y) : max_rows;
        surface_begin(x0, y, w, rows, bg);
        paint(m);
        surface_flush();
    }
}

/* ---- primitives in SCREEN coordinates, clipped to the current surface ----- */
static inline void put_pixel(int x, int y, uint16_t col)
{
    int lx = x - s_sx0;
    int ly = y - s_sy0;
    if (lx >= 0 && lx < s_sw && ly >= 0 && ly < s_sh) {
        s_buf[ly * s_sw + lx] = col;
    }
}

static void fill_rect(int x, int y, int w, int h, uint16_t col)
{
    int lx0 = x - s_sx0, ly0 = y - s_sy0;
    int lx1 = lx0 + w, ly1 = ly0 + h;
    if (lx0 < 0) lx0 = 0;
    if (ly0 < 0) ly0 = 0;
    if (lx1 > s_sw) lx1 = s_sw;
    if (ly1 > s_sh) ly1 = s_sh;
    for (int r = ly0; r < ly1; r++) {
        uint16_t *row = &s_buf[r * s_sw];
        for (int c = lx0; c < lx1; c++) {
            row[c] = col;
        }
    }
}

static void fill_circle(int cx, int cy, int r, uint16_t col)
{
    if (cy + r < s_sy0 || cy - r >= s_sy0 + s_sh) {
        return;
    }
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        int y = cy + dy;
        if (y < s_sy0 || y >= s_sy0 + s_sh) continue;
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                put_pixel(cx + dx, y, col);
            }
        }
    }
}

static void draw_line(int x0, int y0, int x1, int y1, uint16_t col)
{
    int dx = x1 - x0, dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    int steps = adx > ady ? adx : ady;
    if (steps == 0) {
        put_pixel(x0, y0, col);
        return;
    }
    for (int i = 0; i <= steps; i++) {
        put_pixel(x0 + dx * i / steps, y0 + dy * i / steps, col);
    }
}

static void draw_wide_line(int x0, int y0, int x1, int y1, int r, uint16_t col)
{
    int dx = x1 - x0, dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    int steps = adx > ady ? adx : ady;
    if (steps == 0) steps = 1;
    for (int i = 0; i <= steps; i++) {
        fill_circle(x0 + dx * i / steps, y0 + dy * i / steps, r, col);
    }
}

static int text_width(const char *s, int scale)
{
    size_t n = strlen(s);
    return n == 0 ? 0 : (int)(n * 6 * scale - scale);
}

static void draw_text(int x, int y, const char *s, int scale, uint16_t col)
{
    if (y + 7 * scale <= s_sy0 || y >= s_sy0 + s_sh) {
        return;
    }
    for (size_t i = 0; s[i] != '\0'; i++) {
        int cx = x + (int)i * 6 * scale;
        if (cx >= s_sx0 + s_sw) break;
        if (cx + 5 * scale < s_sx0) continue;
        uint8_t ch = (uint8_t)s[i];
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        const uint8_t *glyph = kFont5x7[ch - 0x20];
        for (int gx = 0; gx < 5; gx++) {
            uint8_t bits = glyph[gx];
            for (int gy = 0; gy < 7; gy++) {
                if (bits & (1U << gy)) {
                    fill_rect(cx + gx * scale, y + gy * scale, scale, scale, col);
                }
            }
        }
    }
}

static void draw_text_centered(int y, const char *s, int scale, uint16_t col)
{
    int x = (TFT_W - text_width(s, scale)) / 2;
    draw_text(x < 0 ? 0 : x, y, s, scale, col);
}

/* ---- 1. top bar ------------------------------------------------------------- */
static void paint_top(const ui_model_t *m)
{
    uint16_t dot = m->wifi_connected ? COL_OK : (m->ap_active ? COL_WARN : COL_ERR);
    fill_circle(8, 7, 3, dot);
    if (m->wifi_connected) {
        draw_text(14, 4, m->ip, 1, COL_TEXT);
    } else if (m->ap_active) {
        draw_text(14, 4, "AP 192.168.4.1", 1, COL_WARN);
    } else {
        draw_text(14, 4, "connecting...", 1, COL_MUTED);
    }
    char right[20];
    snprintf(right, sizeof(right), "%s%s", m->mono ? "MONO " : "", m->knob_mode == 0 ? "KNOB:VOL" : "KNOB:STA");
    draw_text(TFT_W - 6 - text_width(right, 1), 4, right, 1, m->knob_mode == 0 ? COL_LABEL : COL_OK);
}

/* ---- 2. vinyl record --------------------------------------------------------- */
static void paint_vinyl(const ui_model_t *m)
{
    const bool playing = (m->playback == PB_PLAYING);
    const int32_t cos_a = cos_q10(m->disc_deg);
    const int32_t sin_a = sin_lut[m->disc_deg];
    const int32_t r_outer2 = VINYL_R * VINYL_R;
    const int32_t r_rim2 = (VINYL_R - 2) * (VINYL_R - 2);
    const int32_t r_label2 = LABEL_R * LABEL_R;
    const int32_t r_ring1 = (LABEL_R - 3) * (LABEL_R - 3);
    const int32_t r_ring2 = (LABEL_R - 4) * (LABEL_R - 4);
    const int32_t r_hole2 = HOLE_R * HOLE_R;
    /* soft elliptic shadow under the record (local y = 120, a = 51, b = 5) */
    const int32_t sh_a2 = 51 * 51, sh_b2 = 5 * 5;
    const int32_t sh_core = sh_a2 * sh_b2, sh_soft = sh_core + 18000;

    for (int ly = 0; ly < s_sh; ly++) {
        int y = (s_sy0 + ly) - VINYL_Y;             /* vinyl-local y */
        int32_t dy = y - VINYL_CY;
        int32_t dy2 = dy * dy;
        int32_t sdy = y - 120;
        int32_t sdy_term = sdy * sdy * sh_a2;
        uint16_t *line = &s_buf[ly * s_sw];
        for (int x = 0; x < VINYL_W; x++) {
            int32_t dx = x - VINYL_CX;
            int32_t d2 = dx * dx + dy2;
            uint16_t c;
            if (d2 > r_outer2) {
                c = COL_BG;
                if (y >= 112 && y <= 128) {
                    int32_t ell = dx * dx * sh_b2 + sdy_term;
                    if (ell <= sh_core) c = COL_SHADOW;
                    else if (ell <= sh_soft) c = COL_SHADOW_SOFT;
                }
            } else if (d2 > r_rim2) {
                c = COL_RIM;
            } else if (d2 <= r_hole2) {
                c = COL_VINYL;
            } else if (d2 <= r_label2) {
                /* terracotta label with a ring and a rotating marker */
                if (d2 >= r_ring2 && d2 <= r_ring1) {
                    c = COL_LABEL_RING;
                } else if (d2 > r_label2 - 32) {
                    c = COL_LABEL_DARK;
                } else {
                    int32_t rx = (dx * cos_a + dy * sin_a) >> 10;
                    int32_t ry = (-dx * sin_a + dy * cos_a) >> 10;
                    if (ry >= -1 && ry <= 1 && rx >= 6 && rx <= 15) {
                        c = COL_LABEL_TEXT;                 /* radial marker shows rotation */
                    } else if (ry >= 7 && ry <= 8 && rx >= -8 && rx <= 8 && ((rx + 12) & 3) != 0) {
                        c = COL_LABEL_RING;                 /* dashed "text" line */
                    } else {
                        c = COL_LABEL;
                    }
                }
            } else {
                int32_t rx = (dx * cos_a + dy * sin_a) >> 10;
                int32_t ry = (-dx * sin_a + dy * cos_a) >> 10;
                int32_t arx = rx < 0 ? -rx : rx;
                int32_t ary = ry < 0 ? -ry : ry;
                bool spec_core = (ary * 100 < arx * 12);
                bool spec_soft = (ary * 100 < arx * 25);
                bool groove = (d2 >= 25 * 25 - 18 && d2 <= 25 * 25 + 18) ||
                              (d2 >= 30 * 30 - 22 && d2 <= 30 * 30 + 22) ||
                              (d2 >= 35 * 35 - 26 && d2 <= 35 * 35 + 26) ||
                              (d2 >= 40 * 40 - 30 && d2 <= 40 * 40 + 30) ||
                              (d2 >= 45 * 45 - 34 && d2 <= 45 * 45 + 34) ||
                              (d2 >= 49 * 49 - 38 && d2 <= 49 * 49 + 38);
                if (groove) {
                    c = spec_core ? COL_GLINT2 : (spec_soft ? COL_GLINT1 : COL_GROOVE);
                } else {
                    c = spec_core ? COL_SHEEN : COL_VINYL;
                }
            }
            line[x] = c;
        }
    }

    /* brass tonearm: on the record while playing, lifted when stopped */
    const int pivot_x = VINYL_X + 124, pivot_y = VINYL_Y + 9;
    const int tip_x = VINYL_X + (playing ? 90 : 118);
    const int tip_y = VINYL_Y + (playing ? 46 : 52);
    draw_wide_line(pivot_x, pivot_y, tip_x, tip_y, 1, COL_ARM);
    fill_circle(pivot_x, pivot_y, 5, COL_ARM_EDGE);
    fill_circle(pivot_x, pivot_y, 4, COL_ARM);
    fill_circle(tip_x, tip_y, 2, COL_ARM_EDGE);
}

/* ---- 3. title + subtitle ----------------------------------------------------- */
/* Bounded copy / append that truncates silently (GCC's format-truncation
 * checker rejects snprintf here because truncation is exactly what we want). */
static void scopy(char *dst, size_t dst_sz, const char *src)
{
    size_t n = strlen(src);
    if (n >= dst_sz) {
        n = dst_sz - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void sappend(char *dst, size_t dst_sz, const char *src)
{
    size_t used = strlen(dst);
    if (used + 1 < dst_sz) {
        scopy(dst + used, dst_sz - used, src);
    }
}

static void split_title(const ui_model_t *m, char *song, size_t song_sz, char *sub, size_t sub_sz)
{
    const char *raw = m->title;
    if (raw[0] == '\0') {
        scopy(song, song_sz, m->playback == PB_PLAYING ? "Live stream" :
              (m->playback == PB_STOPPED ? "Stopped" : "Tuning..."));
        scopy(sub, sub_sz, m->station);
        return;
    }
    const char *sep = strstr(raw, " - ");
    if (sep != NULL && sep > raw && sep[3] != '\0') {
        size_t alen = (size_t)(sep - raw);
        char artist[48];
        if (alen >= sizeof(artist)) alen = sizeof(artist) - 1;
        memcpy(artist, raw, alen);
        artist[alen] = '\0';
        scopy(song, song_sz, sep + 3);
        scopy(sub, sub_sz, m->station);
        sappend(sub, sub_sz, " . ");
        sappend(sub, sub_sz, artist);
    } else {
        scopy(song, song_sz, raw);
        scopy(sub, sub_sz, m->station);
    }
}

static int s_song_px = 0;       /* width of the song line, for marquee decisions */

static void paint_title(const ui_model_t *m)
{
    char song[96], sub[64];
    split_title(m, song, sizeof(song), sub, sizeof(sub));
    int tw = text_width(song, 2) + 1;
    s_song_px = tw;
    const int max_w = TFT_W - 24;
    if (tw <= max_w) {
        int tx = (TFT_W - tw) / 2;
        draw_text(tx, TITLE_Y + 2, song, 2, COL_TEXT);
        draw_text(tx + 1, TITLE_Y + 2, song, 2, COL_TEXT);     /* faux bold */
    } else {
        int sx = 12 - m->marquee_px;
        draw_text(sx, TITLE_Y + 2, song, 2, COL_TEXT);
        draw_text(sx + 1, TITLE_Y + 2, song, 2, COL_TEXT);
        int second = sx + tw + 48;
        if (second < TFT_W - 12) {
            draw_text(sx + tw + 8, TITLE_Y + 2, " . ", 2, COL_LABEL);
            draw_text(second, TITLE_Y + 2, song, 2, COL_TEXT);
            draw_text(second + 1, TITLE_Y + 2, song, 2, COL_TEXT);
        }
        fill_rect(0, TITLE_Y, 10, 18, COL_BG);                 /* clean margins */
        fill_rect(TFT_W - 10, TITLE_Y, 10, 18, COL_BG);
    }
    if (text_width(sub, 1) > TFT_W - 12) {
        sub[(TFT_W - 12) / 6] = '\0';
    }
    draw_text_centered(TITLE_Y + 21, sub, 1, COL_MUTED);
}

/* ---- 4. slider: state + volume --------------------------------------------- */
static void paint_slider(const ui_model_t *m)
{
    const int bar_x0 = 18, bar_x1 = TFT_W - 18, bar_w = bar_x1 - bar_x0, bar_y = SLIDER_Y + 5;
    fill_rect(bar_x0, bar_y, bar_w, 2, COL_TRACK);
    int knob = bar_w * m->volume / 100;
    fill_rect(bar_x0, bar_y, knob, 2, COL_LABEL);
    fill_circle(bar_x0 + knob, bar_y, 4, COL_LABEL);

    const char *state;
    uint16_t col;
    switch (m->playback) {
    case PB_PLAYING:    state = "PLAYING";    col = COL_OK;    break;
    case PB_BUFFERING:  state = "BUFFERING";  col = COL_LABEL; break;
    case PB_CONNECTING: state = "CONNECTING"; col = COL_WARN;  break;
    case PB_ERROR:      state = "ERROR";      col = COL_ERR;   break;
    default:            state = "STOPPED";    col = COL_MUTED; break;
    }
    draw_text(bar_x0, SLIDER_Y + 12, state, 1, col);
    char right[20];
    if (m->playback == PB_BUFFERING || m->playback == PB_CONNECTING) {
        snprintf(right, sizeof(right), "BUF %u%%", (unsigned)m->buffer_pct);
    } else {
        snprintf(right, sizeof(right), "VOL %u%%", (unsigned)m->volume);
    }
    draw_text(bar_x1 - text_width(right, 1), SLIDER_Y + 12, right, 1, COL_MUTED);
}

/* ---- 5. bottom transport bar ----------------------------------------------- */
static void paint_bottom(const ui_model_t *m)
{
    const int cy = BOTTOM_Y + 19;
    char s[16];
    snprintf(s, sizeof(s), "%d/%u", m->station_index + 1, (unsigned)station_list_count());
    draw_text(30 - text_width(s, 1) / 2, cy - 3, s, 1, COL_TEXT);

    /* previous */
    fill_circle(73, cy, 12, COL_BTN);
    fill_rect(69, cy - 4, 1, 9, COL_TEXT);
    draw_line(71, cy, 77, cy - 4, COL_TEXT);
    draw_line(71, cy, 77, cy + 4, COL_TEXT);
    draw_line(77, cy - 4, 77, cy + 4, COL_TEXT);

    /* play / pause */
    fill_circle(120, cy, 18, COL_LABEL_RING);
    fill_circle(120, cy, 17, COL_LABEL);
    if (m->playback == PB_PLAYING) {
        fill_rect(115, cy - 5, 3, 11, COL_WHITE);
        fill_rect(122, cy - 5, 3, 11, COL_WHITE);
    } else {
        for (int dx = 0; dx < 9; dx++) {
            int half = (8 - dx) / 2;
            fill_rect(117 + dx, cy - half, 1, half * 2 + 1, COL_WHITE);
        }
    }

    /* next */
    fill_circle(167, cy, 12, COL_BTN);
    draw_line(163, cy - 4, 163, cy + 4, COL_TEXT);
    draw_line(163, cy - 4, 169, cy, COL_TEXT);
    draw_line(163, cy + 4, 169, cy, COL_TEXT);
    fill_rect(171, cy - 4, 1, 9, COL_TEXT);

    if (m->wifi_connected) {
        snprintf(s, sizeof(s), "%ddBm", m->rssi);
    } else {
        snprintf(s, sizeof(s), "--dBm");
    }
    draw_text(210 - text_width(s, 1) / 2, cy - 3, s, 1, COL_MUTED);
}

/* ---- model snapshot --------------------------------------------------------- */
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
    memcpy(m->title, st.stream_title, sizeof(m->title));
    m->playback = st.playback;
    memcpy(m->error, st.error, sizeof(m->error));
    m->rate = st.sample_rate;
    m->kbps = st.bitrate_kbps;
    m->volume = st.volume;
    size_t cap = stream_manager_capacity();
    m->buffer_pct = cap ? (uint8_t)(stream_manager_bytes_available() * 100 / cap) : 0;
    m->station_index = st.station_index;
    m->rssi = wifi_manager_get_rssi();
}

static void ui_task(void *arg)
{
    (void)arg;
    static ui_model_t cur, last;        /* static: keep them off the 3 KB task stack */
    memset(&cur, 0, sizeof(cur));
    model_capture(&cur);
    render_region(0, TOP_Y, TFT_W, TOP_H, COL_BG, paint_top, &cur);
    render_region(VINYL_X, VINYL_Y, VINYL_W, VINYL_H, COL_BG, paint_vinyl, &cur);
    /* cream margins left/right of the record area */
    render_region(0, VINYL_Y, VINYL_X, VINYL_H, COL_BG, paint_top, &cur);               /* paint_top draws nothing here */
    render_region(VINYL_X + VINYL_W, VINYL_Y, TFT_W - VINYL_X - VINYL_W, VINYL_H, COL_BG, paint_top, &cur);
    render_region(0, TITLE_Y, TFT_W, TITLE_H, COL_BG, paint_title, &cur);
    render_region(0, SLIDER_Y, TFT_W, SLIDER_H, COL_BG, paint_slider, &cur);
    render_region(0, BOTTOM_Y, TFT_W, BOTTOM_H, COL_BG, paint_bottom, &cur);
    last = cur;
    ESP_LOGI(TAG, "first frame drawn");

    int64_t marquee_pause_until = 0;
    for (;;) {
        bool playing = (cur.playback == PB_PLAYING);
        vTaskDelay(pdMS_TO_TICKS(playing ? FRAME_MS_PLAY : FRAME_MS_IDLE));
        int disc = cur.disc_deg;
        int marquee = cur.marquee_px;
        model_capture(&cur);
        cur.disc_deg = disc;
        cur.marquee_px = marquee;
        playing = (cur.playback == PB_PLAYING);

        if (strcmp(cur.ip, last.ip) || cur.wifi_connected != last.wifi_connected ||
            cur.ap_active != last.ap_active || cur.knob_mode != last.knob_mode || cur.mono != last.mono) {
            render_region(0, TOP_Y, TFT_W, TOP_H, COL_BG, paint_top, &cur);
        }

        /* disc: spin while playing, redraw once (arm lifted) when playback stops */
        if (playing) {
            cur.disc_deg = (cur.disc_deg + DISC_STEP_DEG) % 360;
            render_region(VINYL_X, VINYL_Y, VINYL_W, VINYL_H, COL_BG, paint_vinyl, &cur);
        } else if (last.playback == PB_PLAYING) {
            render_region(VINYL_X, VINYL_Y, VINYL_W, VINYL_H, COL_BG, paint_vinyl, &cur);
        }

        bool title_changed = strcmp(cur.title, last.title) || strcmp(cur.station, last.station) ||
                             cur.playback != last.playback;
        if (title_changed) {
            cur.marquee_px = 0;
            marquee_pause_until = esp_timer_get_time() + (int64_t)MARQUEE_PAUSE_MS * 1000;
            render_region(0, TITLE_Y, TFT_W, TITLE_H, COL_BG, paint_title, &cur);
        } else if (s_song_px > TFT_W - 24 && esp_timer_get_time() > marquee_pause_until) {
            cur.marquee_px += MARQUEE_PX;
            if (cur.marquee_px >= s_song_px + 48) {
                cur.marquee_px = 0;
                marquee_pause_until = esp_timer_get_time() + (int64_t)MARQUEE_PAUSE_MS * 1000;
            }
            render_region(0, TITLE_Y, TFT_W, TITLE_H, COL_BG, paint_title, &cur);
        }

        if (cur.playback != last.playback || cur.volume != last.volume ||
            ((cur.playback == PB_BUFFERING || cur.playback == PB_CONNECTING) && cur.buffer_pct != last.buffer_pct)) {
            render_region(0, SLIDER_Y, TFT_W, SLIDER_H, COL_BG, paint_slider, &cur);
        }
        if (cur.playback != last.playback || cur.station_index != last.station_index ||
            cur.rssi / 5 != last.rssi / 5 || cur.wifi_connected != last.wifi_connected) {
            render_region(0, BOTTOM_Y, TFT_W, BOTTOM_H, COL_BG, paint_bottom, &cur);
        }
        last = cur;
    }
}

/* ---- init -------------------------------------------------------------------- */
esp_err_t ui_display_init(void)
{
    s_dma_done = xSemaphoreCreateBinaryStatic(&s_dma_done_buf);
    if (s_dma_done == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = ESP_OK;
#if APP_TFT_BLK_GPIO >= 0
    gpio_reset_pin(APP_TFT_BLK_GPIO);
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << APP_TFT_BLK_GPIO),
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level(APP_TFT_BLK_GPIO, 0);
#endif

    spi_bus_config_t bus = {
        .mosi_io_num = APP_TFT_SDA_GPIO,
        .miso_io_num = -1,
        .sclk_io_num = APP_TFT_SCL_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SURF_PIXELS * (int)sizeof(uint16_t),
    };
    err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize: %s", esp_err_to_name(err));
        return err;
    }

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = APP_TFT_CS_GPIO,
        .dc_gpio_num = APP_TFT_DC_GPIO,
        .spi_mode = 0,
        .pclk_hz = APP_TFT_SPI_HZ,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_color_done,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &s_io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_io_spi: %s", esp_err_to_name(err));
        return err;
    }

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = APP_TFT_RST_GPIO,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_st7789(s_io, &panel_cfg, &s_panel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_st7789: %s", esp_err_to_name(err));
        return err;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, APP_TFT_INVERT_COLORS), TAG, "invert");
    /* Orientation (MADCTL MV/MX/MY + window offset for the 240x320 controller) */
#if APP_TFT_ROTATION == 90
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, true), TAG, "swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, true, false), TAG, "mirror");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, 0, 0), TAG, "gap");
#elif APP_TFT_ROTATION == 180
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, false), TAG, "swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, true, true), TAG, "mirror");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, 0, 80), TAG, "gap");
#elif APP_TFT_ROTATION == 270
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, true), TAG, "swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, false, true), TAG, "mirror");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, 80, 0), TAG, "gap");
#else
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, false), TAG, "swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, false, false), TAG, "mirror");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, 0, 0), TAG, "gap");
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "disp on");

    /* Clear to the cream background while the backlight is still off, then light it. */
    for (int y = 0; y < TFT_H; y += SURF_PIXELS / TFT_W) {
        surface_begin(0, y, TFT_W, SURF_PIXELS / TFT_W, COL_BG);
        surface_flush();
    }
#if APP_TFT_BLK_GPIO >= 0
    gpio_set_level(APP_TFT_BLK_GPIO, 1);
#endif

    if (xTaskCreate(ui_task, "tft_ui", APP_TASK_STACK_TFT, NULL, APP_TASK_PRIO_TFT, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "ST7789 vinyl UI: SCL=%d SDA=%d DC=%d RST=%d BLK=%d CS=%d, %u MHz, rotation %d, %u B strip, %d FPS",
             APP_TFT_SCL_GPIO, APP_TFT_SDA_GPIO, APP_TFT_DC_GPIO, APP_TFT_RST_GPIO, APP_TFT_BLK_GPIO,
             APP_TFT_CS_GPIO, (unsigned)(APP_TFT_SPI_HZ / 1000000), APP_TFT_ROTATION, (unsigned)sizeof(s_buf),
             1000 / FRAME_MS_PLAY);
    return ESP_OK;
}
