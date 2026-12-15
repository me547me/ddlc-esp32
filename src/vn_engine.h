#pragma once

#include <Arduino.h>

enum InputAction : uint8_t {
    ACT_NONE = 0,
    ACT_SHORT_PRESS,
    ACT_LONG_PRESS,
};

void vnInit(bool sdMounted);
void vnUpdate(int potRawOption, bool potActive, bool potMoved, InputAction btnAction, bool btnHeldFast);
void vnHandleTap(int tx, int ty);
void vnToggleBossKey();
int  vnCurrentOptionCount();
