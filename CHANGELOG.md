# Changelog

## 1.3.0 - 2026-12-18

So với 1.2.0 (commit `d212ad9`).

### Thêm: công tắc nguồn ampli PAM8610 (GPIO25)

PAM8610 V2 không có chân SD, nên ampli được cấp nguồn qua một công tắc high-side:

| Linh kiện | Nối |
|---|---|
| APM4015P (P-MOSFET, TO-252) | S = +12 V, D (tab) = `12V` của PAM8610, R1 10k giữa S-G |
| MMBT2222A (NPN, SOT-23 `1P`) | B ← 4.7k ← GPIO25, 10k B-E, E = GND, C → 4.7k → G |

- `APP_AMP_EN_GPIO` (`app_config.h`, mặc định 25; -1 = không lắp).
- Boot: GPIO25 LOW (ampli tắt) ngay sau khi mute XSMT; bật ampli khi I2S đã chạy với dữ liệu 0 và XSMT vẫn LOW.
- Ngủ sâu: tắt ampli sau khi mute DAC, giữ GPIO25 LOW bằng `gpio_hold_en`; boot lại thì nhả hold.
- V<sub>GS</sub> khi bật ≈ −8.2 V với nguồn 12 V (giới hạn ±20 V: nguồn tối đa khoảng 24 V với cầu chia này).

## 1.2.0 - 2026-12-17

So với 1.1.0 (commit `333fd9b`, 2026-12-01).

### ⚠️ Đổi sơ đồ chân - phải đi dây lại

| Tín hiệu | 1.1.0 | 1.2.0 |
|---|---|---|
| PCM5102 DIN | GPIO6 | **GPIO24** |
| PCM5102 XSMT | GPIO9 | **GPIO23** |
| KY-040 CLK | GPIO1 | **GPIO0** |
| e-Paper CS | GPIO26 | **GPIO7** |
| e-Paper DC | GPIO23 | **GPIO9** |
| e-Paper RST | GPIO24 | **GPIO6** |
| e-Paper BUSY | GPIO0 | **GPIO1** |

Không đổi: PCM5102 BCK 4 / LRCK 5, KY-040 DT 2 / SW 3, e-Paper DIN 8 / CLK 10, LED WS2812 27.
Chân TFT ST7789 (`APP_TFT_*`) giữ như cũ nên **trùng** DAC (23/24) và encoder (0): phải đổi chân trước khi
chọn lại `APP_DISPLAY_TFT`.

### Thêm mới

- **Ngủ sâu bằng núm xoay** (`main/power_manager.[ch]`, lệnh `CMD_SLEEP`):
  - Giữ SW 5 s (LED chuyển **xanh dương**) rồi thả: dừng nhạc, lưu cài đặt, e-Paper hiện "SLEEP / Press knob
    to wake" rồi cho panel ngủ, tắt LED và Wi-Fi, vào deep sleep.
  - Nhấn núm để thức (EXT1 trên GPIO3, mức LOW, pull-up nội giữ trong lúc ngủ). Thức dậy là khởi động lại
    từ đầu, tự nối Wi-Fi và phát lại đài đã lưu.
  - XSMT (GPIO23) và RST e-Paper (GPIO6) được giữ mức bằng `gpio_hold_en` trong lúc ngủ, nhả ra khi boot.
  - Chỉ vào ngủ sau khi đã thả nút (tránh EXT1 đánh thức ngay). Ảnh OTA đang chờ xác nhận được đánh dấu hợp
    lệ trước khi ngủ để bootloader không rollback.
  - `ui_epaper_sleep()` mới trong `ui_epaper.[ch]`.
- **Ring buffer mạng 512 KB trong PSRAM** (`stream_manager.c`): cấp phát bằng `heap_caps_malloc(MALLOC_CAP_SPIRAM)`;
  board không có PSRAM tự quay về ring 24 KB trong SRAM nội. Hàm mới `stream_manager_buffer_in_psram()`.
- **Pre-buffer theo vị trí ring** (`audio_decoder.c`): với PSRAM khởi đầu 32 KB, tăng 32 KB mỗi underrun tới
  160 KB, timeout 15 s; không PSRAM giữ mức cũ 12 → 20 KB, bước 4 KB.
- `sdkconfig.defaults`: bật PSRAM (`CONFIG_SPIRAM=y`, quad, 80 MHz, `USE_CAPS_ALLOC`, `IGNORE_NOTFOUND`).

### Thay đổi

- **Giữ núm:** 1-5 s thả ra không làm gì (LED đỏ); 5-10 s thả ra = ngủ sâu (LED xanh dương);
  **đủ 10 s = xoá Wi-Fi** (trước đây 3 s) rồi khởi động lại vào SoftAP (LED trắng). Nhấn dưới 1 s vẫn đổi
  VOLUME/STATION. Hằng số: `APP_ENC_SLEEP_MS`, `APP_ENC_LONGPRESS_MS`, `APP_RGB_SLEEP_*` trong `app_config.h`.
- `status_led.c`: không khởi tạo LED nếu `APP_RGB_LED_GPIO` trùng chân I2S DOUT (tránh làm câm DAC).
- Dashboard web: dòng hướng dẫn cuối trang cập nhật theo mốc 5 s / 10 s.
- README: bảng chân mới, mục buffer PSRAM, mô tả ngủ sâu; `PROJECT_VER` 1.1.0 → 1.2.0.

### Lưu ý / chưa kiểm chứng

- Ngủ sâu đã build sạch (ESP-IDF v5.5.6) và firmware boot, phát nhạc bình thường trên board; **chu trình
  ngủ - thức chưa đo trên phần cứng**.
- Khi chip ngủ, PCM5102 và PAM8610 vẫn được cấp điện: muốn tiết kiệm pin thật cần mạch cắt nguồn (MOSFET)
  hoặc dùng chân shutdown của ampli.
- Khi ngủ, cổng USB-Serial-JTAG biến mất; nhấn núm cho thức trước khi nạp lại.
