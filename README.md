# ESP32-C5 Web Radio

Internet radio MP3 (HTTP/HTTPS) trên **ESP32-C5**, ESP-IDF **v5.5.6**, FreeRTOS, DAC **PCM5102** qua I2S,
núm xoay **KY-040**, màn hình **ST7789 1.54"** giao diện đĩa than, LED RGB trạng thái, dashboard web, cấu hình
Wi-Fi bằng captive portal, cập nhật firmware **OTA** qua web.

## 0. Tổng quan cho team

### 0.1 Phần cứng (ESP32-C5-DevKitC-1, board thực tế đã chạy)

| Khối | Chân ESP32-C5 | Ghi chú |
|---|---|---|
| PCM5102 BCK / LRCK / DIN | GPIO 4 / 5 / 24 | I2S std, 16-bit stereo, SCK của DAC nối GND |
| PCM5102 XSMT | GPIO 23 | LOW = mute; firmware mute khi boot, đổi đài, underrun, stop, volume 0 |
| KY-040 CLK / DT / SW | GPIO 0 / 2 / 3 | pull-up nội; nhấn ngắn đổi mode VOLUME↔STATION, giữ 5 s rồi thả = ngủ sâu (nhấn để thức), giữ 10 s xoá Wi-Fi |
| ST7789 SCL / SDA / DC / RES / BLK / CS | GPIO 10 / 8 / 23 / 24 / 0 / 26 | SPI2 26 MHz, xoay 90° (cấu hình cũ, trùng chân DAC 23/24 và encoder 0: phải đổi chân trước khi bật lại) |
| LED RGB WS2812 (on-board) | GPIO 27 | tím nháy = SoftAP, vàng nháy = đang nối, cyan/cam = mode núm |
| Loa | PAM8610 kênh R | firmware mặc định mono downmix (L+R)/2 |
| Công tắc nguồn PAM8610 (`APP_AMP_EN_GPIO`) | GPIO 25 | HIGH = cấp 12 V. GPIO25 → 4.7k → B MMBT2222A (10k B-E), C → 4.7k → G APM4015P (10k G-S), S = +12 V, D = `12V` PAM8610. Bật sau khi I2S sẵn sàng, tắt trước khi ngủ sâu; đặt -1 nếu không lắp |

### 0.1b Màn hình hiện tại: Waveshare 1.54" e-Paper (200×200, V2) - sơ đồ chân

Chọn màn hình bằng `APP_DISPLAY_TYPE` trong `main/app_config.h`: `APP_DISPLAY_EPAPER` (mặc định hiện tại),
`APP_DISPLAY_TFT` (ST7789, UI đĩa than, bảng chân ở A.3b) hoặc `APP_DISPLAY_NONE`. E-paper dùng lại đúng
bus SPI2 của ST7789; panel không có đèn nền nên không cần chân BLK; BUSY dùng GPIO1 (input). Không đủ chân để chạy
đồng thời cả hai màn hình.

| e-Paper (8 chân JST PH2.0) | Chức năng (theo Waveshare) | ESP32-C5 |
|---|---|---|
| VCC | 3.3 V / 5 V (module có dịch mức) | **3V3** |
| GND | Ground | **GND** |
| DIN | SPI MOSI | **GPIO8** |
| CLK | SPI SCK | **GPIO10** |
| CS | chip select, active LOW | **GPIO7** |
| DC | data/command (HIGH = data) | **GPIO9** |
| RST | reset, active LOW | **GPIO6** |
| BUSY | output báo bận, active HIGH | **GPIO1** (input, pull-down) |

Driver tự viết trong `main/ui_epaper.c` (lệnh SSD1681 theo mã mẫu Waveshare V2, SPI mode 0 @ 4 MHz, frame
buffer 1 bpp 5000 B tĩnh, font 5×7, logo đài 56×56 1-bit trong `main/station_logos.h`). Giao diện
**Audio Card** giống repo `ESP32S3-Radio-Eink`:

- Thanh trên: chấm Wi-Fi + IP (hoặc `AP 192.168.4.1`), biểu tượng pin + % (pin **giả lập** 92 % → giảm 1 %/30 s,
  nạp lại ở 15 %, giống repo gốc; thay bằng ADC/fuel-gauge khi có phần cứng).
- Khối trên: logo đài bo góc bên trái; bên phải là thể loại, `#n/N` và tên đài cỡ lớn (tự xuống 2 dòng).
- Thẻ player bo góc: `Playing . 44100Hz . 128k`, tên bài (tách "Artist - Song"), huy hiệu tròn `VOL`/`STA`
  theo chế độ núm, nút `|<  ● >|` (play/pause theo trạng thái), loa, `vol%`, thanh volume và RSSI `-xxdB`.

**Xoay màn hình 0/90/180/270°**: mặc định `APP_EPD_ROTATION` (0) trong `app_config.h`; đổi tức thì trên
dashboard (ô "Screen") hoặc `POST /api/display {"rotation": 90}`, lưu NVS (`app_cfg/disp_rot`), đổi góc sẽ
full refresh. Chính sách làm tươi: task `epd_ui` (prio 3, stack 4 KB) đọc trạng thái mỗi 250 ms, gộp thay
đổi trong 800 ms rồi partial refresh (~0.3 s, không nháy); full refresh (nháy ~1.5 s) sau 20 partial để
xoá bóng mờ. Đo trên board: khung đầu 1.5 s sau init, `epd_ui` 0 % CPU, stack HWM 1.9 KB, heap trống ~61 KB.
BUSY có pull-down nội nên nếu quên dây BUSY driver không treo (chỉ vẽ sai thời điểm).

### 0.2 Kiến trúc phần mềm (1 core, FreeRTOS)

```
 http_stream (prio 5) ──ring 512 KB PSRAM──> audio_decoder (prio 8, libhelix) ──I2S DMA──> PCM5102
        ▲                                     ▲
   command manager (prio 6) <── queue <── web (httpd prio 4) | encoder (prio 7) | wifi events
   tft_ui (prio 3) & status LED chỉ đọc trạng thái, không chạm audio
```

| Module (`main/`) | Vai trò |
|---|---|
| `stream_manager.c` | esp_http_client, redirect, ICY metadata, reconnect nhanh, ring buffer tĩnh |
| `audio_decoder.c` | libhelix MP3 fixed-point, volume Q15 + ramp, mono downmix, pre-buffer thích nghi, zero-pop |
| `audio_player.c` | I2S0 TX, đổi sample rate, XSMT |
| `command_manager.c` | hàng đợi lệnh, state machine, lưu NVS (volume/đài/mono) |
| `wifi_manager.c` + `captive_dns.c` | STA/APSTA, portal cấu hình, quét mạng, band 2.4/5 GHz |
| `web_server.c` + `web/` | dashboard tối giản, `/api/*`, OTA upload |
| `ota_update.c` | OTA 2 slot + rollback |
| `rotary_encoder.c`, `status_led.c`, `ui_display.c` | núm, LED, màn hình đĩa than |
| `station_list.c` | 19 kênh MP3 tiếng Anh đã probe |

### 0.3 Build / nạp nhanh

```bash
idf.py set-target esp32c5
idf.py build
idf.py -p COM17 flash          # lần đầu (bảng phân vùng OTA)
```

Các lần sau nạp qua OTA, không cần cáp: thẻ **Firmware** trên dashboard hoặc

```bash
curl -X POST --data-binary @build/esp32c5_cyber_radio.bin -H "Content-Type: application/octet-stream" http://<ip-board>/api/ota
```

Thư viện ngoài tải tự động qua IDF Component Manager (`main/idf_component.yml`, phiên bản khoá trong
`dependencies.lock`): `chmorgan/esp-libhelix-mp3` (decoder, giấy phép RealNetworks RPSL/GPL theo upstream
libhelix - kiểm tra trước khi thương mại hoá), `espressif/led_strip` (Apache-2.0).

### 0.4 Những điều đã học trên board thật (đọc trước khi sửa)

1. ESP32-C5 **không có FPU** → minimp3 (float) không đủ nhanh; dùng libhelix.
2. Ứng dụng chỉ có **~320 KB SRAM**; mọi tuỳ chọn IRAM của Wi-Fi/lwIP phải tắt; HTTPS + TFT để lại heap min
   ~28 KB. Không thêm tính năng cấp heap lớn khi đang phát HTTPS.
3. Driver Wi-Fi C5 boot ở band **5G-only** → phải `esp_wifi_set_band_mode(AUTO)` sau `esp_wifi_start()` rồi
   mới cấu hình SoftAP 2.4 GHz.
4. mbedTLS dynamic buffer gây rớt stream HTTPS mỗi ~25 s trên heap phân mảnh → dùng buffer tĩnh.
5. Không mở COM17 bằng công cụ khác trong lúc `idf.py flash`.

Phần còn lại của tài liệu này là nhật ký kỹ thuật chi tiết (kiểm chứng phần cứng, số đo, test case) theo
thứ tự thời gian.

---

> **Trạng thái (2026-11-14):** build pass với ESP-IDF **v5.5.6**, nạp lên ESP32-C5 rev v1.0 qua COM17,
> **phát ổn định** Radio Paradise 128 kbps qua Wi-Fi 5 GHz: decoder libhelix 4-11 % CPU, 0 underrun,
> 0 DMA underrun, ring buffer 99 % đầy, heap free 64-74 KB (min 55 KB) sau 100 s. Những gì đã phải sửa
> so với bản thiết kế ban đầu (xem A.1, A.4, B.6): minimp3 soft-float không đủ nhanh → libhelix; RAM
> 320 KB → tắt IRAM opt, ring 32 KB; driver Wi-Fi C5 khởi động ở band 5G-only → đặt band AUTO trước khi
> cấu hình SoftAP. Các test E.1 còn lại (đổi đài liên tục, phát 8 h, pop/hiss) chưa chạy đủ.

---

## PHẦN A - HARDWARE VALIDATION

### A.1 SoC / ESP-IDF

| Mục | Kết quả kiểm tra | Nguồn |
|---|---|---|
| CPU | RISC-V **RV32IMAC**, single core, tối đa 240 MHz, **không có FPU** (`SOC_CPU_HAS_FPU` không tồn tại trong `Kconfig.soc_caps.in`) | ESP32-C5 datasheet, `components/soc/esp32c5` |
| RAM | 384 KB HP SRAM, 16 KB LP SRAM, 320 KB ROM | datasheet |
| Wi-Fi | 2.4 GHz + 5 GHz, Wi-Fi 6; `SOC_WIFI_SUPPORT_5G=y`; chỉ **một băng tần tại một thời điểm** | soc caps, esp_wifi docs |
| I2S | 1 controller (`SOC_I2S_NUM=1`), HW version 2 | soc caps |
| ESP-IDF | **v5.3 không hỗ trợ silicon sản xuất ESP32-C5** (chỉ preview cho chip mẫu). v5.4 cần `--preview`. **v5.5.x**: `idf.py set-target esp32c5` không cần `--preview`, release notes vẫn ghi "preview support" | docs v5.5 get-started, release notes |
| CPU 240 MHz | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240` là **default** cho C5, chỉ bị ép về 160 MHz khi bật flash encryption | `esp_system/port/soc/esp32c5/Kconfig.cpu` |

**Hệ quả đã đo được trên board:** minimp3 dùng `float` nội bộ; trên C5 (không FPU) decode MP3 128 kbps
44.1 kHz stereo chiếm **67-70 % CPU mà vẫn chậm hơn thời gian thực** (44 DMA underrun/giây, ring buffer
bị rút cạn vì task mạng bị decoder chiếm CPU). Dự án đã **chuyển sang libhelix-mp3** (fixed-point, component
`chmorgan/esp-libhelix-mp3`, có nhánh `__riscv` trong `assembly.h`) - cùng decoder mà thư viện
ESP32-audioI2S dùng trong dự án ESP32-S3 tham chiếu. minimp3 không còn trong cây nguồn.

### A.2 Pin mapping đã kiểm tra

> **Sơ đồ chân hiện hành (2026-12-16) là bảng ở mục 0.1 / 0.1b.** Bảng A.2 và A.3b dưới đây ghi lại cách đi dây
> cũ. Đã đổi: PCM5102 DIN 6→24, XSMT 9→23; KY-040 CLK 1→0; e-Paper CS 26→7, DC 23→9, RST 24→6, BUSY 0→1.

| Chức năng | GPIO | Pad đặc biệt trên ESP32-C5 | Kết luận |
|---|---|---|---|
| PCM5102 BCK | 4 | **MTCK** (JTAG), ADC1_CH3, weak pull-up mặc định | Dùng được. JTAG qua pad bị vô hiệu; mặc định C5 dùng USB-Serial-JTAG (GPIO13/14) nên không xung đột |
| PCM5102 LRCK | 5 | **MTDO** (JTAG), ADC1_CH4 | Dùng được, lưu ý như trên |
| PCM5102 DIN | 6 | ADC1_CH5 | Dùng được |
| PCM5102 XSMT | 9 | PAD_COMP1 (analog comparator) | Dùng được làm GPIO output |
| KY-040 CLK | 1 | XTAL_32K_N, ADC1_CH0 | Dùng được nếu **không** dùng thạch anh 32 kHz ngoài |
| KY-040 DT | 2 | **MTMS** (JTAG) - **strapping pin** (Table 3-1, floating mặc định) | Dùng được: pull-up trên module KY-040 giữ mức HIGH lúc reset; chức năng strapping của MTMS/MTDI chỉ ảnh hưởng timing SDIO slave (không dùng) |
| KY-040 SW | 3 | **MTDI** (JTAG) - **strapping pin** (SDIO sampling edge cùng GPIO25) | Dùng được với cùng lý do. Không nhấn nút khi reset nếu dùng SDIO slave |

**Xung đột đã loại trừ:** UART0 là GPIO11/12, USB-Serial-JTAG GPIO13/14, SPI flash GPIO16-22,
GPIO15 = SPICS1 (PSRAM trên module N8R8), boot strapping GPIO26/27/28, GPIO27 = RGB LED trên DevKitC-1.
Không chân nào trong 1/2/3/4/5/6/9 trùng với các nhóm trên.

**Cần xác minh trên board thật:** board không phải DevKitC-1 có thể nối GPIO1-6 vào mạch khác;
nếu dùng debugger JTAG qua pad (không qua USB) thì GPIO2-5 không khả dụng.

### A.3 PCM5102 (theo datasheet TI PCM5102A)

* SCK = GND → DAC dùng **PLL nội từ BCK**; không cần MCLK → `mclk = I2S_GPIO_UNUSED`.
* Định dạng I2S Philips, 16-bit data, BCK = 32·fs (slot 16 bit). PCM5102 chấp nhận BCK = 32/48/64·fs.
  Nếu muốn 64·fs phải đặt `slot_bit_width = 32` **và** `ws_width = 32` trong slot config.
* fs hỗ trợ 8-384 kHz; firmware giới hạn 16-48 kHz (các sample rate MPEG hợp lệ).
* XSMT: LOW = mute (DAC có soft-mute nội bộ khi XSMT thay đổi), HIGH = unmute.
* Các chân cấu hình trên module PCM5102 (FLT, DEMP, FMT) phải đặt FMT = I2S (LOW), DEMP = LOW.

### A.3b Màn hình 1.54" ST7789 240×240 (SPI) - sơ đồ chân ESP32-C5

Tham chiếu: dự án `Dev-pmthang/esp32wroom_radio` (ESP32-WROOM-32, chân 18/23/4/2/32/5). Trên
ESP32-C5-DevKitC-1, sau khi trừ encoder (1/2/3), I2S (4/5/6), XSMT (9), LED (27), UART0 (11/12),
USB-JTAG (13/14), flash (16-22), GPIO15 (PSRAM) và các strapping pin (7/25/26/28), header còn đúng
5 chân trống: **GPIO 0, 8, 10, 23, 24**.

| ST7789 1.54" | ESP32-WROOM-32 (repo gốc) | **ESP32-C5 (dự án này)** | Ghi chú |
|---|---|---|---|
| SCL (SCLK) | GPIO18 | **GPIO10** | SPI2, 26 MHz qua GPIO matrix |
| SDA (MOSI) | GPIO23 | **GPIO8** | |
| RES (RST) | GPIO4 | **GPIO24** | esp_lcd điều khiển reset |
| DC | GPIO2 | **GPIO23** | |
| BLK | GPIO32 | **GPIO0** | HIGH = sáng; bật sau khung hình đầu |
| CS | GPIO5 / GND | **GPIO26** (`APP_TFT_CS_GPIO`; -1 nếu CS nối GND) | GPIO26 là strapping boot-mode: CS của panel phải để hở lúc reset (đã xác minh board vẫn boot `SPI_FAST_FLASH_BOOT`); GPIO25 là lựa chọn an toàn hơn nếu gặp lỗi boot |
| VCC / GND | 3V3 / GND | 3V3 / GND | |

Mạch DAC PCM5102 và I2S (GPIO4/5/6/9) **giữ nguyên**. **Đã chạy thật (2026-11-16):** module 8 chân, CS trên
GPIO26, đèn nền GPIO0, self-test ba màu rồi giao diện hiển thị đúng. Bài học: với module có chân CS,
để CS = -1 (không lái) thì panel bỏ qua mọi lệnh → đèn nền sáng, màn trắng.

Giao diện TFT "Vinyl Player" (ui_display.c, chuyển thể từ repo tham chiếu): hàng trên IP/Wi-Fi + chế độ
núm/MONO; **đĩa than 148×132 quay khi PLAYING (12,5 FPS, 12°/khung ≈ 25 vòng/phút), đứng yên và tay cần
nâng lên khi dừng/buffering**; tiêu đề bài (scale 2, marquee khi dài) + "đài . nghệ sĩ"; thanh volume + trạng
thái; thanh điều khiển prev/play-pause/next phản ánh trạng thái, số đài n/N, RSSI. Toàn bộ vẽ qua một buffer
DMA 3,8 KB (strip 148×12 cho đĩa, 240×8 cho các vùng khác), LUT sin/cos Q10, không float. Đo được: animation
tốn ~8-10 % CPU (IDLE 88 % → 78 %), heap min 55 KB với đài HTTP, 0 underrun. Hướng màn hình:
`APP_TFT_ROTATION` 0/90/180/270 (đang dùng **90**, đã xác nhận đúng chiều lắp của người dùng); 180/270 tự bù
offset 80 dòng của controller 240×320.

**So sánh với repo tham chiếu (đã đọc toàn bộ `audio_stream.c`, `ui_st7789.c`, `main.c`):**

| Hạng mục | Repo esp32wroom_radio | Dự án này | Kết luận |
|---|---|---|---|
| Decoder MP3 | **Không có** - `decode_compressed_chunk_to_pcm()` ép byte MP3 thành PCM qua lọc thông thấp, phát tone 220 Hz khi offline | libhelix fixed-point, đo 4-11 % CPU | Không có gì để mượn về audio |
| Stream buffer | 16 KB (README ghi 48 KB), pre-buffer 4 KB cố định | 32 KB, pre-buffer 12→28 KB thích nghi | Giữ của ta |
| HTTPS | tắt (`CONFIG_ESP_HTTP_client_ENABLE_HTTPS=n`, sai cả tên symbol) | TLS buffer tĩnh, đã soak | Giữ của ta |
| Mute phần cứng | SD của MAX98357A, không ramp | XSMT + ramp Q15 + zeros DMA | Giữ của ta |
| Hiển thị | esp_lcd ST7789, dirty-rectangle, 1 buffer DMA 19,2 KB, 30 FPS đĩa than, LUT sin/cos | **Mượn ý tưởng**: esp_lcd + strip DMA chung nhưng 7,7 KB (RAM C5 ít), chỉ vẽ vùng đổi, 5 FPS, không animation | Phù hợp single-core 320 KB |
| Task | 2 core (Core 1 audio/UI, Core 0 mạng) | 1 core: decoder 8 > encoder 7 > cmd 6 > stream 5 > httpd 4 > TFT 3 | TFT ở ưu tiên thấp nhất, không ảnh hưởng audio |

### A.4 Yêu cầu không khả thi hoặc đã điều chỉnh

| Yêu cầu gốc | Vấn đề | Phương án trong dự án |
|---|---|---|
| ESP-IDF v5.3 | không hỗ trợ C5 sản xuất | **ESP-IDF v5.5.x** |
| Jazz24 | từ 2026 chỉ phát HLS (`.m3u8`), không có MP3 raw | thay bằng **laut.fm Jazz** (MP3 128 kbps đã probe) |
| Radio Paradise `stream.radioparadise.com` | timeout từ mạng kiểm tra | dùng host **stream-uk1.radioparadise.com** (đã probe); alias chung vẫn hợp lệ |
| "Zero-hiss" bằng firmware | không thể | xem mục B.7 |
| SoftAP kênh 1 cấu hình trước `esp_wifi_start()` | **Đo được trên board:** driver C5 khởi động ở band mode `5G_ONLY` (0x2), `esp_wifi_set_config(AP)` kênh 2.4 GHz trả `ESP_ERR_INVALID_ARG`, AP chạy với SSID mặc định `ESP_xxxxxx` | thứ tự mới: `set_mode` → `start` → `set_band_mode(AUTO)` → `set_config(AP)`; đã xác minh SSID `ESP32-C5-Radio` xuất hiện (WPA2, 2.4 GHz, kênh 1) bằng quét Wi-Fi từ PC |
| Non-blocking tuyệt đối với esp_http_client | API đồng bộ | timeout 2 s + cờ abort kiểm tra sau mỗi chunk (mục B.3) |
| Spectrum FFT 24 cột | không có DSP FFT | **mô phỏng theo mức tín hiệu**, ghi rõ trên UI và trong `/api/status` (`"visualizer":"simulated-level"`) |

---

## PHẦN B - SOFTWARE ARCHITECTURE

### B.1 Sơ đồ task (single core, FreeRTOS)

```
 prio 23  wifi task (IDF)        prio 22  esp_timer      prio 18  tcpip (lwIP)
 ------------------------------------------------------------------------------
 prio 8   audio_decoder_task  <-- stream buffer 64 KB (static) <--  http_stream_task  prio 5
            |  minimp3, volume Q15, DC-block, mute logic            esp_http_client, ICY, backoff
            v
          audio_player (I2S0 TX DMA, XSMT GPIO23)  ---> PCM5102

 prio 7   encoder_task   <-- queue <-- GPIO ISR (GPIO0/2/3)
 prio 6   cmd_mgr        <-- command queue (8) <-- web / encoder / wifi / timer
 prio 4   httpd          esp_http_server (dashboard + /api/*)
 prio 1   monitor        heap, stack HWM, CPU %
```

### B.2 Producer - Consumer

```
 http_stream_task (producer)                 audio_decoder_task (consumer)
 ┌──────────────────────────┐                ┌──────────────────────────────┐
 │ esp_http_client_read 2KB │                │ xStreamBufferReceive -> s_in │
 │ ICY split audio/meta     │ xStreamBuffer  │ (16 KB staging)              │
 │ xStreamBufferSend 100ms  │ ─────────────> │ decode khi >= 4640 B         │
 │ back-pressure khi đầy    │   64 KB        │ pre-buffer 12 KB -> unmute   │
 │ abort flag mỗi chunk     │                │ underrun 400 ms -> mute      │
 └──────────────────────────┘                └──────────────────────────────┘
```

`xStreamBufferReset()` chỉ được gọi khi cả hai task đã báo IDLE (event group), đúng ràng buộc FreeRTOS.

### B.3 Luồng MP3 → PCM5102

1. `esp_http_client_open()` → `fetch_headers()`; 301/302/303/307/308 → `set_redirection()` + mở lại (≤ 5 hop).
   HTTPS xác minh bằng certificate bundle (`esp_crt_bundle_attach`).
2. Header `Icy-MetaData: 1`; `icy-metaint` lấy từ `HTTP_EVENT_ON_HEADER`; state machine tách
   audio / `StreamTitle='…'` → `/api/status.title`.
3. Byte MP3 vào ring 64 KB. Decoder chỉ gọi `mp3dec_decode_frame` khi có ≥ 2 frame tối đa + 32 B
   (minimp3 cần header frame kế tiếp để lock; thiếu dữ liệu nó sẽ coi frame dở là junk).
4. `info.hz`/`channels` thay đổi → mute → `i2s_channel_disable` → `i2s_channel_reconfig_std_clock` →
   preload zeros → `i2s_channel_enable`. Mono được nhân đôi thành stereo trong phần mềm.
5. Volume: gain Q15 = (p²/10000)·32767, ramp 30 ms, nhân `int32`, saturate; DC blocker 1 cực.
6. `i2s_channel_write` (timeout 300 ms) từ **duy nhất** decoder task.

### B.4 Command manager

```
 web handler ─┐  POST (0 wait)        ┌─ CMD_STOP / NEXT / PREV / PLAY  -> xQueueSendToFront
 encoder task ─┼──> command_manager ──┤  CMD_SET_VOLUME -> coalesce 1 pending value
 wifi/timer   ─┘                      └─ others -> xQueueSend
                              cmd_mgr task: pipeline_stop -> reset ring -> pipeline_start
```

* Queue overflow → đếm `dropped_cmds`, trả HTTP 503.
* Dedup theo trạng thái: STOP khi đã dừng, PLAY cùng station, RESUME khi đang chạy → bỏ qua.
* `pipeline_stop`: decoder fade-out + mute trước, rồi stream abort, rồi reset buffer.

### B.5 Phân tích priority

Decoder (8) > encoder (7) > cmd (6) > stream (5) > httpd (4): mỗi request web không thể chiếm CPU
của decoder; stream task chỉ chạy khi decoder đang chờ I2S DMA (write block) hoặc chờ dữ liệu.
Wi-Fi/tcpip của IDF luôn cao hơn nên không bị firmware ứng dụng chặn.

### B.6 Memory budget

**Số liệu đo trên board (IDF v5.5.6, `idf.py size` + log `heap_init`):** HP SRAM cấp cho ứng dụng
chỉ **320 928 B** (phần còn lại của 384 KB dành cho cache/ROM data). Với cấu hình ban đầu
(IRAM opt bật, ring 64 KB): `.iram0.text` 117 884 B, `.data` 16 240 B, `.bss` 129 552 B →
heap lúc boot **122 KB** → Wi-Fi driver không cấp được 16 static RX buffer (`malloc buffer fail`,
`esp_wifi_init: ESP_ERR_NO_MEM`). Biện pháp đã áp dụng:

| Thay đổi | Tiết kiệm (ước tính) |
|---|---|
| `ESP_WIFI_IRAM_OPT`, `ESP_WIFI_RX_IRAM_OPT`, `ESP_WIFI_SLP_IRAM_OPT`, `LWIP_IRAM_OPTIMIZATION` = n | mã Wi-Fi/lwIP về flash, giải phóng phần lớn 118 KB IRAM |
| static RX 16→8, dynamic RX 48→24, dynamic TX 32→16, BA window 16→6 | ~14 KB static + heap động |
| `LWIP_IPV6=n`, `ESP_WIFI_ENTERPRISE_SUPPORT=n` | vài KB .bss + heap |
| TCP WND 23040→11520, SND 11520→5760 | heap lwIP mỗi socket |
| `MBEDTLS_DYNAMIC_BUFFER` + free peer cert / config data | ~20-30 KB khi stream HTTPS |
| Ring buffer 64 KB → **32 KB** | 32 KB .bss |

**Kết quả sau cắt giảm (đo trên board):** `.bss` 90 976 B, heap lúc boot 198 KB, heap free sau khi
Wi-Fi AP + httpd + tất cả task chạy: **87 808 B** (min 82 588 B). Stack HWM còn trống ở trạng thái
rảnh: decoder 24 208 B (chưa decode), stream 11 684 B, cmd 3 160 B, encoder 2 196 B, httpd 5 492 B.
**Đo khi phát thật (libhelix, mono, LED):** đài HTTP (FFH) heap free 59-66 KB, min 52 KB; đài **HTTPS**
(laut.fm Jazz, TLS 1.2 với dynamic buffer) heap free 43-45 KB, **min 33.7 KB**, vẫn 0 underrun và buffer
93 %. TLS tốn ~25 KB so với HTTP. Ngưỡng an toàn còn mỏng: không thêm tính năng cấp heap lớn khi đang
phát HTTPS (ví dụ scan Wi-Fi trả 503 nếu không đủ RAM là chấp nhận được).

**Sau khi thêm màn hình ST7789 (đo 2026-11-16):** với ring 32 KB, phát HTTPS + TFT làm heap min rơi
xuống **6 KB**. Cắt tiếp: ring 32→**24 KB** (1,5 s @128 kbps), strip TFT 240×8 = 3,8 KB, Wi-Fi static RX
8→6, dynamic RX 16→12, TLS out buffer 4→2 KB, httpd 2 socket, stack TFT 3 KB. Kết quả: boot 74 KB,
HTTP 60-63 KB, **HTTPS (WQXR 48 kHz) 32 KB free / min 28 KB**, 0 underrun.

**Từ 2026-12-16:** ring **512 KB trong PSRAM** (`APP_STREAM_BUFFER_PSRAM`), pre-buffer 32 KB khởi đầu, tăng 32 KB mỗi
underrun tới 160 KB, timeout 15 s. Stream live về đúng tốc độ phát nên mức pre-buffer (không phải kích thước ring)
quyết định chịu được mạng ngắt bao lâu. Board không có PSRAM tự dùng cấu hình cũ dưới đây.

Không có PSRAM: Ring 24 KB; pre-buffer 12 KB khởi đầu, tăng 4 KB mỗi underrun tới 20 KB. Muốn trở lại 64 KB
cần PSRAM (module N8R8) với `heap_caps_malloc(MALLOC_CAP_SPIRAM)` cho ring, hoặc bỏ HTTPS.

Ước tính thành phần (so lại với log `heap free` của task monitor):

| Vùng | Kích thước | Loại |
|---|---|---|
| Stream ring buffer | 32 769 B | static .bss (SRAM nội, không cần DMA) |
| Decoder staging + pcm + out | 16 384 + 4 608 + 4 608 B | static .bss |
| `mp3dec_t` | ≈ 6.7 KB | static .bss |
| Decoder stack | 24 576 B | minimp3 đặt `mp3dec_scratch_t` ≈ 16 KB trên stack |
| Stream task stack | 12 288 B | TLS handshake chạy trong task này |
| I2S DMA | 6 × 960 B ≈ 5.8 KB | heap DMA-capable (driver cấp) |
| TLS session (HTTPS) | 35-50 KB | heap, chỉ khi stream HTTPS |
| Wi-Fi + lwIP | ≈ 60-90 KB | heap (buffer theo sdkconfig) |
| httpd + cJSON | ≈ 10-15 KB | heap |

Không cấp phát heap trong vòng lặp audio. Không giả định SRAM toàn bộ là DMA-capable: chỉ driver
I2S cấp vùng DMA. PSRAM (nếu có trên N8R8) **không** được dùng.

### B.7 Zero-pop / anti-hiss

Trình tự implemented: boot → XSMT LOW đầu `app_main` → I2S preload zeros (channel disabled) →
khi đủ 12 KB: enable, ghi 20 ms zeros, **XSMT HIGH**, ramp gain 0→target 30 ms.
STOP: ramp → 0 trong ~20 ms (decode thêm ≤ 3 frame nếu có), 10 ms zeros, XSMT LOW, 20 ms zeros,
`i2s_channel_disable`. Không có `i2s_channel_write` nào sau disable. Underrun / volume 0 / lỗi: XSMT LOW.
`auto_clear = true` để DMA phát zeros nếu driver bị đói dữ liệu; `on_send_q_ovf` đếm sự kiện này.

**Không thể cam kết zero-hiss bằng phần mềm.** Hiss còn lại đến từ: nguồn 3.3 V nhiễu (dùng LDO riêng
cho PCM5102, tách khỏi 3.3 V của ESP32), nối đất kiểu sao, không chạy BCK/DIN song song đường analog,
amplifier gain quá cao (giảm gain analog, dùng chân shutdown của amp cùng XSMT), nhiễu số từ Wi-Fi
burst (tụ lọc sát VCC DAC). Firmware chỉ loại bỏ pop/click do dữ liệu số.

---

### B.8 Độ trễ đo được (board thật, 2026-11-14)

| Thao tác | Thời gian | Ghi chú |
|---|---|---|
| Bật nguồn → có tiếng | **6,9 s** | Wi-Fi FAST_SCAN nối ở 4,0 s, IP 5,2 s (trước đây ALL_CHANNEL_SCAN: ~19 s) |
| Đổi đài HTTP (FFH / KEXP) | 2,2-2,9 s | dừng 0,1 s + kết nối 1,4-2,1 s + pre-buffer 0,7 s |
| Đổi đài HTTPS không redirect (Classic FM) | ~1,9 s | một lần TLS |
| Đổi đài HTTPS có redirect (laut.fm) | ~4,8 s | hai lần TLS (302 → host khác) |

Cải tiến stream: pre-buffer khởi đầu 12 KB, tăng 8 KB sau mỗi underrun tới 28 KB (hysteresis);
reconnect ngay 100 ms khi server đóng kết nối; giới hạn stall 5 s; StreamTitle chỉ cập nhật khi đổi
(Classic FM gửi lặp mỗi 8 KB).

**Case đo được "câm 26 s" (soak laut.fm Jazz):** mạng stall lúc 85 s (ngoài firmware) → chờ 5 s →
các lần nối lại thất bại vì connect timeout 2 s quá ngắn khi link nghẽn, cộng backoff 1 → 2 → 4 s →
nối lại được lúc 118 s. Sửa: timeout kết nối 5 s (`esp_http_client_set_timeout_ms` hạ về 2 s sau khi
nối để đổi đài vẫn nhanh), 3 lần retry nhanh 300 ms trước khi nhân đôi, decoder không khởi động theo
timeout khi stream chưa nối. Giới hạn còn lại: ring 32 KB = 2 s audio, không che được stall dài hơn.

**Soak 3 phút sau sửa (laut.fm Jazz, HTTPS, TLS buffer tĩnh):** 0 underrun, 0 DMA underrun, 0 reconnect,
không còn lỗi `alloc failed`, buffer 99 %, heap free 40 KB ổn định, min 37 KB (tốt hơn 33 KB của bản
dynamic buffer). Logic phục hồi stall mới chưa được kích hoạt trong cửa sổ đo này (mạng không stall).

UI web: phiên bản tối giản (nền sáng, không hiệu ứng): trạng thái + đài + tiêu đề, Prev/Stop/Next, volume, Mono,
danh sách đài, cài Wi-Fi. Bảng Status cũ bỏ; số liệu kỹ thuật xem ở `/api/diag` hoặc log serial.

## PHẦN C - SOURCE CODE

Toàn bộ file nằm trong cây thư mục này (xem `main/`, `components/minimp3/`). Không file nào chứa
placeholder. API đối chiếu với header ESP-IDF v5.5:

| File | Vai trò |
|---|---|
| `main/app_config.h` | pin, buffer, priority, timing |
| `main/app_events.h` | enum command, trạng thái phát |
| `main/app_status.[ch]` | snapshot trạng thái (mutex) |
| `main/audio_player.[ch]` | I2S0 TX, XSMT, preload zeros, reconfig clock |
| `main/audio_decoder.[ch]` | minimp3, volume ramp, pre-buffer, underrun, mute logic |
| `main/stream_manager.[ch]` | esp_http_client, redirect, ICY, backoff, ring 64 KB |
| `main/command_manager.[ch]` | queue, ưu tiên, coalescing, state machine, NVS `app_cfg` |
| `main/wifi_manager.[ch]` | STA/APSTA, NVS `wifi_cfg`, band AUTO, PS_NONE, scan, DHCP DNS/option 114 |
| `main/captive_dns.[ch]` | DNS responder UDP/53 cho captive portal (chỉ chạy khi AP bật) |
| `main/status_led.[ch]` | LED RGB WS2812 GPIO27 báo chế độ núm (led_strip/RMT) |
| `main/ui_display.[ch]` | TFT ST7789 240×240 (esp_lcd, SPI2 DMA, strip 7,7 KB, poll 200 ms, vẽ vùng đổi) |
| `main/rotary_encoder.[ch]` | ISR + queue + Gray-code decode, debounce 4 ms / 250 ms |
| `main/power_manager.[ch]` | ngủ sâu, đánh thức bằng nút SW (EXT1) |
| `main/web_server.[ch]` | esp_http_server, `/api/*`, file nhúng |
| `main/station_list.[ch]` | 19 stream MP3 tiếng Anh đã probe (14 HTTP, 4 HTTPS, 1 local server): Radio Paradise, KEXP, 181.FM, WFMU, BBC World Service, 7 kênh SomaFM, Public Domain Jazz, Dance Wave, NPR, WQXR, Classic FM, Lofi |
| `main/web/*` | dashboard HTML/CSS/JS (EMBED_TXTFILES) |
| `main/idf_component.yml` | dependency `chmorgan/esp-libhelix-mp3` (decoder fixed-point) |

---

## PHẦN D - INSTALLATION & BUILD

### D.1 ESP-IDF v5.5

```bash
git clone -b v5.5.2 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
```

```bash
cd ~/esp/esp-idf && ./install.sh esp32c5
```

```bash
. ~/esp/esp-idf/export.sh
```

Windows: dùng ESP-IDF Tools Installer (chọn v5.5.x) rồi mở "ESP-IDF PowerShell".

### D.2 Decoder MP3 (libhelix, tải tự động)

`main/idf_component.yml` khai báo `chmorgan/esp-libhelix-mp3: ^1.0.3`; IDF Component Manager tải nó vào
`managed_components/` ở lần `idf.py build` đầu (cần Internet một lần). Không còn bước tải minimp3.h.

### D.2b Lưu ý khi nạp qua CH340K

Không mở COM17 bằng công cụ khác (monitor, script đọc serial) trong lúc `idf.py flash`: esptool sẽ treo ở
"Connecting..." và giữ cổng; tiến trình treo có thể không diệt được, phải rút cắm USB. Nếu esptool báo
"No serial data received" dù board chạy (LED sáng, LAN trả lời) thì kiểm tra dây TX/RX của adapter;
chú ý mỗi lần esptool thất bại board bị để lại ở chế độ download (im lặng, mất LAN) cho tới khi nhấn RST.

### D.2b' Nạp qua cổng USB native của ESP32-C5 (không cần CH340K)

Từ firmware này `sdkconfig.defaults` bật `CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y`: log và `idf.py
monitor` chạy song song trên UART0 (GPIO11/12, adapter) **và** trên USB-Serial-JTAG của chip (GPIO13/14,
cổng USB ghi "USB" trên DevKitC-1, Windows nhận là "USB Serial Device", VID 303A PID 1001). Nạp thẳng:

```bash
idf.py -p COM22 -b 460800 flash
```

esptool tự đưa chip vào download mode qua USB (không cần giữ BOOT). Đã đo: 1.27 MB app ghi trong 7.7 s.
Cổng COM của USB native biến mất ~1 s khi chip reset rồi xuất hiện lại; nếu `monitor` báo mất cổng chỉ cần
chạy lại. Khi chip treo trong download mode (nạp lỗi giữa chừng) cổng vẫn còn, chỉ cần flash lại.

### D.2c Nạp firmware qua OTA (web upload)

Bảng phân vùng (8 MB): `nvs 0x9000/24K` (giữ nguyên vị trí → Wi-Fi và cài đặt không mất khi chuyển từ bảng
factory cũ), `otadata 0xF000/8K`, `phy_init 0x11000/4K`, `ota_0 0x20000/3M`, `ota_1 0x320000/3M`.

Quy trình trên dashboard, thẻ **Firmware**: chọn `build/esp32c5_cyber_radio.bin` → **Upload & flash** →
thanh tiến trình → board ghi vào slot rảnh, đặt boot partition, khởi động lại sau 1,5 s; trang tự tải lại.
Bằng lệnh:

```bash
curl -X POST --data-binary @build/esp32c5_cyber_radio.bin -H "Content-Type: application/octet-stream" http://192.168.111.212/api/ota
```

Cơ chế an toàn: audio dừng trước khi ghi flash (tránh underrun khi cache bị tắt lúc erase); kiểm tra magic
byte 0xE9, kích thước ≤ 3 MB; `esp_ota_end` xác minh image; `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` →
bản mới boot ở trạng thái *pending verify*, task monitor đánh dấu hợp lệ sau 10 s chạy ổn, nếu bản mới
treo/reset trước đó bootloader tự quay về slot cũ. `GET /api/ota` trả version (`PROJECT_VER` trong
CMakeLists), slot đang chạy, slot sẽ ghi.

Lần đầu chuyển sang bảng OTA phải nạp qua UART (bảng phân vùng thay đổi); xoá vùng `otadata`+`phy_init`
cũ trước khi nạp để tránh dữ liệu rác: `esptool.py -p COM17 erase_region 0xF000 0x3000`.

Bảo mật: endpoint OTA không có xác thực, ai trong LAN cũng nạp được; chỉ dùng trong mạng tin cậy hoặc thêm
token trước khi đưa ra ngoài.

**Đã kiểm chứng (2026-11-16):** nạp UART bảng OTA (NVS giữ nguyên, Wi-Fi tự nối lại) → boot `ota_0`; upload
1 285 280 B qua `curl` → phản hồi 200 sau 4 s → board reboot vào `ota_1`, `pending_verify=false` sau tick monitor
10 s, nhạc tự phát lại; `GET /api/ota` báo slot cập nhật kế tiếp là `ota_0`.

### D.3 Build / flash / monitor

```bash
idf.py set-target esp32c5
```

```bash
idf.py build
```

```bash
idf.py -p COM22 flash monitor
```

(Linux/macOS: `-p /dev/ttyUSB0` hoặc `/dev/ttyACM0`.) Thoát monitor: `Ctrl+]`.

Nếu module flash 4 MB: đổi `CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y` thành `CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y`
trong `sdkconfig.defaults` và chạy `idf.py fullclean` trước khi build lại.

### D.4 Cấu hình Wi-Fi lần đầu

Cách nhanh: điền `APP_WIFI_STA_DEFAULT_SSID` / `APP_WIFI_STA_DEFAULT_PASSWORD` trong `app_config.h`,
build và nạp; firmware dùng cặp này khi NVS `wifi_cfg` còn trống (cấu hình qua web sau đó ghi đè).

Cách qua SoftAP (captive portal kiểu WiFiManager):

1. Boot không có credentials → APSTA, SoftAP **ESP32-C5-Radio**, mật khẩu `APP_WIFI_AP_PASSWORD`
   trong `app_config.h` (để `""` nếu muốn AP mở), IP `192.168.4.1`. DHCP cấp DNS = 192.168.4.1 và
   option 114 (captive portal URI); task `captive_dns` trả 192.168.4.1 cho mọi truy vấn A; mọi URI
   lạ (generate_204, hotspot-detect, connecttest) được 302 về trang chính → điện thoại/laptop tự bật
   cửa sổ "đăng nhập mạng".
2. Trong thẻ WI-FI bấm **SCAN NETWORKS** (GET `/api/scan`, quét 2.4 + 5 GHz vài giây), chọn mạng
   từ danh sách (tự điền SSID), nhập password, **SAVE & CONNECT**.
3. Thiết bị lưu NVS (`wifi_cfg`), kết nối STA; khi có IP, SoftAP tắt (`APP_WIFI_AP_STOP_WHEN_CONNECTED`).
   IP mới hiển thị trong log monitor; mở `http://<ip>/`.
4. Thất bại 5 lần → APSTA fallback: AP bật lại, STA thử mỗi 30 s.

### D.5 Dashboard

* NOW PLAYING: tên đài, genre, StreamTitle, trạng thái, visualizer mô phỏng.
* PREV / STOP-RESUME / NEXT, slider volume (debounce 120 ms).
* TELEMETRY: sample rate, kênh, bitrate, RSSI, XSMT, heap, buffer %, underrun, reconnect.
* STATIONS: click để phát. WI-FI: form cấu hình, không hiển thị password đã lưu.
* Encoder KY-040 hai chế độ (theo yêu cầu, không có nút bấm rời):
  * **Mode 1 - VOLUME:** xoay = ±5 % mỗi nấc.
  * **Mode 2 - STATION:** xoay = chuyển đài; các nấc xoay được gộp và chỉ đổi đài sau khi núm đứng yên
    300 ms (như dự án S3), tránh kết nối lại liên tục khi xoay nhanh.
  * **Nhấn núm:** đổi chế độ; dashboard hiển thị "Knob mode". Đảo chiều: `APP_ENC_INVERT_DIR`.
  * **Giữ núm 5-10 s rồi thả:** ngủ sâu (`power_manager.c`). LED xanh dương từ giây thứ 5 báo có thể thả.
    Dừng nhạc, lưu cài đặt, e-Paper hiện "SLEEP" rồi ngủ, XSMT giữ LOW. Nhấn núm (EXT1, GPIO3) để thức;
    thức dậy là khởi động lại từ đầu.
  * **Giữ núm 10 s:** xoá Wi-Fi đã lưu (NVS `wifi_cfg`) và khởi động lại vào SoftAP cấu hình (LED trắng).
    LED đỏ từ 1 s giữ; nhả trong 1-5 s thì không làm gì (nhả trước 1 s = đổi mode như bình thường).
  * **LED RGB trên board (WS2812, GPIO27, component `espressif/led_strip` qua RMT), máy trạng thái 250 ms:**
    nháy tím chậm = local/SoftAP portal, nháy vàng nhanh = đang kết nối STA, sáng ổn định = đã có mạng với
    màu theo chế độ núm (cyan = VOLUME, cam = STATION). Màu/độ sáng trong `app_config.h` (`APP_RGB_*`).
* **Loa đơn (PAM8610 chỉ nối R+/R-):** mặc định bật **mono downmix** (L+R)/2 ra cả hai kênh I2S nên
  không mất nội dung kênh trái và không clip; bật/tắt bằng nút MONO trên dashboard hoặc
  `POST /api/mono {"mono":true|false}`, lưu NVS (`app_cfg/mono`). Lưu ý phần cứng: PAM8610 là class-D
  BTL, không nối R- xuống GND; kênh L để trống là an toàn.

### D.6 API

| Method | Path | Body | Trả về |
|---|---|---|---|
| GET | `/api/status` | - | JSON tối giản cho dashboard (đài, tiêu đề, trạng thái, volume, mono, Wi-Fi); poll 1,5 s |
| GET | `/api/diag` | - | số liệu kỹ thuật: sample rate, bitrate, XSMT, level, buffer, RSSI, heap, underrun, reconnect |
| GET | `/api/stations` | - | danh sách đài + ghi chú kiểm tra |
| POST | `/api/play` | `{"station": n}` (tuỳ chọn) | `{"ok":true,"cmd":"play"}` |
| POST | `/api/stop` `/api/resume` `/api/next` `/api/previous` | `{}` | `{"ok":…}` |
| POST | `/api/volume` | `{"volume": 0..100}` | 400 nếu ngoài khoảng |
| GET/POST | `/api/wifi` | `{"ssid":"…","password":"…"}` | 400 nếu sai độ dài, 503 nếu queue đầy |
| GET | `/api/scan` | - | `{"networks":[{ssid,rssi,channel,auth,secure}],"count":n}`; 503 khi đang kết nối STA hoặc scan khác đang chạy |
| POST | `/api/mono` | `{"mono": true/false}` | mono downmix cho loa đơn; trạng thái trong `/api/status.mono` |
| GET | `/api/ota` | - | version, slot đang chạy, slot cập nhật, pending_verify |
| POST | `/api/ota` | body = file .bin (octet-stream) | ghi OTA, 200 rồi tự restart; 400 nếu không phải image ESP / validate fail; 409 nếu đang cập nhật |

---

## PHẦN E - VALIDATION

### E.1 Test case

| # | Test | Thao tác | Kết quả mong đợi |
|---|---|---|---|
| 1 | Boot chưa có Wi-Fi | flash sạch | log "no Wi-Fi credentials", SSID `ESP32-C5-Radio` xuất hiện, XSMT LOW |
| 2 | AP configuration | POST `/api/wifi` qua form | `{"ok":true}`; log "new credentials … saved"; STA got IP; AP tắt |
| 3 | STA reconnect | tắt/bật router | ≤ 5 retry, sau đó APSTA; khi router lên lại kết nối trong ≤ 30 s; stream tự reconnect (backoff 1→30 s) |
| 4 | Play MP3 | autoplay sau IP hoặc POST `/api/play` | state connecting→buffering→playing, XSMT HIGH sau ~12 KB, âm thanh không pop |
| 5 | Next/Previous | encoder/web | đài đổi; log "session end" rồi "start: <url>"; buffer reset về 0 rồi tăng |
| 6 | Stop/Resume | nhấn encoder / web | STOP: fade ≤ 20 ms, XSMT LOW, state stopped; RESUME: phát lại cùng đài |
| 7 | Encoder volume | xoay | mỗi detent ±2 %, không nhảy bậc, log "volume xx%" gộp khi xoay nhanh |
| 8 | Web volume | slider | giá trị khớp `/api/status.volume`; volume 0 → XSMT LOW, >0 → HIGH + ramp |
| 9 | Sample-rate switch | **Đã chạy:** BBC World Service (24 kHz, 56 kbps, MPEG-2 LSF) ↔ Classic FM (44,1 kHz) qua `/api/play` | **Đạt:** `/api/status` báo 24000 Hz 2ch 56 kbps rồi 44100 Hz 128 kbps, 0 underrun, 0 DMA underrun ở cả hai chiều |
| 10 | Mất mạng | rút Wi-Fi khi đang phát | underrun sau 400 ms → mute, state buffering/error; khi mạng về → phát lại |
| 11 | Underrun | giới hạn băng thông router | `underruns` tăng, mute, pre-buffer lại 12 KB, unmute mượt |
| 12 | Đổi đài liên tục | spam NEXT 20 lần | không crash, không "stop timeout", heap về mức ban đầu |
| 13 | Heap dài hạn | phát 8 h | `heap free`/`min` ổn định (monitor mỗi 10 s), không giảm liên tục |
| 14 | Pop/hiss | tai nghe/oscilloscope ở STOP/RESUME/đổi đài | không click số; hiss còn lại = phần analog (mục B.7) |

### E.2 Giới hạn chưa thể kiểm chứng (không có hardware / toolchain tại thời điểm viết)

* Build thực tế với toolchain `riscv32-esp-elf` v5.5 (cảnh báo GCC của minimp3 đã được nới cho TU đó).
* CPU load decode soft-float ở 240 MHz; 320 kbps (Nightride FM) có thể không đủ CPU.
* Jitter clock BCK từ PLL 160 MHz với fs 44.1 kHz (sai số nhỏ, PCM5102 PLL bù được).
* Thời gian TLS handshake với stack 12 KB; nếu stack overflow tăng `APP_TASK_STACK_STREAM`.
* Hành vi band AUTO khi AP fallback đang bật (C5 chỉ một băng tần; AP sẽ theo kênh STA).
* Debounce encoder phụ thuộc module KY-040 cụ thể (có/không tụ lọc).

### E.3 Checklist trước khi đưa vào sản phẩm

- [ ] `idf.py build` pass, không warning mới trong `main/`.
- [ ] Log monitor: `audio_decoder` stack HWM > 4 KB, `http_stream` HWM > 2 KB sau 1 h HTTPS.
- [ ] `heap min` > 40 KB sau 8 h phát.
- [ ] CPU `audio_decoder` < 70 % với đài 128 kbps.
- [ ] Đo XSMT bằng oscilloscope: LOW trước khi BCK dừng, HIGH chỉ sau khi DIN đã có zeros ≥ 20 ms.
- [ ] Đổi mật khẩu SoftAP mặc định hoặc tắt AP sau cấu hình.
- [ ] Bật `CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0` (mặc định y) và kiểm tra không có reset WDT.
- [ ] Cân nhắc OTA (partition table hiện tại chỉ có `factory`).
- [ ] Kiểm tra lại URL đài định kỳ (nhà cung cấp đổi host/HLS).

---

## Section 7 - sdkconfig.defaults: giải thích từng symbol

| Symbol | Tác dụng | Phụ thuộc |
|---|---|---|
| `ESP_DEFAULT_CPU_FREQ_MHZ_240` | CPU 240 MHz | tắt khi flash encryption |
| `COMPILER_OPTIMIZATION_PERF` | `-O2` toàn project (soft-float decode) | - |
| `ESP_MAIN_TASK_STACK_SIZE=4096` | app_main gọi nhiều init | - |
| `ESP_TASK_WDT_*`, `TIMEOUT_S=10` | watchdog idle task | - |
| `FREERTOS_HZ=1000` | tick 1 ms cho timeout audio | - |
| `FREERTOS_USE_TRACE_FACILITY`, `USE_STATS_FORMATTING_FUNCTIONS`, `GENERATE_RUN_TIME_STATS` | `uxTaskGetSystemState` + CPU % trong monitor | tốn ~1 KB RAM |
| `ESPTOOLPY_FLASHSIZE_8MB` | DevKitC-1 N8R8 | đổi 4MB cho module N4 |
| `PARTITION_TABLE_CUSTOM(+_FILENAME)` | `partitions.csv` (nvs 24 KB, phy 4 KB, factory 3 MB) | - |
| `ESP_WIFI_STATIC_RX_BUFFER_NUM=8`, `DYNAMIC_RX_BUFFER_NUM=24`, `DYNAMIC_TX_BUFFER_NUM=16` | đủ cho stream ≤ 320 kbps, tiết kiệm RAM | RAM |
| `ESP_WIFI_AMPDU_RX_ENABLED`, `RX_BA_WIN=6` | AMPDU, cửa sổ BA | range 2-64 trên C5 (HE) |
| `ESP_WIFI_IRAM_OPT=n`, `RX_IRAM_OPT=n`, `SLP_IRAM_OPT=n` | mã Wi-Fi chạy từ flash, trả IRAM về heap | bắt buộc trên C5 với cấu hình này |
| `ESP_WIFI_ENTERPRISE_SUPPORT=n`, `LWIP_IPV6=n` | bỏ WPA-Enterprise và IPv6 (không dùng) | RAM/flash |
| `LWIP_TCP_MSS=1440`, `TCP_WND_DEFAULT=11520`, `TCP_SND_BUF_DEFAULT=5760`, `TCP_RECVMBOX_SIZE=10`, `TCPIP_RECVMBOX_SIZE=32` | cửa sổ TCP 8·MSS cho stream | RECVMBOX = WND/MSS+2 |
| `LWIP_IRAM_OPTIMIZATION=n` | lwIP chạy từ flash | RAM |
| `MBEDTLS_DYNAMIC_BUFFER=n`, `SSL_KEEP_PEER_CERTIFICATE=n` | buffer TLS tĩnh cấp một lần lúc handshake. **Đo được:** với dynamic buffer, bản ghi TLS 16 KB phải cấp lại mỗi lần và thất bại mỗi ~25 s trên heap phân mảnh (`alloc(16749 bytes) failed`) → stream rớt và reconnect | - |
| `ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=16`, `LWIP_TCP_WND_DEFAULT=8640`, `TCP_RECVMBOX_SIZE=8`, staging decoder 8 KB | bù RAM cho buffer TLS tĩnh | 6·MSS vẫn dư cho 320 kbps |
| `HTTPD_MAX_REQ_HDR_LEN=1024`, `HTTPD_MAX_URI_LEN=512` | header/URI của trình duyệt hiện đại | - |
| `ESP_HTTP_CLIENT_ENABLE_HTTPS`, `MBEDTLS_CERTIFICATE_BUNDLE(+_DEFAULT_CMN)` | HTTPS stream, bundle CA phổ biến (giảm flash) | nếu đài dùng CA hiếm → `_DEFAULT_FULL` |

`XTAL_FREQ` để `AUTO` (mặc định C5, hỗ trợ 40/48 MHz). Không đặt `CONFIG_SPIRAM`.
