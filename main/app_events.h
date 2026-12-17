/*
 * app_events.h - shared command and state definitions.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Commands accepted by the command manager (section 2.1 of the spec). */
typedef enum {
    CMD_PLAY_STATION = 0,   /* arg = station index, or -1 for current station */
    CMD_NEXT_STATION,
    CMD_PREVIOUS_STATION,
    CMD_STOP,
    CMD_RESUME,
    CMD_SET_VOLUME,         /* arg = 0..100 */
    CMD_WIFI_CONFIG,        /* ssid/password fields valid */
    CMD_SET_MONO,           /* arg = 1 mono downmix, 0 stereo */
    CMD_WIFI_RESET,         /* erase stored Wi-Fi credentials and restart */
    CMD_SLEEP,              /* stop audio, save settings, deep sleep until the knob is pressed */
    CMD_SET_DISPLAY,        /* arg = rotation in degrees: 0, 90, 180, 270 */
    CMD_SAVE_SETTINGS,      /* internal: persist volume/station/mono to NVS */
    CMD_TYPE_MAX
} app_cmd_type_t;

typedef struct {
    app_cmd_type_t type;
    int32_t arg;
    char ssid[33];
    char password[65];
} app_cmd_t;

/* Playback state shown on the dashboard. */
typedef enum {
    PB_STOPPED = 0,
    PB_CONNECTING,
    PB_BUFFERING,
    PB_PLAYING,
    PB_ERROR
} playback_state_t;

static inline const char *playback_state_str(playback_state_t s)
{
    switch (s) {
    case PB_STOPPED:    return "stopped";
    case PB_CONNECTING: return "connecting";
    case PB_BUFFERING:  return "buffering";
    case PB_PLAYING:    return "playing";
    case PB_ERROR:      return "error";
    default:            return "unknown";
    }
}
