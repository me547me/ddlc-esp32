#include "vn_engine.h"
#include "buzzer_audio.h"
#include "config.h"
#include "font_tr.h"
#include "renderer.h"
#include "rgb_mood.h"
#include <FS.h>
#include <LittleFS.h>
#include <SD.h>
#include <cstring>
#include <map>
#include <vector>

enum GameScreen : uint8_t {
    SCR_TITLE = 0,
    SCR_PLAY,
    SCR_POEM,
    SCR_PAUSE,
    SCR_CHARS,
    SCR_SETTINGS,
    SCR_ENDING,
    SCR_BOSS,
};

struct SaveData {
    uint32_t magic;
    uint8_t  act;
    uint32_t pc;
    int16_t  ptsSayori;
    int16_t  ptsNatsuki;
    int16_t  ptsYuri;
    uint8_t  volume;
    uint8_t  brightness;
    uint8_t  rgbOn;
    char     bgName[24];
};

static constexpr uint32_t SAVE_MAGIC  = 0x44444C33; // 'DDL3'
static constexpr int      MAX_CHOICES = 4;

struct PoemWordDef {
    const char *word;
    uint8_t sayori;
    uint8_t natsuki;
    uint8_t yuri;
};

static const PoemWordDef POEM_BANK[] = {
    {"Gunes Isigi",  3, 2, 1}, {"Mutluluk",     3, 2, 1}, {"Tatli",        2, 3, 1},
    {"Gokkusagi",    3, 2, 1}, {"Bulutlar",     3, 1, 2}, {"Cikolata",     2, 3, 1},
    {"Gulumseme",    3, 2, 1}, {"Oyun",         2, 3, 1}, {"Sekerleme",    1, 3, 1},
    {"Kedi Yavrusu", 2, 3, 1}, {"Pembe",        2, 3, 1}, {"Kurdele",      3, 2, 1},
    {"Yildizlar",    2, 2, 3}, {"Sonbahar",     1, 1, 3}, {"Melankoli",    2, 1, 3},
    {"Sonsuzluk",    1, 1, 3}, {"Geceyarisi",   1, 1, 3}, {"Golge",        1, 1, 3},
    {"Firtina",      2, 1, 3}, {"Ruya",         2, 2, 3}, {"Huzun",        3, 1, 2},
    {"Umut",         3, 2, 2}, {"Zaman",        1, 1, 3}, {"Kalp Atisi",   3, 2, 2},
    {"Cilek",        1, 3, 1}, {"Vanilya",      1, 3, 1}, {"Hayal",        3, 2, 2},
    {"Sessizlik",    1, 1, 3}, {"Sicaklik",     3, 2, 1}, {"Ay Isigi",     1, 1, 3},
    {"Kelebek",      2, 3, 1}, {"Siir",         2, 2, 3}, {"Anilar",       3, 1, 2},
};
static constexpr int POEM_BANK_LEN = sizeof(POEM_BANK) / sizeof(POEM_BANK[0]);

static const char *CHR_NAMES[4] = {"sayori", "natsuki", "yuri", "monika"};

static File                       s_scriptFile;
static uint32_t                   s_scriptSize = 0;
static std::map<String, uint32_t> s_labels;

static GameScreen s_screen       = SCR_TITLE;
static GameScreen s_returnScr    = SCR_TITLE;
static GameScreen s_preBossScr   = SCR_TITLE;
static uint8_t    s_preBossVol   = 0;
static bool       s_preBossRgb   = false;
static bool       s_sdMounted    = false;
static uint8_t    s_act          = 1;
static uint32_t   s_pc           = 0;
static uint32_t   s_resumePc     = 0;
static int16_t    s_ptsSayori    = 0;
static int16_t    s_ptsNatsuki   = 0;
static int16_t    s_ptsYuri      = 0;
static bool       s_hasSave      = false;
static uint32_t   s_sayAutoCount = 0;

static String   s_bgName = "club";
static CharSlot s_slots[MAX_CHAR_SLOTS];
static String   s_speaker;
static String   s_fullText;
static int      s_fullChars   = 0;
static int      s_visChars    = 0;
static uint32_t s_lastTypeMs  = 0;
static bool     s_waitingLine = false;
static bool     s_waitChoice  = false;
static uint32_t s_waitUntilMs = 0;
static String   s_choiceLbls[MAX_CHOICES];
static String   s_choiceTexts[MAX_CHOICES];
static int      s_choiceCount = 0;

static int    s_titleCursor    = 0;
static int    s_pauseCursor    = 0;
static int    s_charsCursor    = 0;
static int    s_settingsCursor = 0;
static int    s_choiceCursor   = 0;
static String s_chrStatusMsg;

static String s_endTitle;
static String s_endSub;

static PoemWordView s_poemChoices[10];
static int          s_poemIndices[10];
static int          s_poemRound    = 1;
static int          s_poemCursor   = 0;
static int          s_poemHopGirl  = -1;
static uint32_t     s_poemHopUntil = 0;

static String chrFilePath(const String &name) {
    return String(CHARS_DIR) + "/" + name + ".chr";
}

static bool chrExists(const String &name) {
    return LittleFS.exists(chrFilePath(name));
}

static void writeChrFile(const String &name) {
    if (!LittleFS.exists(CHARS_DIR)) LittleFS.mkdir(CHARS_DIR);
    File f = LittleFS.open(chrFilePath(name), FILE_WRITE);
    if (!f) return;
    f.printf("DDLC-CHR:%s:OK:1\n", name.c_str());
    f.close();
}

static void restoreAllChrs() {
    for (int i = 0; i < 4; i++) writeChrFile(CHR_NAMES[i]);
}

static void ensureInitialChrs() {
    if (!LittleFS.exists(CHARS_DIR)) {
        LittleFS.mkdir(CHARS_DIR);
        restoreAllChrs();
    }
}

static void saveGameToFlash() {
    SaveData sd{};
    sd.magic      = SAVE_MAGIC;
    sd.act        = s_act;
    sd.pc         = (s_waitingLine || s_waitChoice) ? s_resumePc : s_pc;
    sd.ptsSayori  = s_ptsSayori;
    sd.ptsNatsuki = s_ptsNatsuki;
    sd.ptsYuri    = s_ptsYuri;
    sd.volume     = (s_screen == SCR_BOSS) ? s_preBossVol : audioGetVolume();
    sd.brightness = rendererGetBrightness();
    sd.rgbOn      = ((s_screen == SCR_BOSS) ? s_preBossRgb : rgbGetEnabled()) ? 1 : 0;
    std::strncpy(sd.bgName, s_bgName.c_str(), sizeof(sd.bgName) - 1);
    sd.bgName[sizeof(sd.bgName) - 1] = '\0';

    File f = LittleFS.open(SAVE_PATH, FILE_WRITE);
    if (f) {
        f.write(reinterpret_cast<const uint8_t *>(&sd), sizeof(sd));
        f.close();
        s_hasSave = true;
    }
}

static bool loadGameFromFlash(bool applyAudioDisplayOnly = false) {
    if (!LittleFS.exists(SAVE_PATH)) return false;
    File f = LittleFS.open(SAVE_PATH, FILE_READ);
    if (!f) return false;
    SaveData sd{};
    size_t n = f.read(reinterpret_cast<uint8_t *>(&sd), sizeof(sd));
    f.close();
    if (n != sizeof(sd) || sd.magic != SAVE_MAGIC) return false;

    audioSetVolume(sd.volume <= 100 ? sd.volume : DEFAULT_VOL);
    rendererSetBrightness(sd.brightness >= 15 && sd.brightness <= 100 ? sd.brightness : 90);
    rgbSetEnabled(sd.rgbOn != 0);
    if (applyAudioDisplayOnly) return true;

    s_act        = sd.act;
    s_pc         = (sd.pc <= s_scriptSize) ? sd.pc : 0;
    s_resumePc   = s_pc;
    s_ptsSayori  = sd.ptsSayori;
    s_ptsNatsuki = sd.ptsNatsuki;
    s_ptsYuri    = sd.ptsYuri;
    if (sd.bgName[0] != '\0') s_bgName = String(sd.bgName);
    return true;
}

static void clearSceneChars() {
    for (int i = 0; i < MAX_CHAR_SLOTS; i++) s_slots[i].active = false;
}

static void showSceneChar(const String &name, const String &expr, const String &posStr) {
    int pos = 1;
    if (posStr == "left" || posStr == "0") pos = 0;
    else if (posStr == "right" || posStr == "2") pos = 2;

    for (int i = 0; i < MAX_CHAR_SLOTS; i++) {
        if (s_slots[i].active && s_slots[i].name == name) {
            s_slots[i].expr = expr;
            s_slots[i].pos  = pos;
            return;
        }
    }
    for (int i = 0; i < MAX_CHAR_SLOTS; i++) {
        if (!s_slots[i].active) {
            s_slots[i].active = true;
            s_slots[i].name   = name;
            s_slots[i].expr   = expr;
            s_slots[i].pos    = pos;
            return;
        }
    }
    s_slots[0].active = true;
    s_slots[0].name   = name;
    s_slots[0].expr   = expr;
    s_slots[0].pos    = pos;
}

static void hideSceneChar(const String &name) {
    for (int i = 0; i < MAX_CHAR_SLOTS; i++) {
        if (s_slots[i].active && s_slots[i].name == name) {
            s_slots[i].active = false;
        }
    }
}

static BuzzerTrack parseTrack(const String &t) {
    if (t == "main")    return TRACK_MAIN_THEME;
    if (t == "ohayou")  return TRACK_OHAYOU;
    if (t == "poem")    return TRACK_POEM;
    if (t == "club")    return TRACK_CLUB;
    if (t == "tension") return TRACK_TENSION;
    if (t == "horror")  return TRACK_HORROR;
    if (t == "monika")  return TRACK_MONIKA;
    if (t == "reality") return TRACK_YOUR_REALITY;
    return TRACK_NONE;
}

static RgbMood parseMood(const String &m) {
    if (m == "sayori")  return MOOD_SAYORI;
    if (m == "natsuki") return MOOD_NATSUKI;
    if (m == "yuri")    return MOOD_YURI;
    if (m == "monika")  return MOOD_MONIKA;
    if (m == "space")   return MOOD_SPACE;
    if (m == "tension") return MOOD_TENSION;
    if (m == "glitch")  return MOOD_GLITCH;
    if (m == "dark")    return MOOD_DARK;
    return MOOD_TITLE;
}

static void loadScript() {
    if (s_scriptFile) s_scriptFile.close();
    s_labels.clear();
    s_scriptSize = 0;

    if (s_sdMounted && SD.exists("/ddlc/story/ddlc_tr.vns")) {
        s_scriptFile = SD.open("/ddlc/story/ddlc_tr.vns", FILE_READ);
    } else if (LittleFS.exists(STORY_PATH)) {
        s_scriptFile = LittleFS.open(STORY_PATH, FILE_READ);
    }
    if (!s_scriptFile) {
        Serial.println("[VN] Script not found!");
        return;
    }

    s_scriptSize = s_scriptFile.size();
    while (s_scriptFile.available()) {
        String ln = s_scriptFile.readStringUntil('\n');
        ln.trim();
        if (ln.startsWith("LABEL ")) {
            String lbl = ln.substring(6);
            lbl.trim();
            s_labels[lbl] = s_scriptFile.position();
        }
    }
    s_scriptFile.seek(0);
    Serial.printf("[VN] Indexed %u labels (%u bytes)\n",
                  (unsigned)s_labels.size(), (unsigned)s_scriptSize);
}

static void jumpToLabel(const String &lbl) {
    auto it = s_labels.find(lbl);
    if (it != s_labels.end()) {
        s_pc = it->second;
    } else {
        Serial.printf("[VN] Missing label: %s\n", lbl.c_str());
    }
}

static void rollPoemWords() {
    bool used[POEM_BANK_LEN] = {};
    for (int i = 0; i < 10; i++) {
        int pick = random(0, POEM_BANK_LEN);
        while (used[pick]) pick = (pick + 1) % POEM_BANK_LEN;
        used[pick] = true;
        s_poemIndices[i] = pick;
        s_poemChoices[i].word = POEM_BANK[pick].word;
    }
    s_poemCursor = 0;
}

static void splitTokens(const String &s, std::vector<String> &out) {
    out.clear();
    int i = 0;
    int len = s.length();
    while (i < len) {
        while (i < len && s[i] == ' ') i++;
        if (i >= len) break;
        int j = i;
        while (j < len && s[j] != ' ') j++;
        out.push_back(s.substring(i, j));
        i = j;
    }
}

static void runScriptUntilWait() {
    s_waitingLine = false;
    s_waitChoice  = false;
    s_choiceCount = 0;

    int guard = 0;
    while (s_scriptFile && s_pc < s_scriptSize && guard++ < 250) {
        s_resumePc = s_pc;
        s_scriptFile.seek(s_pc);
        String ln = s_scriptFile.readStringUntil('\n');
        s_pc = s_scriptFile.position();
        ln.trim();
        if (ln.isEmpty() || ln.startsWith("#") || ln.startsWith("LABEL ")) continue;

        if (ln.startsWith("SAY ")) {
            int sep = ln.indexOf('|');
            if (sep > 4) {
                s_speaker = ln.substring(4, sep);
                s_speaker.trim();
                s_fullText = ln.substring(sep + 1);
                s_fullText.trim();
            } else {
                s_speaker = "-";
                s_fullText = ln.substring(4);
                s_fullText.trim();
            }
            s_fullText.replace("\\n", "\n");
            s_fullChars   = FontTR::countChars(s_fullText.c_str());
            s_visChars    = 0;
            s_lastTypeMs  = millis();
            s_waitingLine = true;
            if ((++s_sayAutoCount % 5) == 0) saveGameToFlash();
            return;
        }
        if (ln.startsWith("CHOICE ")) {
            String rest = ln.substring(7);
            s_choiceCount = 0;
            int start = 0;
            while (start < (int)rest.length() && s_choiceCount < MAX_CHOICES) {
                int next = rest.indexOf(";;", start);
                String seg = (next < 0) ? rest.substring(start) : rest.substring(start, next);
                seg.trim();
                int bar = seg.indexOf('|');
                if (bar > 0) {
                    s_choiceLbls[s_choiceCount]  = seg.substring(0, bar);
                    s_choiceLbls[s_choiceCount].trim();
                    s_choiceTexts[s_choiceCount] = seg.substring(bar + 1);
                    s_choiceTexts[s_choiceCount].trim();
                    s_choiceCount++;
                }
                if (next < 0) break;
                start = next + 2;
            }
            if (s_choiceCount > 0) {
                s_waitChoice   = true;
                s_choiceCursor = 0;
                saveGameToFlash();
                return;
            }
            continue;
        }
        if (ln == "POEM") {
            saveGameToFlash();
            s_poemRound   = 1;
            s_poemHopGirl = -1;
            rollPoemWords();
            audioPlayTrack(TRACK_POEM);
            rgbSetMood(MOOD_TITLE);
            s_screen = SCR_POEM;
            rendererForceRedraw();
            return;
        }
        if (ln.startsWith("ENDING ")) {
            String rest = ln.substring(7);
            int bar = rest.indexOf('|');
            if (bar >= 0) {
                s_endTitle = rest.substring(0, bar);
                s_endTitle.trim();
                s_endSub = rest.substring(bar + 1);
                s_endSub.trim();
            } else {
                s_endTitle = rest;
                s_endSub   = "";
            }
            s_endSub.replace("\\n", "\n");
            s_screen = SCR_ENDING;
            rendererForceRedraw();
            return;
        }
        if (ln.startsWith("WAIT ")) {
            int ms = ln.substring(5).toInt();
            s_waitUntilMs = millis() + max(50, ms);
            return;
        }

        std::vector<String> tok;
        splitTokens(ln, tok);
        if (tok.empty()) continue;

        const String &cmd = tok[0];
        if (cmd == "BG" && tok.size() >= 2) {
            s_bgName = tok[1];
        } else if (cmd == "SHOW" && tok.size() >= 3) {
            String pos = (tok.size() >= 4) ? tok[3] : "center";
            showSceneChar(tok[1], tok[2], pos);
        } else if (cmd == "HIDE" && tok.size() >= 2) {
            hideSceneChar(tok[1]);
        } else if (cmd == "CLEAR") {
            clearSceneChars();
        } else if (cmd == "MUSIC" && tok.size() >= 2) {
            audioPlayTrack(parseTrack(tok[1]));
        } else if (cmd == "SFX" && tok.size() >= 2) {
            if      (tok[1] == "glitch") audioPlaySfx(SFX_GLITCH);
            else if (tok[1] == "heart")  audioPlaySfx(SFX_HEARTBEAT);
            else if (tok[1] == "delete") audioPlaySfx(SFX_DELETE_CHR);
            else if (tok[1] == "jump")   audioPlaySfx(SFX_POEM_JUMP);
            else                         audioPlaySfx(SFX_SELECT);
        } else if (cmd == "MOOD" && tok.size() >= 2) {
            rgbSetMood(parseMood(tok[1]));
        } else if (cmd == "GLITCH" && tok.size() >= 2) {
            rendererSetGlitch(static_cast<uint8_t>(constrain(tok[1].toInt(), 0L, 100L)));
        } else if (cmd == "SHAKE" && tok.size() >= 2) {
            int amp = (tok.size() >= 3) ? tok[2].toInt() : 5;
            rendererTriggerShake(static_cast<uint8_t>(tok[1].toInt()), static_cast<int8_t>(amp));
        } else if (cmd == "FLASH" && tok.size() >= 2) {
            uint16_t fc = TFT_WHITE;
            uint8_t rr = 255, rg = 255, rb = 255;
            if (tok[1] == "red")  { fc = TFT_RED; rr = 255; rg = 0;   rb = 0; }
            if (tok[1] == "pink") { fc = 0xFB56;  rr = 255; rg = 100; rb = 180; }
            int fr = (tok.size() >= 3) ? tok[2].toInt() : 4;
            rendererTriggerFlash(fc, fr);
            rgbFlashRgb(rr, rg, rb, 220);
        } else if (cmd == "SET_ACT" && tok.size() >= 2) {
            s_act = static_cast<uint8_t>(tok[1].toInt());
            saveGameToFlash();
        } else if (cmd == "ADD_PTS" && tok.size() >= 3) {
            int v = tok[2].toInt();
            if (tok[1] == "sayori")       s_ptsSayori += v;
            else if (tok[1] == "natsuki") s_ptsNatsuki += v;
            else if (tok[1] == "yuri")    s_ptsYuri += v;
        } else if (cmd == "JUMP_BEST" && tok.size() >= 4) {
            if (s_ptsNatsuki >= s_ptsSayori && s_ptsNatsuki >= s_ptsYuri) jumpToLabel(tok[2]);
            else if (s_ptsYuri >= s_ptsSayori && s_ptsYuri >= s_ptsNatsuki) jumpToLabel(tok[3]);
            else jumpToLabel(tok[1]);
        } else if (cmd == "DEL_CHR" && tok.size() >= 2) {
            LittleFS.remove(chrFilePath(tok[1]));
            audioPlaySfx(SFX_DELETE_CHR);
        } else if (cmd == "RESTORE_CHR" && tok.size() >= 2) {
            if (tok[1] == "all") restoreAllChrs();
            else writeChrFile(tok[1]);
        } else if (cmd == "IF_CHR" && tok.size() >= 4) {
            if (chrExists(tok[1])) jumpToLabel(tok[2]);
            else                   jumpToLabel(tok[3]);
        } else if (cmd == "JUMP" && tok.size() >= 2) {
            jumpToLabel(tok[1]);
        }
    }
}

static void startNewGame() {
    restoreAllChrs();
    s_act        = 1;
    s_pc         = 0;
    s_ptsSayori  = 0;
    s_ptsNatsuki = 0;
    s_ptsYuri    = 0;
    s_bgName     = "bedroom";
    clearSceneChars();
    rendererSetGlitch(0);
    s_screen = SCR_PLAY;
    rendererForceRedraw();
    runScriptUntilWait();
}

static void enterTitleScreen() {
    s_screen = SCR_TITLE;
    s_titleCursor = 0;
    bool act2 = (s_act == 2);
    rendererSetGlitch(act2 ? 25 : 0);
    audioPlayTrack(act2 ? TRACK_TENSION : TRACK_MAIN_THEME);
    rgbSetMood(act2 ? MOOD_GLITCH : MOOD_TITLE);
    rendererForceRedraw();
}

void vnToggleBossKey() {
    if (s_screen == SCR_BOSS) {
        audioSetVolume(s_preBossVol);
        rgbSetEnabled(s_preBossRgb);
        s_screen = s_preBossScr;
        rendererForceRedraw();
    } else {
        saveGameToFlash();
        s_preBossScr = s_screen;
        s_preBossVol = audioGetVolume();
        s_preBossRgb = rgbGetEnabled();
        audioSetVolume(0);
        rgbSetEnabled(false);
        s_screen = SCR_BOSS;
        rendererForceRedraw();
    }
}

static void activateTitleCursor() {
    audioPlaySfx(SFX_SELECT);
    if (s_titleCursor == 0) {
        startNewGame();
    } else if (s_titleCursor == 1 && s_hasSave) {
        if (loadGameFromFlash(false)) {
            clearSceneChars();
            rendererSetGlitch(s_act == 2 ? 20 : 0);
            s_screen = SCR_PLAY;
            rendererForceRedraw();
            runScriptUntilWait();
        }
    } else if (s_titleCursor == 2) {
        s_returnScr = SCR_TITLE;
        s_chrStatusMsg = "";
        s_charsCursor = 0;
        s_screen = SCR_CHARS;
        rendererForceRedraw();
    } else if (s_titleCursor == 3) {
        s_returnScr = SCR_TITLE;
        s_settingsCursor = 0;
        s_screen = SCR_SETTINGS;
        rendererForceRedraw();
    }
}

static void activatePoemWord() {
    const PoemWordDef &w = POEM_BANK[s_poemIndices[constrain(s_poemCursor, 0, 9)]];
    s_ptsSayori  += w.sayori;
    s_ptsNatsuki += w.natsuki;
    s_ptsYuri    += w.yuri;

    if (w.natsuki >= w.sayori && w.natsuki >= w.yuri) {
        s_poemHopGirl = 1;
        rgbFlashRgb(255, 95, 180, 220);
    } else if (w.yuri >= w.sayori && w.yuri >= w.natsuki) {
        s_poemHopGirl = 2;
        rgbFlashRgb(155, 65, 245, 220);
    } else {
        s_poemHopGirl = 0;
        rgbFlashRgb(75, 175, 255, 220);
    }
    s_poemHopUntil = millis() + 450;
    audioPlaySfx(SFX_POEM_JUMP);

    if (s_poemRound >= 10) {
        saveGameToFlash();
        s_screen = SCR_PLAY;
        rendererForceRedraw();
        runScriptUntilWait();
        return;
    }
    s_poemRound++;
    rollPoemWords();
    rendererForceRedraw();
}

static void activatePauseCursor() {
    audioPlaySfx(SFX_SELECT);
    if (s_pauseCursor == 0) {
        if (s_act == 3 && !chrExists("monika")) {
            jumpToLabel("act3_deleted");
            runScriptUntilWait();
        }
        s_screen = SCR_PLAY;
        rendererForceRedraw();
    } else if (s_pauseCursor == 1) {
        saveGameToFlash();
        rgbFlashRgb(40, 230, 90, 200);
        s_screen = SCR_PLAY;
        rendererForceRedraw();
    } else if (s_pauseCursor == 2) {
        s_returnScr = SCR_PAUSE;
        s_chrStatusMsg = "";
        s_charsCursor = 0;
        s_screen = SCR_CHARS;
        rendererForceRedraw();
    } else if (s_pauseCursor == 3) {
        s_returnScr = SCR_PAUSE;
        s_settingsCursor = 0;
        s_screen = SCR_SETTINGS;
        rendererForceRedraw();
    } else {
        saveGameToFlash();
        enterTitleScreen();
    }
}

static void activateCharsCursor() {
    if (s_charsCursor == 4) {
        audioPlaySfx(SFX_SELECT);
        if (s_returnScr == SCR_PAUSE && s_act == 3 && !chrExists("monika")) {
            jumpToLabel("act3_deleted");
            runScriptUntilWait();
            s_screen = SCR_PLAY;
        } else {
            s_screen = s_returnScr;
        }
        rendererForceRedraw();
        return;
    }
    String nm = CHR_NAMES[s_charsCursor];
    if (LittleFS.exists(chrFilePath(nm))) {
        LittleFS.remove(chrFilePath(nm));
        audioPlaySfx(SFX_DELETE_CHR);
        rgbFlashRgb(255, 0, 20, 280);
        s_chrStatusMsg = nm + ".chr silindi!";
    } else {
        s_chrStatusMsg = "Dosya zaten yok.";
    }
}

static void activateSettingsCursor() {
    audioPlaySfx(SFX_SELECT);
    if (s_settingsCursor == 0) {
        uint8_t v = audioGetVolume();
        v = (v >= 100) ? 0 : (v + 20);
        audioSetVolume(v);
        saveGameToFlash();
    } else if (s_settingsCursor == 1) {
        uint8_t b = rendererGetBrightness();
        b = (b >= 100) ? 20 : min(100, b + 20);
        rendererSetBrightness(b);
        saveGameToFlash();
    } else if (s_settingsCursor == 2) {
        rgbSetEnabled(!rgbGetEnabled());
        saveGameToFlash();
    } else {
        s_screen = s_returnScr;
        rendererForceRedraw();
    }
}

void vnInit(bool sdMounted) {
    s_sdMounted = sdMounted;
    ensureInitialChrs();
    loadScript();
    s_hasSave = loadGameFromFlash(true);
    enterTitleScreen();
}

int vnCurrentOptionCount() {
    switch (s_screen) {
        case SCR_TITLE:    return 4;
        case SCR_PLAY:     return s_waitChoice ? s_choiceCount : 1;
        case SCR_POEM:     return 10;
        case SCR_PAUSE:    return 5;
        case SCR_CHARS:    return 5;
        case SCR_SETTINGS: return 4;
        case SCR_ENDING:   return 1;
        case SCR_BOSS:     return 1;
        default:           return 1;
    }
}

void vnHandleTap(int tx, int ty) {
    switch (s_screen) {
        case SCR_BOSS:
            if (tx < 90 && ty < 55) vnToggleBossKey();
            break;

        case SCR_TITLE:
            if (tx <= 146 && ty >= 118 && ty < 214) {
                int idx = (ty - 118) / 24;
                if (idx >= 0 && idx < 4) {
                    s_titleCursor = idx;
                    activateTitleCursor();
                }
            }
            break;

        case SCR_PLAY:
            if (tx < 56 && ty < 24) {
                vnToggleBossKey();
                return;
            }
            if (tx > 264 && ty < 24) {
                audioPlaySfx(SFX_SELECT);
                s_pauseCursor = 0;
                s_screen = SCR_PAUSE;
                rendererForceRedraw();
                return;
            }
            if (s_waitChoice && tx >= 32 && tx <= SCREEN_W - 32) {
                int startY = (s_choiceCount >= 4) ? 32 : 46;
                for (int i = 0; i < s_choiceCount; i++) {
                    int cy = startY + i * 28;
                    if (ty >= cy && ty <= cy + 24) {
                        s_choiceCursor = i;
                        audioPlaySfx(SFX_SELECT);
                        String tgt = s_choiceLbls[i];
                        s_waitChoice = false;
                        jumpToLabel(tgt);
                        runScriptUntilWait();
                        return;
                    }
                }
            }
            if (s_waitingLine) {
                if (s_visChars < s_fullChars) {
                    s_visChars = s_fullChars;
                } else {
                    audioPlaySfx(SFX_HOVER);
                    runScriptUntilWait();
                }
            }
            break;

        case SCR_POEM:
            if (tx < 56 && ty < 24) {
                vnToggleBossKey();
                return;
            }
            if (tx > 264 && ty < 24) {
                audioPlaySfx(SFX_SELECT);
                s_pauseCursor = 0;
                s_screen = SCR_PAUSE;
                rendererForceRedraw();
                return;
            }
            if (ty >= 30 && ty <= 176) {
                int col = (tx < 168) ? 0 : 1;
                int row = constrain((ty - 30) / 28, 0, 4);
                s_poemCursor = col * 5 + row;
                activatePoemWord();
            }
            break;

        case SCR_PAUSE:
            if (tx >= 48 && tx <= SCREEN_W - 48 && ty >= 66 && ty < 186) {
                s_pauseCursor = constrain((ty - 66) / 24, 0, 4);
                activatePauseCursor();
            } else if (ty < 34 || ty > 204) {
                s_screen = SCR_PLAY;
                rendererForceRedraw();
            }
            break;

        case SCR_CHARS:
            if (ty >= 36 && ty < 176) {
                s_charsCursor = constrain((ty - 36) / 28, 0, 4);
                activateCharsCursor();
            }
            break;

        case SCR_SETTINGS:
            if (ty >= 56 && ty < 192) {
                s_settingsCursor = constrain((ty - 56) / 34, 0, 3);
                activateSettingsCursor();
            }
            break;

        case SCR_ENDING:
            audioPlaySfx(SFX_SELECT);
            LittleFS.remove(SAVE_PATH);
            s_hasSave = false;
            restoreAllChrs();
            s_act = 1;
            enterTitleScreen();
            break;
    }
}

void vnUpdate(int potRawOption, bool potActive, bool potMoved, InputAction btnAction, bool btnHeldFast) {
    uint32_t now = millis();

    if (potActive && potMoved && s_screen != SCR_BOSS) {
        bool tick = false;
        switch (s_screen) {
            case SCR_TITLE:    tick = (s_titleCursor    != potRawOption); s_titleCursor    = potRawOption; break;
            case SCR_PLAY:
                if (s_waitChoice && s_choiceCursor != potRawOption) {
                    s_choiceCursor = potRawOption;
                    tick = true;
                }
                break;
            case SCR_POEM:     tick = (s_poemCursor     != potRawOption); s_poemCursor     = potRawOption; break;
            case SCR_PAUSE:    tick = (s_pauseCursor    != potRawOption); s_pauseCursor    = potRawOption; break;
            case SCR_CHARS:    tick = (s_charsCursor    != potRawOption); s_charsCursor    = potRawOption; break;
            case SCR_SETTINGS: tick = (s_settingsCursor != potRawOption); s_settingsCursor = potRawOption; break;
            default: break;
        }
        if (tick) audioPlaySfx(SFX_HOVER);
    }

    switch (s_screen) {
        case SCR_BOSS:
            if (btnAction == ACT_SHORT_PRESS || btnAction == ACT_LONG_PRESS) {
                vnToggleBossKey();
                return;
            }
            rendererDrawBossScreen();
            break;

        case SCR_TITLE:
            if (btnAction == ACT_SHORT_PRESS) {
                activateTitleCursor();
                return;
            }
            rendererDrawTitleScreen(s_titleCursor, s_hasSave, s_act, s_act == 2);
            break;

        case SCR_PLAY: {
            if (btnAction == ACT_LONG_PRESS) {
                audioPlaySfx(SFX_SELECT);
                s_pauseCursor = 0;
                s_screen = SCR_PAUSE;
                rendererForceRedraw();
                break;
            }
            if (s_waitUntilMs > 0) {
                if (now >= s_waitUntilMs) {
                    s_waitUntilMs = 0;
                    runScriptUntilWait();
                }
                rendererDrawScene(s_bgName, s_slots, "", "", false, s_act, nullptr, 0, 0);
                break;
            }
            if (!s_waitingLine && !s_waitChoice) runScriptUntilWait();

            if (s_waitingLine) {
                bool done = (s_visChars >= s_fullChars);
                if (!done && (now - s_lastTypeMs >= 20 || btnHeldFast)) {
                    s_lastTypeMs = now;
                    s_visChars = min(s_fullChars, s_visChars + (btnHeldFast ? 4 : 1));
                    if (!btnHeldFast && (s_visChars % 3 == 1)) audioPlaySfx(SFX_BLIP);
                    done = (s_visChars >= s_fullChars);
                }
                if (btnAction == ACT_SHORT_PRESS) {
                    if (!done) s_visChars = s_fullChars;
                    else { audioPlaySfx(SFX_HOVER); runScriptUntilWait(); }
                } else if (done && btnHeldFast) {
                    runScriptUntilWait();
                }
            } else if (s_waitChoice) {
                if (btnAction == ACT_SHORT_PRESS && s_choiceCursor < s_choiceCount) {
                    audioPlaySfx(SFX_SELECT);
                    String tgt = s_choiceLbls[s_choiceCursor];
                    s_waitChoice = false;
                    jumpToLabel(tgt);
                    runScriptUntilWait();
                }
            }

            String vis = FontTR::utf8Prefix(s_fullText, s_visChars);
            rendererDrawScene(
                s_bgName,
                s_slots,
                s_speaker,
                vis,
                s_visChars >= s_fullChars,
                s_act,
                s_waitChoice ? s_choiceTexts : nullptr,
                s_waitChoice ? s_choiceCount : 0,
                s_choiceCursor
            );
            break;
        }

        case SCR_POEM:
            if (btnAction == ACT_LONG_PRESS) {
                audioPlaySfx(SFX_SELECT);
                s_pauseCursor = 0;
                s_screen = SCR_PAUSE;
                rendererForceRedraw();
                break;
            }
            if (btnAction == ACT_SHORT_PRESS) {
                activatePoemWord();
                return;
            }
            rendererDrawPoemScreen(s_poemChoices, s_poemCursor, s_poemRound, 10, s_poemHopGirl, s_poemHopUntil);
            break;

        case SCR_PAUSE:
            if (btnAction == ACT_SHORT_PRESS) {
                activatePauseCursor();
                return;
            }
            rendererDrawPauseMenu(s_pauseCursor, s_act);
            break;

        case SCR_CHARS: {
            bool ex[4];
            uint32_t sz[4];
            String nm[4];
            for (int i = 0; i < 4; i++) {
                nm[i] = CHR_NAMES[i];
                ex[i] = LittleFS.exists(chrFilePath(nm[i]));
                sz[i] = 0;
                if (ex[i]) {
                    File f = LittleFS.open(chrFilePath(nm[i]), FILE_READ);
                    if (f) { sz[i] = f.size(); f.close(); }
                }
            }
            if (btnAction == ACT_SHORT_PRESS) {
                activateCharsCursor();
                return;
            }
            rendererDrawCharsMenu(nm, ex, sz, s_charsCursor, s_chrStatusMsg);
            break;
        }

        case SCR_SETTINGS:
            if (btnAction == ACT_SHORT_PRESS) {
                activateSettingsCursor();
                return;
            }
            rendererDrawSettingsMenu(s_settingsCursor, audioGetVolume(), rendererGetBrightness(), rgbGetEnabled());
            break;

        case SCR_ENDING:
            if (btnAction == ACT_SHORT_PRESS) {
                audioPlaySfx(SFX_SELECT);
                LittleFS.remove(SAVE_PATH);
                s_hasSave = false;
                restoreAllChrs();
                s_act = 1;
                enterTitleScreen();
                return;
            }
            rendererDrawEndingScreen(s_endTitle, s_endSub, true);
            break;
    }
}
