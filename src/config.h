#pragma once

#include <Arduino.h>

static constexpr int SCREEN_W = 320;
static constexpr int SCREEN_H = 240;

#if defined(TARGET_CYD)
// Stock CYD-2USB (CYD-2432S028, no PSRAM, ILI9341 + XPT2046 Touch)
static constexpr uint8_t LCD_BL_PIN     = 21;
static constexpr uint8_t LCD_ROTATION   = 3;
static constexpr bool    LCD_INVERT     = false;

static constexpr uint8_t BTN_PIN        = 0;   // BOOT button (Boss Key / Wake)
static constexpr uint8_t BUZZER_PIN     = 26;  // CYD onboard speaker/DAC header
static constexpr uint8_t DEFAULT_VOL    = 0;   // Silent by default for school stealth
static constexpr bool    DEFAULT_RGB_ON = false;

static constexpr uint8_t SD_CS_PIN      = 5;
static constexpr uint8_t SD_MOSI_PIN    = 23;
static constexpr uint8_t SD_SCLK_PIN    = 18;
static constexpr uint8_t SD_MISO_PIN    = 19;

static constexpr uint8_t CYD_RGB_R      = 4;
static constexpr uint8_t CYD_RGB_G      = 16;
static constexpr uint8_t CYD_RGB_B      = 17;
#else
// Custom DIY ESP32-S3-N16R8 (ST7789 + Potentiometer + Dual 6-LED WS2812B + Buzzer)
static constexpr uint8_t LCD_BL_PIN     = 9;
static constexpr uint8_t LCD_ROTATION   = 1;
static constexpr bool    LCD_INVERT     = true;

static constexpr uint8_t POT_PIN        = 4;   // ADC1_CH3
static constexpr uint8_t BTN_PIN        = 0;   // BOOT button (active LOW)

static constexpr uint8_t RGB_PIN_1      = 16;
static constexpr uint8_t RGB_PIN_2      = 17;
static constexpr int     LED_PER_STRIP  = 6;
static constexpr int     LED_TOTAL      = 12;

static constexpr uint8_t BUZZER_PIN     = 15;  // Passive piezo buzzer
static constexpr uint8_t DEFAULT_VOL    = 70;
static constexpr bool    DEFAULT_RGB_ON = true;

static constexpr uint8_t SD_CS_PIN      = 5;
static constexpr uint8_t SD_MOSI_PIN    = 6;
static constexpr uint8_t SD_SCLK_PIN    = 7;
static constexpr uint8_t SD_MISO_PIN    = 8;
#endif

// RGB565 Chroma Key for sprite transparency
static constexpr uint16_t SPRITE_KEY565 = 0xF81F; // Magenta

// Script and Asset Paths
static constexpr const char *STORY_PATH = "/story/ddlc_tr.vns";
static constexpr const char *SAVE_PATH  = "/save.dat";
static constexpr const char *CHARS_DIR  = "/characters";
