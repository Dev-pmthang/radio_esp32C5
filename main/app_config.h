/*
 * app_config.h - compile-time configuration for ESP32-C5 CYBER WEB RADIO.
 *
 * All pin numbers, buffer sizes, task priorities and timing constants live here
 * so every module shares one source of truth.
 */
#pragma once

#include <stdint.h>
#include "driver/gpio.h"

/* ---------------------------------------------------------------------------
 * Hardware pins (see README "PHAN A" for the ESP32-C5 pin validation)
 * ------------------------------------------------------------------------- */
#define APP_I2S_BCK_GPIO        GPIO_NUM_4   /* PCM5102 BCK  (MTCK pad)      */
#define APP_I2S_WS_GPIO         GPIO_NUM_5   /* PCM5102 LRCK (MTDO pad)      */
#define APP_I2S_DOUT_GPIO       GPIO_NUM_24  /* PCM5102 DIN                  */
#define APP_DAC_XSMT_GPIO       GPIO_NUM_23  /* PCM5102 XSMT: LOW = mute     */

/* PAM8610 supply switch: GPIO -> 4.7k -> MMBT2222A base (10k B-E), collector
 * pulls the APM4015P gate through 4.7k (10k G-S). HIGH = amplifier powered.
 * Plain integer so it can be tested with #if; -1 = switch not fitted. */
#define APP_AMP_EN_GPIO         25

#define APP_RGB_LED_GPIO        GPIO_NUM_27  /* DevKitC-1 on-board WS2812   */

/* 1.54" ST7789 240x240 SPI display. These are the only header pins left on the
 * DevKitC-1 after encoder, I2S, XSMT, LED, UART0, USB-JTAG and the strapping
 * pins (7/25/26/28) are excluded. CS: tie the module's CS to GND (-1 here) or
 * use GPIO25 if the module insists on a CS line. */
/* Display selection: 0 = none, 1 = ST7789 TFT (vinyl UI), 2 = Waveshare 1.54" e-Paper */
#define APP_DISPLAY_NONE        0
#define APP_DISPLAY_TFT         1
#define APP_DISPLAY_EPAPER      2
#define APP_DISPLAY_TYPE        APP_DISPLAY_EPAPER
#define APP_TFT_ENABLE          (APP_DISPLAY_TYPE == APP_DISPLAY_TFT)

/* Waveshare 1.54" e-Paper V2 (SSD1681) on SPI2, all signals on the left header.
 * The TFT pins below overlap DAC (23/24) and encoder (0): rewire before using the TFT. */
#define APP_EPD_DIN_GPIO        GPIO_NUM_8
#define APP_EPD_CLK_GPIO        GPIO_NUM_10
#define APP_EPD_CS_GPIO         GPIO_NUM_7
#define APP_EPD_DC_GPIO         GPIO_NUM_9
#define APP_EPD_RST_GPIO        GPIO_NUM_6
#define APP_EPD_BUSY_GPIO       GPIO_NUM_1
#define APP_EPD_SPI_HZ          (4 * 1000 * 1000)
#define APP_EPD_ROTATION        0            /* default 0/90/180/270; changeable on the dashboard, saved in NVS */
#define APP_EPD_REFRESH_MS      250          /* state poll period */
#define APP_EPD_MIN_UPDATE_MS   800          /* debounce rapid knob changes before a partial refresh */
#define APP_EPD_FULL_EVERY_N    20           /* full (flashing) refresh after this many partials */
#define APP_TASK_PRIO_EPD       3
#define APP_TASK_STACK_EPD      4096
#define APP_TFT_SCL_GPIO        GPIO_NUM_10  /* SCL / SCLK                   */
#define APP_TFT_SDA_GPIO        GPIO_NUM_8   /* SDA / MOSI                   */
#define APP_TFT_DC_GPIO         GPIO_NUM_23  /* DC                           */
#define APP_TFT_RST_GPIO        GPIO_NUM_24  /* RES                          */
#define APP_TFT_BLK_GPIO        GPIO_NUM_0   /* BLK backlight, HIGH = on; -1 = BLK tied to 3V3 */
#define APP_TFT_CS_GPIO         GPIO_NUM_26  /* module CS; -1 = CS tied to GND. GPIO26 is a boot-mode strapping pin: the panel's CS input must float at reset (no pull-up) */
#define APP_TFT_SPI_HZ          (26 * 1000 * 1000)   /* GPIO-matrix routed: keep <= 26.7 MHz */
#define APP_TFT_INVERT_COLORS   true         /* IPS 1.54" panels need INVON  */
/* Rotation in degrees clockwise: 0, 90, 180, 270. The ST7789 is really a
 * 240x320 controller, so 180/270 need the 80-line gap applied automatically. */
#define APP_TFT_ROTATION        90
#define APP_TFT_REFRESH_MS      200          /* state poll / level meter period */
#define APP_TASK_PRIO_TFT       3            /* below httpd (4) and stream (5) */
#define APP_TASK_STACK_TFT      3072
#define APP_TFT_STRIP_ROWS      8            /* shared DMA strip: 240 x 8 x 2 = 3840 B */
#define APP_TFT_SELFTEST_MS     400          /* red/green/blue fill at boot, 0 = off */

#define APP_ENC_CLK_GPIO        GPIO_NUM_0   /* KY-040 CLK (A)               */
#define APP_ENC_DT_GPIO         GPIO_NUM_2   /* KY-040 DT  (B) - MTMS pad    */
#define APP_ENC_SW_GPIO         GPIO_NUM_3   /* KY-040 SW  (push) - MTDI pad */

/* ---------------------------------------------------------------------------
 * Audio pipeline
 * ------------------------------------------------------------------------- */
/* Ring buffer between network and decoder. With PSRAM the ring lives there;
 * without it the firmware falls back to a small ring in internal SRAM, where
 * Wi-Fi 6 + TLS + task stacks leave no room for more than ~24 KB.
 * A live stream arrives in real time, so the ring only holds what was
 * pre-buffered (plus the server's connect burst): the pre-buffer thresholds,
 * not the ring size, decide how long a network stall can be bridged. */
#define APP_STREAM_BUFFER_PSRAM     (512 * 1024)  /* 32 s @128k                 */
#define APP_PREBUFFER_PSRAM         (32 * 1024)   /* first start: 2 s @128k     */
#define APP_PREBUFFER_MAX_PSRAM     (160 * 1024)  /* after underruns: 10 s @128k */
#define APP_PREBUFFER_STEP_PSRAM    (32 * 1024)   /* raise per underrun         */
#define APP_PREBUFFER_TIMEOUT_PSRAM 15000         /* ms; 160 KB takes 10 s in real time */

#define APP_STREAM_BUFFER_SIZE      (24 * 1024)   /* no PSRAM: 1.5 s @128k      */
#define APP_PREBUFFER_BYTES         (12 * 1024)   /* first start: 0.75 s @128k   */
#define APP_PREBUFFER_MAX_BYTES     (20 * 1024)   /* after underruns (ring is 24K) */
#define APP_PREBUFFER_STEP_BYTES    (4 * 1024)    /* raise per underrun (hysteresis) */
#define APP_PREBUFFER_TIMEOUT_MS    8000          /* never wait forever         */
#define APP_UNDERRUN_TIMEOUT_MS     400           /* no data -> mute/rebuffer   */
#define APP_MP3_INPUT_BUF_SIZE      8192          /* decoder staging buffer     */
#define APP_MP3_INPUT_LOW_WATER     5120          /* refill below this (> DECODE_MIN) */
#define APP_MP3_MAX_FRAME_BYTES     2304          /* > MAINBUF_SIZE (1940) of libhelix */
/* Never call the decoder with fewer bytes than two maximum frames: it needs
 * the whole frame (plus bit reservoir data) to be present. */
#define APP_MP3_DECODE_MIN_BYTES    (2 * APP_MP3_MAX_FRAME_BYTES + 32)

#define APP_AUDIO_DEFAULT_RATE      44100
#define APP_AUDIO_VOLUME_RAMP_MS    30            /* gain ramp time             */
#define APP_AUDIO_FADE_OUT_MS       20            /* ramp before hardware mute  */
#define APP_AUDIO_SILENCE_PRE_MS    20            /* zeros before XSMT high     */
#define APP_AUDIO_DC_BLOCK          1             /* 1 = enable DC blocker      */

#define APP_I2S_DMA_DESC_NUM        6
#define APP_I2S_DMA_FRAME_NUM       240           /* 240 frames * 4 B = 960 B   */
#define APP_I2S_WRITE_TIMEOUT_MS    300

#define APP_VOLUME_DEFAULT          40            /* percent                    */
#define APP_VOLUME_STEP             5             /* per encoder detent (20 detents = full range) */

/* ---------------------------------------------------------------------------
 * HTTP stream client
 * ------------------------------------------------------------------------- */
#define APP_HTTP_TIMEOUT_MS         2000          /* socket read timeout while streaming */
#define APP_HTTP_CONNECT_TIMEOUT_MS 5000          /* DNS/TCP/TLS per step: measured 2 s fails on a congested link */
#define APP_HTTP_RX_CHUNK           2048          /* bytes per read call        */
#define APP_HTTP_RX_BUFFER          2048          /* esp_http_client buffer     */
#define APP_HTTP_TX_BUFFER          1024
#define APP_HTTP_MAX_REDIRECTS      5
#define APP_HTTP_BACKOFF_MIN_MS     300           /* live radio: retry quickly   */
#define APP_HTTP_BACKOFF_FAST_RETRIES 3           /* this many quick retries before doubling */
#define APP_HTTP_BACKOFF_MAX_MS     30000
#define APP_HTTP_FIRST_RETRY_MS     100           /* server closed a working stream: retry at once */
#define APP_HTTP_IDLE_LIMIT_MS      5000          /* no bytes -> reconnect      */
#define APP_HTTP_USER_AGENT         "ESP32-C5-CyberRadio/1.0"
#define APP_ICY_META_MAX            (16 * 255)    /* ICY metadata block max     */
#define APP_STREAM_URL_MAX          256

/* ---------------------------------------------------------------------------
 * Tasks (single core, FreeRTOS). Wi-Fi task runs at 23, tcpip at 18.
 * ------------------------------------------------------------------------- */
#define APP_TASK_PRIO_DECODER       8
#define APP_TASK_STACK_DECODER      8192          /* libhelix: ~3 KB stack, state on heap */
#define APP_TASK_PRIO_ENCODER       7
#define APP_TASK_STACK_ENCODER      3584          /* measured HWM 772 B free at 2560 with long-press logging */
#define APP_TASK_PRIO_CMD           6
#define APP_TASK_STACK_CMD          3584          /* NVS writes need ~2 KB      */
#define APP_TASK_PRIO_STREAM        5
#define APP_TASK_STACK_STREAM       12288         /* TLS handshake runs here    */
#define APP_HTTPD_PRIO              4
#define APP_HTTPD_STACK             6144          /* cJSON status ~2 KB         */
#define APP_HTTPD_MAX_SOCKETS       2
#define APP_TASK_STACK_MONITOR      3072

#define APP_CMD_QUEUE_LEN           8
#define APP_PIPELINE_STOP_TIMEOUT_MS 4000         /* wait for tasks to idle     */

/* ---------------------------------------------------------------------------
 * Rotary encoder
 * ------------------------------------------------------------------------- */
#define APP_ENC_DEBOUNCE_US         4000          /* 4 ms between detents       */
#define APP_ENC_BTN_DEBOUNCE_US     250000        /* 250 ms between presses     */
#define APP_ENC_RAW_QUEUE_LEN       32
#define APP_ENC_INVERT_DIR          0             /* 1 if clockwise lowers volume */
#define APP_ENC_RESYNC_MS           500           /* re-read volume after idle  */
/* Knob modes: press toggles. Mode 1 = rotate changes volume, mode 2 = rotate
 * changes station. Station detents are coalesced and applied once the knob
 * has been still for APP_ENC_STATION_SETTLE_MS (as in the S3 reference). */
#define APP_ENC_MODE_DEFAULT        0             /* 0 = volume, 1 = station    */
#define APP_ENC_STATION_SETTLE_MS   300

/* ---------------------------------------------------------------------------
 * RGB status LED colours (0..255, scaled by brightness)
 * ------------------------------------------------------------------------- */
#define APP_RGB_LED_BRIGHTNESS      40            /* 0..255, WS2812 is very bright */
#define APP_RGB_VOLUME_R            0             /* knob mode VOLUME: cyan     */
#define APP_RGB_VOLUME_G            200
#define APP_RGB_VOLUME_B            255
#define APP_RGB_STATION_R           255           /* knob mode STATION: orange  */
#define APP_RGB_STATION_G           90
#define APP_RGB_STATION_B           0
#define APP_RGB_AP_R                200           /* local / SoftAP portal: magenta blink */
#define APP_RGB_AP_G                0
#define APP_RGB_AP_B                200
#define APP_RGB_CONNECTING_R        255           /* STA connecting: yellow blink */
#define APP_RGB_CONNECTING_G        180
#define APP_RGB_CONNECTING_B        0
#define APP_RGB_HOLD_R              255           /* knob held >= 1 s: red      */
#define APP_RGB_HOLD_G              0
#define APP_RGB_HOLD_B              0
#define APP_RGB_SLEEP_R             0             /* knob held >= 5 s: blue     */
#define APP_RGB_SLEEP_G             0
#define APP_RGB_SLEEP_B             255
#define APP_RGB_TICK_MS             250           /* LED state machine period   */
#define APP_RGB_BLINK_SLOW_TICKS    3             /* 750 ms on / 750 ms off     */
#define APP_RGB_BLINK_FAST_TICKS    1             /* 250 ms on / 250 ms off     */

/* Knob hold. Released between APP_ENC_SLEEP_MS and APP_ENC_LONGPRESS_MS: deep
 * sleep (blue LED = release now to sleep). Held for APP_ENC_LONGPRESS_MS:
 * clears the Wi-Fi credentials and restarts into the SoftAP portal. Red LED
 * from APP_ENC_LONGPRESS_WARN_MS shows that the hold is being counted. */
#define APP_ENC_LONGPRESS_WARN_MS   1000
#define APP_ENC_SLEEP_MS            5000
#define APP_ENC_LONGPRESS_MS        10000
#define APP_SLEEP_EPD_TIMEOUT_MS    12000         /* running refresh + full sleep frame */

/* ---------------------------------------------------------------------------
 * Output mix. The user drives ONE speaker from the PAM8610 right channel, so
 * the default is a mono downmix (L+R)/2 on both channels: nothing from the
 * left channel is lost and the level is halved before summing (no clipping).
 * Runtime toggle: POST /api/mono, persisted in NVS.
 * ------------------------------------------------------------------------- */
#define APP_AUDIO_MONO_DEFAULT      1

/* ---------------------------------------------------------------------------
 * Wi-Fi
 * ------------------------------------------------------------------------- */
#define APP_WIFI_NVS_NAMESPACE      "wifi_cfg"
#define APP_WIFI_MAX_RETRY          5
#define APP_WIFI_AP_SSID            "ESP32-C5-Radio"
#define APP_WIFI_AP_PASSWORD        "12345678"  /* >= 8 chars => WPA2, "" => open */
#define APP_WIFI_AP_CHANNEL         1
#define APP_WIFI_AP_MAX_CONN        2
#define APP_WIFI_STA_RETRY_PERIOD_MS 30000        /* background retry in AP mode */
/* Compile-time STA credentials, used only while NVS (wifi_cfg) is empty.
 * Fill in the password below, build and flash; credentials saved later via
 * the web UI (POST /api/wifi) take precedence. Leave SSID "" to disable. */
#define APP_WIFI_STA_DEFAULT_SSID     ""           /* "" = configure through the captive portal */
#define APP_WIFI_STA_DEFAULT_PASSWORD ""
/* Captive portal (WiFiManager style): DNS hijack + redirect while the AP is up. */
#define APP_CAPTIVE_PORTAL_URL      "http://192.168.4.1/"
#define APP_CAPTIVE_DNS_PRIO        3
#define APP_CAPTIVE_DNS_STACK       3072
#define APP_WIFI_SCAN_MAX_RECORDS   20
/* Per-channel scan times, used by the web scan and by every connect. Most 5 GHz
 * channels (DFS) may only be scanned passively; the IDF default of 360 ms each
 * made a full sweep take 12.9 s. APs beacon every ~102 ms, so 120 ms hears one. */
#define APP_WIFI_SCAN_TIME_MIN_MS   40             /* active scan, nothing heard */
#define APP_WIFI_SCAN_TIME_MAX_MS   100            /* active scan, upper limit */
#define APP_WIFI_SCAN_PASSIVE_MS    120
#define APP_WIFI_AP_STOP_WHEN_CONNECTED 1         /* leave APSTA once STA has IP */

/* ---------------------------------------------------------------------------
 * Settings persistence
 * ------------------------------------------------------------------------- */
#define APP_SETTINGS_NVS_NAMESPACE  "app_cfg"
#define APP_SETTINGS_SAVE_DELAY_MS  2000
#define APP_AUTOPLAY_ON_CONNECT     1

/* ---------------------------------------------------------------------------
 * Monitoring
 * ------------------------------------------------------------------------- */
#define APP_MONITOR_PERIOD_MS       10000
