#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

int s_aud_tab = 0; // 0=VISUALIZER + REC, 1=CYBER SYNTH
int s_octave = 1;  // 0=LOW (0.5x), 1=MID (1.0x), 2=HIGH (2.0x)
lv_obj_t *s_pan_viz = nullptr;
lv_obj_t *s_pan_syn = nullptr;
lv_obj_t *s_bars[SpectrumSnapshot::BANDS] = {};
lv_obj_t *s_info_lbl = nullptr;
lv_obj_t *s_rec_lbl = nullptr;
lv_obj_t *s_oct_lbl = nullptr;
std::string s_last_wav;

constexpr float BASE_NOTES[8] = {261.63f, 293.66f, 329.63f, 349.23f, 392.00f, 440.00f, 493.88f, 523.25f};
constexpr const char *NOTE_NAMES[8] = {"C", "D", "E", "F", "G", "A", "B", "C+"};
constexpr uint32_t NOTE_COLS[8] = {0xFF2A55, 0xFF7700, 0xFFB000, 0x00FF88, 0x00F0FF, 0x4488FF, 0xB86BFF, 0xFF44CC};

void setAudTab(int t)
{
    s_aud_tab = t;
    if (!s_pan_viz || !s_pan_syn) return;
    if (t == 0) {
        lv_obj_remove_flag(s_pan_viz, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_pan_syn, LV_OBJ_FLAG_HIDDEN);
        AudioEngine::instance().startSpectrum();
    } else {
        lv_obj_add_flag(s_pan_viz, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_pan_syn, LV_OBJ_FLAG_HIDDEN);
        AudioEngine::instance().stopSpectrum();
        AudioEngine::instance().stopRecordingToFile();
    }
}

void onAudTabClick(lv_event_t *e)
{
    int t = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    setAudTab(t);
}

void refreshAudioUi(lv_timer_t *)
{
    if (s_aud_tab != 0 || !s_info_lbl) return;
    auto &aud = AudioEngine::instance();

    if (aud.isRecordingToFile()) {
        uint32_t ms = aud.getRecordedMs();
        lv_label_set_text_fmt(s_info_lbl, "RECORDING WAV: %02lu:%02lu.%lu",
                              static_cast<unsigned long>(ms / 60000),
                              static_cast<unsigned long>((ms / 1000) % 60),
                              static_cast<unsigned long>((ms % 1000) / 100));
        lv_obj_set_style_text_color(s_info_lbl, lv_color_hex(COL_RED), LV_PART_MAIN);
        if (s_rec_lbl) lv_label_set_text(s_rec_lbl, "STOP REC");
        int lvl = static_cast<int>(aud.getLiveMicLevel() * 100.0f);
        for (int i = 0; i < SpectrumSnapshot::BANDS; ++i) {
            int wave = (lvl * (100 - std::abs(i - 16) * 4)) / 100;
            lv_bar_set_value(s_bars[i], wave > 0 ? wave : 0, LV_ANIM_OFF);
        }
    } else {
        auto sp = aud.getSpectrum();
        lv_label_set_text_fmt(s_info_lbl, "SPL: %5.1f dBFS   PEAK: %5.0f Hz",
                              sp.spl_db, sp.dominant_hz);
        lv_obj_set_style_text_color(s_info_lbl, lv_color_hex(accentPrimary()), LV_PART_MAIN);
        if (s_rec_lbl) lv_label_set_text(s_rec_lbl, "REC WAV");
        for (int i = 0; i < SpectrumSnapshot::BANDS; ++i) {
            int val = static_cast<int>(sp.bands_norm[i] * 100.0f);
            lv_bar_set_value(s_bars[i], val, LV_ANIM_OFF);
        }
    }
}

void onRecToggle(lv_event_t *)
{
    auto &aud = AudioEngine::instance();
    BoardHal::instance().haptic(HapticPattern::Click);
    if (aud.isRecordingToFile()) {
        aud.stopRecordingToFile();
        UiManager::instance().showToast("Saved: " + s_last_wav, COL_GREEN);
        aud.startSpectrum();
    } else {
        time_t now = time(nullptr);
        struct tm t = {};
        localtime_r(&now, &t);
        char path[96];
        std::string root = BoardHal::instance().getDataRoot();
        bool sd = BoardHal::instance().getStorage().sd_mounted;
        std::snprintf(path, sizeof(path), "%s%srec_%04d%02d%02d_%02d%02d%02d.wav",
                      root.c_str(), sd ? "/recordings/" : "/",
                      t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
        s_last_wav = path;
        aud.startRecordingToFile(s_last_wav);
    }
}

void onPlayLast(lv_event_t *)
{
    if (s_last_wav.empty()) {
        UiManager::instance().showToast("Record a WAV clip first!", COL_AMBER);
        return;
    }
    BoardHal::instance().haptic(HapticPattern::Click);
    AudioEngine::instance().stopSpectrum();
    AudioEngine::instance().playWavFile(s_last_wav);
    AudioEngine::instance().startSpectrum();
}

void onSynthKey(lv_event_t *e)
{
    int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx < 0 || idx >= 8) return;
    float mult = (s_octave == 0) ? 0.5f : ((s_octave == 2) ? 2.0f : 1.0f);
    BoardHal::instance().hapticPulseMs(15);
    AudioEngine::instance().playBeepAsync(BASE_NOTES[idx] * mult, 180);
}

void onCycleOctave(lv_event_t *)
{
    s_octave = (s_octave + 1) % 3;
    BoardHal::instance().haptic(HapticPattern::Click);
    if (s_oct_lbl) {
        const char *lbls[3] = {"OCTAVE: LOW (C3)", "OCTAVE: MID (C4)", "OCTAVE: HIGH (C5)"};
        lv_label_set_text(s_oct_lbl, lbls[s_octave]);
    }
}

void onArpDemo(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Success);
    const float notes[6] = {261.63f, 329.63f, 392.00f, 523.25f, 659.25f, 783.99f};
    for (float hz : notes) {
        AudioEngine::instance().playBeepAsync(hz, 95);
    }
}

void onVolSlider(lv_event_t *e)
{
    lv_obj_t *sl = static_cast<lv_obj_t *>(lv_event_get_target(e));
    int v = static_cast<int>(lv_slider_get_value(sl));
    AudioEngine::instance().setVolume(v);
    auto cfg = ConfigStore::instance().get();
    cfg.speaker_volume = v;
    ConfigStore::instance().update(cfg);
}

void onExitAudio()
{
    AudioEngine::instance().stopSpectrum();
    AudioEngine::instance().stopRecordingToFile();
    s_pan_viz = s_pan_syn = s_info_lbl = s_rec_lbl = s_oct_lbl = nullptr;
    for (auto &b : s_bars) b = nullptr;
}

} // namespace

AppScreen buildAudioLabApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 10, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t0 = makeButton(root, "VISUALIZER + REC", 188, 38, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t0, 0, 0);
    lv_obj_add_event_cb(t0, onAudTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *t1 = makeButton(root, "CYBER SYNTH", 188, 38, COL_PURPLE, 0x1A102E, &lv_font_montserrat_14);
    lv_obj_set_pos(t1, 202, 0);
    lv_obj_add_event_cb(t1, onAudTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    // === PANEL 0: 32-BAND VISUALIZER + WAV RECORDER ===
    s_pan_viz = lv_obj_create(root);
    lv_obj_set_size(s_pan_viz, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_viz, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_viz, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_viz, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_viz, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_viz, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *scard = makeCard(s_pan_viz, SCREEN_W - 20, 224, COL_CYAN);
    lv_obj_set_pos(scard, 0, 0);

    s_info_lbl = makeLabel(scard, "SPL: -80.0 dBFS   PEAK: 0 Hz", &lv_font_montserrat_14, COL_CYAN);
    lv_obj_set_pos(s_info_lbl, 0, 0);

    for (int i = 0; i < SpectrumSnapshot::BANDS; ++i) {
        s_bars[i] = lv_bar_create(scard);
        lv_obj_set_size(s_bars[i], 8, 174);
        lv_obj_set_pos(s_bars[i], 2 + i * 11, 28);
        lv_bar_set_range(s_bars[i], 0, 100);
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(0x0E1622), LV_PART_MAIN);
        uint32_t col = (i < 8) ? COL_GREEN : ((i < 16) ? COL_CYAN : ((i < 24) ? COL_PURPLE : COL_RED));
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(col), LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_bars[i], 2, LV_PART_MAIN);
        lv_obj_set_style_radius(s_bars[i], 2, LV_PART_INDICATOR);
    }

    lv_obj_t *b_rec = lv_button_create(s_pan_viz);
    lv_obj_set_size(b_rec, 188, 56);
    lv_obj_set_pos(b_rec, 0, 236);
    lv_obj_set_style_bg_color(b_rec, lv_color_hex(0x280B14), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_rec, lv_color_hex(COL_RED), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_rec, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b_rec, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(b_rec, onRecToggle, LV_EVENT_CLICKED, nullptr);
    s_rec_lbl = makeLabel(b_rec, "REC WAV", &lv_font_montserrat_16, COL_RED);
    lv_obj_center(s_rec_lbl);

    lv_obj_t *b_play = makeButton(s_pan_viz, "PLAY LAST", 188, 56, COL_GREEN, 0x0A2418, &lv_font_montserrat_16);
    lv_obj_set_pos(b_play, 202, 236);
    lv_obj_add_event_cb(b_play, onPlayLast, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *vcard = makeCard(s_pan_viz, SCREEN_W - 20, 62, COL_BORDER);
    lv_obj_set_pos(vcard, 0, 304);
    lv_obj_t *vl = makeLabel(vcard, "SPEAKER VOL", &lv_font_montserrat_12, COL_MUTED);
    lv_obj_align(vl, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *vsl = lv_slider_create(vcard);
    lv_obj_set_size(vsl, 240, 12);
    lv_obj_align(vsl, LV_ALIGN_RIGHT_MID, -6, 0);
    lv_slider_set_range(vsl, 0, 100);
    lv_slider_set_value(vsl, AudioEngine::instance().getVolume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vsl, lv_color_hex(0x1B2738), LV_PART_MAIN);
    lv_obj_set_style_bg_color(vsl, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_add_event_cb(vsl, onVolSlider, LV_EVENT_RELEASED, nullptr);

    // === PANEL 1: 8-KEY TOUCH CYBER SYNTH ===
    s_pan_syn = lv_obj_create(root);
    lv_obj_set_size(s_pan_syn, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_syn, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_syn, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_syn, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_syn, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_syn, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *b_oct = lv_button_create(s_pan_syn);
    lv_obj_set_size(b_oct, 210, 46);
    lv_obj_set_pos(b_oct, 0, 0);
    lv_obj_set_style_bg_color(b_oct, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_oct, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_oct, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b_oct, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(b_oct, onCycleOctave, LV_EVENT_CLICKED, nullptr);
    s_oct_lbl = makeLabel(b_oct, "OCTAVE: MID (C4)", &lv_font_montserrat_14, COL_AMBER);
    lv_obj_center(s_oct_lbl);

    lv_obj_t *b_arp = makeButton(s_pan_syn, "CYBER ARP!", 168, 46, COL_GREEN, 0x0A2418, &lv_font_montserrat_14);
    lv_obj_set_pos(b_arp, 222, 0);
    lv_obj_add_event_cb(b_arp, onArpDemo, LV_EVENT_CLICKED, nullptr);

    // 2 Rows x 4 Giant Neon Synth Pads
    for (int i = 0; i < 8; ++i) {
        int col = i % 4;
        int row = i / 4;
        lv_obj_t *k = makeButton(s_pan_syn, NOTE_NAMES[i], 90, 146, NOTE_COLS[i], 0x0D1422, &lv_font_montserrat_28);
        lv_obj_set_pos(k, col * 100, 58 + row * 160);
        lv_obj_add_event_cb(k, onSynthKey, LV_EVENT_PRESSED, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
    }

    setAudTab(0);
    lv_timer_t *tmr = lv_timer_create(refreshAudioUi, 80, nullptr);
    return {root, tmr, onExitAudio};
}

} // namespace cipher::ui
