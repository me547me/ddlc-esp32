#pragma once

#include <Arduino.h>

enum RgbMood : uint8_t {
    MOOD_TITLE = 0,
    MOOD_SAYORI,
    MOOD_NATSUKI,
    MOOD_YURI,
    MOOD_MONIKA,
    MOOD_SPACE,
    MOOD_TENSION,
    MOOD_GLITCH,
    MOOD_DARK,
};

void rgbInit();
void rgbSetMood(RgbMood mood);
void rgbFlashRgb(uint8_t r, uint8_t g, uint8_t b, uint16_t durationMs = 180);
void rgbUpdate();
void rgbSetEnabled(bool en);
bool rgbGetEnabled();
RgbMood rgbGetMood();
