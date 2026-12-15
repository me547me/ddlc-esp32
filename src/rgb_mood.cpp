#include "rgb_mood.h"
#include "config.h"

#if !defined(TARGET_CYD)
#include <FastLED.h>
static CRGB s_leds[LED_TOTAL];
#endif

static RgbMood  s_mood         = MOOD_TITLE;
static bool     s_enabled      = DEFAULT_RGB_ON;
static uint8_t  s_flashR       = 0;
static uint8_t  s_flashG       = 0;
static uint8_t  s_flashB       = 0;
static uint32_t s_flashUntilMs = 0;
static uint32_t s_lastFrameMs  = 0;

static void writeOff() {
#if defined(TARGET_CYD)
    digitalWrite(CYD_RGB_R, HIGH);
    digitalWrite(CYD_RGB_G, HIGH);
    digitalWrite(CYD_RGB_B, HIGH);
#else
    fill_solid(s_leds, LED_TOTAL, CRGB::Black);
    FastLED.show();
#endif
}

void rgbInit() {
#if defined(TARGET_CYD)
    pinMode(CYD_RGB_R, OUTPUT);
    pinMode(CYD_RGB_G, OUTPUT);
    pinMode(CYD_RGB_B, OUTPUT);
    writeOff();
#else
    FastLED.addLeds<WS2812B, RGB_PIN_1, GRB>(s_leds, 0, LED_PER_STRIP);
    FastLED.addLeds<WS2812B, RGB_PIN_2, GRB>(s_leds, LED_PER_STRIP, LED_PER_STRIP);
    FastLED.setBrightness(90);
    if (s_enabled) {
        fill_solid(s_leds, LED_TOTAL, CRGB(255, 110, 175));
        FastLED.show();
    } else {
        writeOff();
    }
#endif
}

void rgbSetEnabled(bool en) {
    s_enabled = en;
    if (!en) writeOff();
}

bool rgbGetEnabled() {
    return s_enabled;
}

void rgbSetMood(RgbMood mood) {
    s_mood = mood;
}

RgbMood rgbGetMood() {
    return s_mood;
}

void rgbFlashRgb(uint8_t r, uint8_t g, uint8_t b, uint16_t durationMs) {
    if (!s_enabled) return;
    s_flashR       = r;
    s_flashG       = g;
    s_flashB       = b;
    s_flashUntilMs = millis() + durationMs;
}

void rgbUpdate() {
    uint32_t now = millis();
    if (now - s_lastFrameMs < 30) return;
    s_lastFrameMs = now;

    if (!s_enabled) return;

#if defined(TARGET_CYD)
    uint8_t r = 0, g = 0, b = 0;
    if (now < s_flashUntilMs) {
        r = s_flashR; g = s_flashG; b = s_flashB;
    } else {
        switch (s_mood) {
            case MOOD_SAYORI:  r = 0;   g = 120; b = 255; break;
            case MOOD_NATSUKI: r = 255; g = 40;  b = 140; break;
            case MOOD_YURI:    r = 160; g = 0;   b = 255; break;
            case MOOD_MONIKA:
            case MOOD_SPACE:   r = 0;   g = 220; b = 120; break;
            case MOOD_TENSION: r = 180; g = 0;   b = 140; break;
            case MOOD_GLITCH:  r = (random(0, 2) ? 255 : 0); g = 0; b = 0; break;
            case MOOD_DARK:    r = 60;  g = 0;   b = 0;   break;
            case MOOD_TITLE:
            default:           r = 255; g = 60;  b = 160; break;
        }
    }
    // CYD RGB LED is active-LOW
    digitalWrite(CYD_RGB_R, r > 100 ? LOW : HIGH);
    digitalWrite(CYD_RGB_G, g > 100 ? LOW : HIGH);
    digitalWrite(CYD_RGB_B, b > 100 ? LOW : HIGH);
#else
    if (now < s_flashUntilMs) {
        fill_solid(s_leds, LED_TOTAL, CRGB(s_flashR, s_flashG, s_flashB));
        FastLED.show();
        return;
    }

    uint8_t wave = beatsin8(22, 95, 245);
    CRGB baseA, baseB;
    switch (s_mood) {
        case MOOD_SAYORI:  baseA = CRGB(70, 175, 255);  baseB = CRGB(255, 105, 155); break;
        case MOOD_NATSUKI: baseA = CRGB(255, 95, 180);  baseB = CRGB(255, 190, 225); break;
        case MOOD_YURI:    baseA = CRGB(145, 55, 245);  baseB = CRGB(85, 30, 165);   break;
        case MOOD_MONIKA:  baseA = CRGB(40, 235, 145);  baseB = CRGB(15, 160, 110);  break;
        case MOOD_SPACE:   baseA = CRGB(20, 215, 175);  baseB = CRGB(45, 95, 210);   break;
        case MOOD_TENSION:
            wave  = beatsin8(46, 55, 230);
            baseA = CRGB(210, 45, 120);
            baseB = CRGB(110, 20, 160);
            break;
        case MOOD_GLITCH:
            for (int i = 0; i < LED_TOTAL; i++) {
                uint8_t rv = random8();
                if (rv < 45)      s_leds[i] = CRGB(255, 0, 25);
                else if (rv < 75) s_leds[i] = CRGB(255, 255, 255);
                else if (rv < 95) s_leds[i] = CRGB(0, 255, 180);
                else              s_leds[i] = CRGB(28, 0, 10);
            }
            FastLED.show();
            return;
        case MOOD_DARK:
            wave  = beatsin8(12, 18, 70);
            baseA = CRGB(140, 20, 45);
            baseB = CRGB(40, 10, 30);
            break;
        case MOOD_TITLE:
        default:
            baseA = CRGB(255, 105, 180);
            baseB = CRGB(255, 175, 215);
            break;
    }
    for (int i = 0; i < LED_TOTAL; i++) {
        uint8_t phase = beatsin8(18, 0, 255, 0, i * 22);
        CRGB c = blend(baseA, baseB, phase);
        c.nscale8_video(wave);
        s_leds[i] = c;
    }
    FastLED.show();
#endif
}
