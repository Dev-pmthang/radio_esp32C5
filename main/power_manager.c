/*
 * power_manager.c - deep sleep entry. Wake-up source: KY-040 SW (active LOW)
 * through EXT1, which on the ESP32-C5 only works on the LP pads GPIO0..6.
 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_wifi.h"

#include "app_config.h"
#include "ota_update.h"
#include "status_led.h"
#include "ui_epaper.h"
#include "power_manager.h"

static const char *TAG = "power";

_Static_assert(APP_ENC_SW_GPIO >= 0 && APP_ENC_SW_GPIO <= 6, "deep sleep wake-up needs SW on GPIO0..6");

void power_manager_release_mute_hold(void)
{
    gpio_hold_dis(APP_DAC_XSMT_GPIO);
}

void power_manager_amp_init(void)
{
#if APP_AMP_EN_GPIO >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << APP_AMP_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_set_level(APP_AMP_EN_GPIO, 0);
    gpio_config(&io);
    gpio_hold_dis(APP_AMP_EN_GPIO);         /* latched LOW during deep sleep */
#endif
}

void power_manager_amp_set(bool on)
{
#if APP_AMP_EN_GPIO >= 0
    gpio_set_level(APP_AMP_EN_GPIO, on ? 1 : 0);
    ESP_LOGI(TAG, "amplifier supply %s (GPIO%d)", on ? "ON" : "OFF", APP_AMP_EN_GPIO);
#else
    (void)on;
#endif
}

/* EXT1 is level triggered: sleeping with SW still LOW would wake at once. */
static void wait_button_released(void)
{
    int stable_ms = 0;
    while (stable_ms < 100) {
        vTaskDelay(pdMS_TO_TICKS(10));
        stable_ms = gpio_get_level(APP_ENC_SW_GPIO) ? stable_ms + 10 : 0;
    }
}

void power_manager_enter_sleep(void)
{
    /* Waking is a reboot: an unconfirmed OTA image would be rolled back. */
    ota_update_mark_valid_if_pending();

#if APP_DISPLAY_TYPE == APP_DISPLAY_EPAPER
    if (ui_epaper_sleep(APP_SLEEP_EPD_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGW(TAG, "e-Paper did not confirm sleep");
    }
#endif
    status_led_set_override(0, 0, 0, 0);

    /* Keep the DAC muted while the digital pads are powered down. */
    gpio_set_level(APP_DAC_XSMT_GPIO, 0);
    gpio_hold_en(APP_DAC_XSMT_GPIO);

    /* Cut the PAM8610 supply after the DAC is muted; hold it off while asleep
     * (the 10k base resistor would also keep it off with the pad floating). */
    power_manager_amp_set(false);
#if APP_AMP_EN_GPIO >= 0
    gpio_hold_en(APP_AMP_EN_GPIO);
#endif

    wait_button_released();
    esp_wifi_stop();

    /* RTC_PERIPH stays on so the internal pull-up keeps SW HIGH. */
    esp_err_t err = esp_sleep_enable_ext1_wakeup(1ULL << APP_ENC_SW_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);
    if (err == ESP_OK) {
        err = esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    }
    if (err == ESP_OK) {
        err = rtc_gpio_pulldown_dis(APP_ENC_SW_GPIO);
    }
    if (err == ESP_OK) {
        err = rtc_gpio_pullup_en(APP_ENC_SW_GPIO);
    }
    if (err != ESP_OK) {
        /* Never sleep without a working wake-up source. */
        ESP_LOGE(TAG, "wake-up setup: %s, restarting instead", esp_err_to_name(err));
        esp_restart();
    }

    ESP_LOGI(TAG, "deep sleep, press the knob to wake");
    vTaskDelay(pdMS_TO_TICKS(50));          /* let the log flush */
    esp_deep_sleep_start();
}
