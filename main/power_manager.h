/*
 * power_manager.h - user requested deep sleep, woken by the knob push button.
 */
#pragma once

/* Release pads latched by a previous power_manager_enter_sleep(). Call at boot
 * once XSMT has been configured as an output driving LOW. */
void power_manager_release_mute_hold(void);

/* Blank the peripherals and enter deep sleep. The caller must already have
 * stopped the audio pipeline and saved the settings. Waking up is a full
 * reboot, so this never returns. */
void power_manager_enter_sleep(void) __attribute__((noreturn));
