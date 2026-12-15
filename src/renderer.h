#pragma once

#include <Arduino.h>
#include <TFT_eSPI.h>

static constexpr int MAX_CHAR_SLOTS = 3;

struct CharSlot {
    String name; // "sayori", "natsuki", "yuri", "monika"
    String expr; // "happy", "shy", "sad", "shocked", "creepy", "glitch"
    int    pos;  // 0=left, 1=center, 2=right
    bool   active = false;
};

struct PoemWordView {
    const char *word;
};

void rendererInit(bool sdMounted);
void rendererSetSdMounted(bool sdMounted);
void rendererSetBrightness(uint8_t pct);
uint8_t rendererGetBrightness();
void rendererForceRedraw();

void rendererTriggerShake(uint8_t frames, int8_t amp = 5);
void rendererTriggerFlash(uint16_t color, uint8_t frames = 5);
void rendererSetGlitch(uint8_t intensity);

void rendererDrawTitleScreen(
    int cursor, bool hasSave, uint8_t act, bool glitchMode
);

void rendererDrawScene(
    const String &bgName,
    const CharSlot slots[MAX_CHAR_SLOTS],
    const String &speaker,
    const String &visibleText,
    bool textComplete,
    uint8_t act,
    const String choices[],
    int choiceCount,
    int choiceCursor
);

void rendererDrawPoemScreen(
    const PoemWordView words[10],
    int cursor,
    int roundNum,
    int totalRounds,
    int hopGirl,      // -1 none, 0=sayori, 1=natsuki, 2=yuri
    uint32_t hopUntilMs
);

void rendererDrawPauseMenu(int cursor, uint8_t act);
void rendererDrawCharsMenu(
    const String names[4],
    const bool exists[4],
    const uint32_t sizes[4],
    int cursor,
    const String &statusMsg
);
void rendererDrawSettingsMenu(int cursor, uint8_t vol, uint8_t bright, bool rgbOn);
void rendererDrawEndingScreen(const String &title, const String &sub, bool resetSelected);
void rendererDrawBossScreen();
