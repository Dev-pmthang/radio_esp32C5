/*
 * power_manager.h - user requested deep sleep, woken by the knob push button.
 */
#pragma once

#include <stdbool.h>

/* Release pads latched by a previous power_manager_enter_sleep(). Call at boot
 * once XSMT has been configured as an output driving LOW. */
void power_manager_release_mute_hold(void);

/* PAM8610 supply switch (APP_AMP_EN_GPIO). init drives it LOW (amp off) and
 * releases the deep sleep latch; call it right after the XSMT mute. set turns
 * the amplifier supply on or off. Both are no-ops when the switch is absent. */
void power_manager_amp_init(void);
void power_manager_amp_set(bool on);

/* Blank the peripherals and enter deep sleep. The caller must already have
 * stopped the audio pipeline and saved the settings. Waking up is a full
 * reboot, so this never returns. */
void power_manager_enter_sleep(void) __attribute__((noreturn));
