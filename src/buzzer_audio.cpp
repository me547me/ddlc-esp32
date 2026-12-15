#include "buzzer_audio.h"
#include "config.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

struct NoteStep {
    uint16_t freq;   // 0 = rest
    uint16_t ms;     // duration in ms
    int16_t bendHz;  // optional linear pitch bend target (0 = none)
};

// Piezo-tuned note frequencies (sweet spot C5..A6)
namespace N {
    static constexpr uint16_t R   = 0;
    static constexpr uint16_t G4  = 392;
    static constexpr uint16_t A4  = 440;
    static constexpr uint16_t B4  = 494;
    static constexpr uint16_t C5  = 523;
    static constexpr uint16_t Cs5 = 554;
    static constexpr uint16_t D5  = 587;
    static constexpr uint16_t Eb5 = 622;
    static constexpr uint16_t E5  = 659;
    static constexpr uint16_t F5  = 698;
    static constexpr uint16_t Fs5 = 740;
    static constexpr uint16_t G5  = 784;
    static constexpr uint16_t Gs5 = 831;
    static constexpr uint16_t A5  = 880;
    static constexpr uint16_t Bb5 = 932;
    static constexpr uint16_t B5  = 988;
    static constexpr uint16_t C6  = 1047;
    static constexpr uint16_t Cs6 = 1109;
    static constexpr uint16_t D6  = 1175;
    static constexpr uint16_t Eb6 = 1245;
    static constexpr uint16_t E6  = 1319;
    static constexpr uint16_t F6  = 1397;
    static constexpr uint16_t Fs6 = 1480;
    static constexpr uint16_t G6  = 1568;
    static constexpr uint16_t A6  = 1760;
}

// Track 1: Doki Doki Literature Club! (Main Theme - bright piano chiptune in C/G)
static const NoteStep MEL_MAIN[] = {
    {N::E5, 160, 0}, {N::G5, 160, 0}, {N::C6, 220, 0}, {N::B5, 160, 0},
    {N::A5, 220, 0}, {N::G5, 160, 0}, {N::E5, 220, 0}, {N::R, 80, 0},
    {N::F5, 160, 0}, {N::A5, 160, 0}, {N::D6, 220, 0}, {N::C6, 160, 0},
    {N::B5, 240, 0}, {N::G5, 240, 0}, {N::R, 120, 0},
    {N::E5, 160, 0}, {N::G5, 160, 0}, {N::C6, 220, 0}, {N::E6, 200, 0},
    {N::D6, 160, 0}, {N::C6, 160, 0}, {N::A5, 240, 0}, {N::G5, 180, 0},
    {N::F5, 160, 0}, {N::E5, 160, 0}, {N::D5, 200, 0}, {N::E5, 160, 0},
    {N::C5, 360, 0}, {N::R, 220, 0},
};

// Track 2: Ohayou Sayori! (Warm bouncy morning theme)
static const NoteStep MEL_OHAYOU[] = {
    {N::C5, 170, 0}, {N::E5, 170, 0}, {N::G5, 210, 0}, {N::E5, 170, 0},
    {N::F5, 170, 0}, {N::A5, 170, 0}, {N::G5, 320, 0}, {N::R, 80, 0},
    {N::D5, 170, 0}, {N::F5, 170, 0}, {N::A5, 210, 0}, {N::G5, 170, 0},
    {N::E5, 200, 0}, {N::D5, 180, 0}, {N::C5, 320, 0}, {N::R, 100, 0},
    {N::G5, 160, 0}, {N::A5, 160, 0}, {N::C6, 220, 0}, {N::A5, 160, 0},
    {N::G5, 220, 0}, {N::E5, 180, 0}, {N::D5, 220, 0}, {N::E5, 180, 0},
    {N::C5, 360, 0}, {N::R, 240, 0},
};

// Track 3: Dreams of Love and Literature (Poem game playful waltz/groove)
static const NoteStep MEL_POEM[] = {
    {N::G5, 150, 0}, {N::B5, 150, 0}, {N::D6, 220, 0}, {N::B5, 150, 0},
    {N::C6, 180, 0}, {N::A5, 180, 0}, {N::G5, 240, 0}, {N::R, 60, 0},
    {N::E5, 150, 0}, {N::G5, 150, 0}, {N::B5, 200, 0}, {N::A5, 150, 0},
    {N::G5, 180, 0}, {N::Fs5, 180, 0}, {N::D5, 260, 0}, {N::R, 90, 0},
    {N::G5, 150, 0}, {N::A5, 150, 0}, {N::B5, 200, 0}, {N::D6, 200, 0},
    {N::E6, 180, 0}, {N::D6, 180, 0}, {N::B5, 220, 0}, {N::G5, 240, 0},
    {N::A5, 160, 0}, {N::Fs5, 160, 0}, {N::G5, 340, 0}, {N::R, 160, 0},
};

// Track 4: Okay, Everyone! (Upbeat club room chatter theme)
static const NoteStep MEL_CLUB[] = {
    {N::A5, 140, 0}, {N::E5, 140, 0}, {N::A5, 140, 0}, {N::B5, 160, 0},
    {N::Cs6, 220, 0}, {N::B5, 140, 0}, {N::A5, 200, 0}, {N::R, 70, 0},
    {N::Fs5, 140, 0}, {N::A5, 140, 0}, {N::B5, 180, 0}, {N::A5, 140, 0},
    {N::Gs5, 180, 0}, {N::E5, 220, 0}, {N::R, 90, 0},
    {N::D6, 150, 0}, {N::Cs6, 150, 0}, {N::B5, 150, 0}, {N::A5, 150, 0},
    {N::B5, 200, 0}, {N::Gs5, 180, 0}, {N::A5, 320, 0}, {N::R, 180, 0},
};

// Track 5: Play With Me (Unsettling minor music-box loop)
static const NoteStep MEL_TENSION[] = {
    {N::A5, 280, 0}, {N::E5, 260, 0}, {N::F5, 280, 0}, {N::D5, 260, 0},
    {N::E5, 320, 0}, {N::Eb5, 320, 0}, {N::R, 140, 0},
    {N::A5, 280, 0}, {N::C6, 260, 0}, {N::B5, 280, 0}, {N::Gs5, 300, 0},
    {N::A5, 420, -25}, {N::R, 280, 0},
};

// Track 6: Sayo-nara (Dissonant horror music box with pitch detune & bends)
static const NoteStep MEL_HORROR[] = {
    {N::E5, 420, -18}, {N::F5, 420, 0}, {N::E5, 380, -35}, {N::R, 180, 0},
    {N::A5, 320, 0}, {N::Gs5, 360, -24}, {N::G5, 440, -40}, {N::R, 220, 0},
    {N::D5, 300, 0}, {N::Eb5, 340, 0}, {N::D5, 460, -60}, {N::R, 300, 0},
};

// Track 7: Just Monika (Space Classroom ambient pulse)
static const NoteStep MEL_MONIKA[] = {
    {N::E5, 450, 0}, {N::B5, 450, 0}, {N::Fs5, 500, 0}, {N::R, 160, 0},
    {N::D5, 450, 0}, {N::A5, 450, 0}, {N::E5, 520, 0}, {N::R, 240, 0},
    {N::G5, 420, 0}, {N::Fs5, 420, 0}, {N::E5, 600, 0}, {N::R, 350, 0},
};

// Track 8: Your Reality (Iconic ending melody in C Major)
static const NoteStep MEL_YOUR_REALITY[] = {
    {N::C5, 190, 0}, {N::D5, 190, 0}, {N::E5, 240, 0}, {N::G5, 260, 0},
    {N::E5, 220, 0}, {N::D5, 220, 0}, {N::C5, 320, 0}, {N::R, 140, 0},
    {N::C5, 190, 0}, {N::D5, 190, 0}, {N::E5, 240, 0}, {N::A5, 260, 0},
    {N::G5, 360, 0}, {N::R, 160, 0},
    {N::G5, 190, 0}, {N::A5, 190, 0}, {N::C6, 260, 0}, {N::B5, 220, 0},
    {N::G5, 220, 0}, {N::E5, 240, 0}, {N::D5, 300, 0}, {N::R, 120, 0},
    {N::F5, 200, 0}, {N::E5, 200, 0}, {N::D5, 220, 0}, {N::C5, 480, 0},
    {N::R, 320, 0},
};

static volatile BuzzerTrack s_targetTrack = TRACK_NONE;
static volatile uint8_t     s_pendingSfx  = 0;
static volatile uint8_t     s_volume      = DEFAULT_VOL;
static TaskHandle_t         s_audioTask   = nullptr;

static void buzzerTone(uint16_t freq, uint8_t duty) {
    if (freq == 0 || duty == 0 || s_volume == 0) {
        ledcWrite(BUZZER_PIN, 0);
        return;
    }
    uint32_t scaledDuty = (static_cast<uint32_t>(duty) * s_volume) / 100;
    if (scaledDuty == 0 && s_volume > 0) scaledDuty = 1;
    if (scaledDuty > 128) scaledDuty = 128;
    ledcChangeFrequency(BUZZER_PIN, freq, 8);
    ledcWrite(BUZZER_PIN, scaledDuty);
}

static void playSfxBlocking(BuzzerSfx sfx) {
    switch (sfx) {
        case SFX_HOVER:
            buzzerTone(1320, 48);
            vTaskDelay(pdMS_TO_TICKS(16));
            buzzerTone(0, 0);
            break;
        case SFX_SELECT:
            buzzerTone(1047, 72);
            vTaskDelay(pdMS_TO_TICKS(35));
            buzzerTone(1568, 72);
            vTaskDelay(pdMS_TO_TICKS(55));
            buzzerTone(0, 0);
            break;
        case SFX_BLIP:
            buzzerTone(920, 32);
            vTaskDelay(pdMS_TO_TICKS(10));
            buzzerTone(0, 0);
            break;
        case SFX_POEM_JUMP:
            buzzerTone(880, 75);
            vTaskDelay(pdMS_TO_TICKS(40));
            buzzerTone(1175, 75);
            vTaskDelay(pdMS_TO_TICKS(45));
            buzzerTone(1568, 70);
            vTaskDelay(pdMS_TO_TICKS(65));
            buzzerTone(0, 0);
            break;
        case SFX_HEARTBEAT:
            buzzerTone(140, 110);
            vTaskDelay(pdMS_TO_TICKS(55));
            buzzerTone(0, 0);
            vTaskDelay(pdMS_TO_TICKS(60));
            buzzerTone(120, 95);
            vTaskDelay(pdMS_TO_TICKS(70));
            buzzerTone(0, 0);
            break;
        case SFX_GLITCH: {
            uint32_t lfsr = 0xACE1u;
            for (int i = 0; i < 12; i++) {
                uint32_t bit = ((lfsr >> 0) ^ (lfsr >> 2) ^ (lfsr >> 3) ^ (lfsr >> 5)) & 1u;
                lfsr = (lfsr >> 1) | (bit << 15);
                uint16_t f = 220 + (lfsr % 2400);
                buzzerTone(f, 95);
                vTaskDelay(pdMS_TO_TICKS(14));
            }
            buzzerTone(0, 0);
            break;
        }
        case SFX_DELETE_CHR:
            for (int f = 1400; f >= 240; f -= 140) {
                buzzerTone(f, 90);
                vTaskDelay(pdMS_TO_TICKS(28));
            }
            buzzerTone(0, 0);
            break;
        default: break;
    }
}

static void getTrackData(BuzzerTrack tr, const NoteStep *&steps, size_t &len) {
    switch (tr) {
        case TRACK_MAIN_THEME:   steps = MEL_MAIN;         len = sizeof(MEL_MAIN) / sizeof(NoteStep); break;
        case TRACK_OHAYOU:       steps = MEL_OHAYOU;       len = sizeof(MEL_OHAYOU) / sizeof(NoteStep); break;
        case TRACK_POEM:         steps = MEL_POEM;         len = sizeof(MEL_POEM) / sizeof(NoteStep); break;
        case TRACK_CLUB:         steps = MEL_CLUB;         len = sizeof(MEL_CLUB) / sizeof(NoteStep); break;
        case TRACK_TENSION:      steps = MEL_TENSION;      len = sizeof(MEL_TENSION) / sizeof(NoteStep); break;
        case TRACK_HORROR:       steps = MEL_HORROR;       len = sizeof(MEL_HORROR) / sizeof(NoteStep); break;
        case TRACK_MONIKA:       steps = MEL_MONIKA;       len = sizeof(MEL_MONIKA) / sizeof(NoteStep); break;
        case TRACK_YOUR_REALITY: steps = MEL_YOUR_REALITY; len = sizeof(MEL_YOUR_REALITY) / sizeof(NoteStep); break;
        default:                 steps = nullptr;          len = 0; break;
    }
}

static void audioTask(void *) {
    BuzzerTrack playing = TRACK_NONE;
    const NoteStep *steps = nullptr;
    size_t len = 0;
    size_t idx = 0;

    while (true) {
        uint8_t sfx = s_pendingSfx;
        if (sfx) {
            s_pendingSfx = 0;
            playSfxBlocking(static_cast<BuzzerSfx>(sfx));
        }

        BuzzerTrack target = s_targetTrack;
        if (target != playing) {
            playing = target;
            getTrackData(playing, steps, len);
            idx = 0;
            if (!steps || len == 0) buzzerTone(0, 0);
        }

        if (!steps || len == 0 || s_volume == 0) {
            buzzerTone(0, 0);
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }

        const NoteStep &st = steps[idx];
        idx = (idx + 1) % len;

        if (st.freq == 0) {
            buzzerTone(0, 0);
            uint32_t waited = 0;
            while (waited < st.ms) {
                if (s_pendingSfx || s_targetTrack != playing) break;
                vTaskDelay(pdMS_TO_TICKS(10));
                waited += 10;
            }
            continue;
        }

        // 85% active tone with subtle envelope decay, 15% staccato gap
        uint16_t playMs = max<uint16_t>(20, (st.ms * 85) / 100);
        uint16_t gapMs  = st.ms > playMs ? st.ms - playMs : 10;
        const int slice = 15;
        uint32_t elapsed = 0;
        while (elapsed < playMs) {
            if (s_pendingSfx || s_targetTrack != playing) break;
            float prog = static_cast<float>(elapsed) / static_cast<float>(playMs);
            int32_t curFreq = static_cast<int32_t>(st.freq) + static_cast<int32_t>(st.bendHz * prog);
            if (curFreq < 80) curFreq = 80;
            uint8_t envDuty = static_cast<uint8_t>(92.0f - 46.0f * prog);
            buzzerTone(static_cast<uint16_t>(curFreq), envDuty);
            uint16_t dt = min<uint16_t>(slice, playMs - elapsed);
            vTaskDelay(pdMS_TO_TICKS(dt));
            elapsed += dt;
        }

        buzzerTone(0, 0);
        if (!s_pendingSfx && s_targetTrack == playing) {
            vTaskDelay(pdMS_TO_TICKS(gapMs));
        }
    }
}

void audioInit() {
    ledcAttach(BUZZER_PIN, 2000, 8);
    ledcWrite(BUZZER_PIN, 0);
    if (!s_audioTask) {
        xTaskCreatePinnedToCore(audioTask, "BuzzerAudio", 3072, nullptr, 1, &s_audioTask, 0);
    }
}

void audioPlayTrack(BuzzerTrack track) {
    s_targetTrack = track;
}

void audioPlaySfx(BuzzerSfx sfx) {
    s_pendingSfx = static_cast<uint8_t>(sfx);
}

void audioSetVolume(uint8_t vol) {
    if (vol > 100) vol = 100;
    s_volume = vol;
    if (vol == 0) buzzerTone(0, 0);
}

uint8_t audioGetVolume() {
    return s_volume;
}

BuzzerTrack audioCurrentTrack() {
    return s_targetTrack;
}
