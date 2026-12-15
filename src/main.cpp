#include "buzzer_audio.h"
#include "config.h"
#include "renderer.h"
#include "rgb_mood.h"
#include "vn_engine.h"
#include <Arduino.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>

#if defined(TARGET_CYD)
#include "CYD28_TouchscreenR.h"
static CYD28_TouchR s_touch(320, 240);
static SPIClass s_sdSpi(VSPI);
static uint32_t s_lastTapMs = 0;
#else
static SPIClass s_sdSpi(FSPI);
static float    s_potFilt       = 0.0f;
static bool     s_potPrimed     = false;
static int      s_lastRawRef    = -1;
#endif

static bool     s_sdOk          = false;
static int      s_lastMappedIdx = -1;
static int      s_lastOptCap    = 1;

static bool     s_btnDown       = false;
static uint32_t s_btnDownMs     = 0;
static bool     s_longFired     = false;
static uint32_t s_lastEdgeMs    = 0;

static void readInputs(
    int optCount, int &potOption, bool &potActive, bool &potMoved, InputAction &action, bool &heldFast
) {
    uint32_t now = millis();
    potOption = 0;
    potActive = false;
    potMoved  = false;
    action    = ACT_NONE;
    heldFast  = false;

#if !defined(TARGET_CYD)
    potActive = true;
    int raw = analogRead(POT_PIN);
    if (!s_potPrimed) {
        s_potFilt    = static_cast<float>(raw);
        s_lastRawRef = raw;
        s_potPrimed  = true;
    } else {
        s_potFilt = 0.80f * s_potFilt + 0.20f * static_cast<float>(raw);
    }

    int filt = static_cast<int>(s_potFilt);
    if (optCount <= 1) {
        s_lastOptCap    = 1;
        s_lastMappedIdx = 0;
    } else {
        int clamped   = constrain(filt, 60, 4035);
        int span      = 4035 - 60;
        int step      = span / optCount;
        int candidate = constrain((clamped - 60) * optCount / (span + 1), 0, optCount - 1);

        if (s_lastOptCap != optCount || s_lastMappedIdx < 0 || s_lastMappedIdx >= optCount) {
            s_lastOptCap    = optCount;
            s_lastMappedIdx = candidate;
            s_lastRawRef    = clamped;
        } else if (candidate != s_lastMappedIdx) {
            int centerDist = abs(clamped - s_lastRawRef);
            if (centerDist >= max(35, step / 4)) {
                s_lastMappedIdx = candidate;
                s_lastRawRef    = clamped;
                potMoved        = true;
            }
        }
    }
    potOption = s_lastMappedIdx;
#else
    if (s_touch.touched() && (now - s_lastTapMs >= 220)) {
        s_lastTapMs = now;
        CYD28_TS_Point p = s_touch.getPointScaled();
        int tx = constrain(320 - p.x, 0, 319);
        int ty = constrain(240 - p.y, 0, 239);
        vnHandleTap(tx, ty);
    }
#endif

    // Physical BOOT button
    bool pressedNow = (digitalRead(BTN_PIN) == LOW);
    if (pressedNow != s_btnDown && (now - s_lastEdgeMs) >= 30) {
        s_lastEdgeMs = now;
        s_btnDown    = pressedNow;
        if (pressedNow) {
            s_btnDownMs = now;
            s_longFired = false;
        } else {
#if defined(TARGET_CYD)
            // On CYD, BOOT is instant Boss Key (Hesap Makinesi)
            vnToggleBossKey();
#else
            if (!s_longFired) action = ACT_SHORT_PRESS;
#endif
        }
    }
#if !defined(TARGET_CYD)
    if (s_btnDown && !s_longFired && (now - s_btnDownMs) >= 650) {
        s_longFired = true;
        action      = ACT_LONG_PRESS;
    }
    heldFast = (s_btnDown && s_longFired && (now - s_btnDownMs) >= 1000);
#endif

    while (Serial.available()) {
        int ch = Serial.read();
        if (ch == 's' || ch == '\r' || ch == '\n') {
            action = ACT_SHORT_PRESS;
        } else if (ch == 'm' || ch == 'M') {
            action = ACT_LONG_PRESS;
        } else if (ch == 'b' || ch == 'B') {
            vnToggleBossKey();
        } else if (ch == 'n' && optCount > 1) {
            s_lastMappedIdx = (s_lastMappedIdx + 1) % optCount;
            potOption = s_lastMappedIdx;
            potActive = true;
            potMoved  = true;
        } else if (ch == 'p' && optCount > 1) {
            s_lastMappedIdx = (s_lastMappedIdx - 1 + optCount) % optCount;
            potOption = s_lastMappedIdx;
            potActive = true;
            potMoved  = true;
        }
    }
}

static void writeSdTextIfMissing(const char *path, const char *content) {
    if (SD.exists(path)) return;
    File f = SD.open(path, FILE_WRITE);
    if (!f) return;
    f.print(content);
    f.close();
}

static void copyLittleFsToSdIfMissing(const char *srcPath, const char *dstPath) {
    if (SD.exists(dstPath) || !LittleFS.exists(srcPath)) return;
    File src = LittleFS.open(srcPath, FILE_READ);
    if (!src) return;
    File dst = SD.open(dstPath, FILE_WRITE);
    if (!dst) {
        src.close();
        return;
    }
    uint8_t buf[512];
    while (src.available()) {
        size_t n = src.read(buf, sizeof(buf));
        if (n > 0) dst.write(buf, n);
    }
    dst.close();
    src.close();
}

static void provisionSdCard() {
    const char *modDir = SD.exists("/characterspng") ? "/characterspng" : "/charecterspng";
    if (!SD.exists(modDir)) SD.mkdir(modDir);
    if (!SD.exists("/ddlc")) SD.mkdir("/ddlc");
    if (!SD.exists("/ddlc/bg")) SD.mkdir("/ddlc/bg");
    if (!SD.exists("/ddlc/chr")) SD.mkdir("/ddlc/chr");
    if (!SD.exists("/ddlc/story")) SD.mkdir("/ddlc/story");

    String modGuide = String(modDir) + "/HOW_TO_MOD.txt";
    writeSdTextIfMissing(
        modGuide.c_str(),
        "DDLC ESP32 - Custom Character Photo Mod Folder (/charecterspng/)\n"
        "================================================================\n\n"
        "[EN] Drop any PNG (transparency supported!) or JPG image here to\n"
        "replace characters automatically (auto-scaled & bottom-aligned):\n"
        "  sayori.png   (or sayori.jpg)    -> replaces all Sayori sprites\n"
        "  natsuki.png  (or natsuki.jpg)   -> replaces all Natsuki sprites\n"
        "  yuri.png     (or yuri.jpg)      -> replaces all Yuri sprites\n"
        "  monika.png   (or monika.jpg)    -> replaces all Monika sprites\n\n"
        "Optional per-expression overrides (higher priority):\n"
        "  <name>_happy.png, <name>_shy.png, <name>_sad.png,\n"
        "  <name>_shocked.png, <name>_creepy.png (or .jpg)\n\n"
        "[TR] Bu klasore attigin PNG (seffaf destekli) veya JPG fotograflar\n"
        "otomatik olarak karakterlerin yerini alir ve ekrana sigdirilir.\n"
    );

    writeSdTextIfMissing(
        "/ddlc/README_SD.txt",
        "DDLC ESP32 - SD Card Asset & Modding Guide\n"
        "===========================================\n\n"
        "Folders created automatically on boot (existing files are never overwritten):\n"
        "  /ddlc/bg/             -> 320x240 baseline JPEGs (club.jpg, bedroom.jpg, space.jpg...)\n"
        "  /ddlc/chr/            -> RGB565 chroma-key .spr character sprites\n"
        "  /ddlc/story/          -> Editable .vns script file (ddlc_tr.vns)\n"
        "  /charecterspng/       -> Drop-in custom .png / .jpg character photos\n\n"
        "Script commands in ddlc_tr.vns:\n"
        "  BG <name>, SHOW <char> <expr> <left|center|right>, HIDE <char>, CLEAR,\n"
        "  SAY <speaker> | <text>, CHOICE <lbl1|txt1 ;; lbl2|txt2>, POEM,\n"
        "  MUSIC <main|ohayou|poem|club|tension|horror|monika|reality|none>,\n"
        "  MOOD <title|sayori|natsuki|yuri|monika|space|tension|glitch|dark>,\n"
        "  GLITCH <0-100>, SHAKE <frames> <amp>, FLASH <red|pink|white> <frames>,\n"
        "  LABEL <name>, JUMP <name>, DEL_CHR <char>, RESTORE_CHR <char|all>,\n"
        "  IF_CHR <char> <existsLbl> <missingLbl>, ENDING <title> | <subtitle>\n\n"
        "To auto-fill all official DDLC graphics & 4-Act script from your PC copy:\n"
        "  https://github.com/me547me/ddlc-esp32 (run tools/build_full_ddlc_pack.py)\n"
    );

    copyLittleFsToSdIfMissing(STORY_PATH, "/ddlc/story/ddlc_tr.vns");
    Serial.println("[SD] Provisioning check complete.");
}

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\n=== Doki Doki Literature Club! (TR) ===");

    pinMode(BTN_PIN, INPUT_PULLUP);
#if !defined(TARGET_CYD)
    analogReadResolution(12);
    analogSetAttenuation(ADC_11db);
#else
    s_touch.begin();
#endif

    if (!LittleFS.begin(true)) {
        Serial.println("[FS] LittleFS mount failed!");
    } else {
        Serial.printf("[FS] LittleFS total=%u used=%u\n",
                      (unsigned)LittleFS.totalBytes(), (unsigned)LittleFS.usedBytes());
    }

    s_sdSpi.begin(SD_SCLK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);
    if (SD.begin(SD_CS_PIN, s_sdSpi, 10000000)) {
        s_sdOk = true;
        Serial.println("[SD] SD card mounted.");
        provisionSdCard();
    }

    audioInit();
    rgbInit();
    rendererInit(s_sdOk);
    vnInit(s_sdOk);
}

void loop() {
    int optCount   = vnCurrentOptionCount();
    int potOpt     = 0;
    bool potAct    = false;
    bool potMoved  = false;
    InputAction act = ACT_NONE;
    bool heldFast  = false;

    readInputs(optCount, potOpt, potAct, potMoved, act, heldFast);
    vnUpdate(potOpt, potAct, potMoved, act, heldFast);
    rgbUpdate();

    delay(16);
}
