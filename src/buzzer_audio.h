#pragma once

#include <Arduino.h>

enum BuzzerTrack : uint8_t {
    TRACK_NONE = 0,
    TRACK_MAIN_THEME,
    TRACK_OHAYOU,
    TRACK_POEM,
    TRACK_CLUB,
    TRACK_TENSION,
    TRACK_HORROR,
    TRACK_MONIKA,
    TRACK_YOUR_REALITY,
};

enum BuzzerSfx : uint8_t {
    SFX_HOVER = 1,
    SFX_SELECT,
    SFX_BLIP,
    SFX_POEM_JUMP,
    SFX_HEARTBEAT,
    SFX_GLITCH,
    SFX_DELETE_CHR,
};

void audioInit();
void audioPlayTrack(BuzzerTrack track);
void audioPlaySfx(BuzzerSfx sfx);
void audioSetVolume(uint8_t vol); // 0..100
uint8_t audioGetVolume();
BuzzerTrack audioCurrentTrack();
