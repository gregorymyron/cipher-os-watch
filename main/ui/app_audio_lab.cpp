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

int s_aud_tab = 0; // 0=MIC + REC, 1=SYNTH
int s_octave = 1;  // 0=LOW, 1=MID, 2=HIGH
lv_obj_t *s_tab_btns[2] = {};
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
    setTabActive(s_tab_btns[0], t == 0, COL_CYAN);
    setTabActive(s_tab_btns[1], t == 1, COL_PURPLE);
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

    if (aud.isPlayingFile()) {
        lv_label_set_text(s_info_lbl, "PLAYING AUDIO CLIP...");
        lv_obj_set_style_text_color(s_info_lbl, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    } else if (aud.isRecordingToFile()) {
        uint32_t ms = aud.getRecordedMs();
        lv_label_set_text_fmt(s_info_lbl, "REC %02lu:%02lu.%lu",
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
        lv_label_set_text_fmt(s_info_lbl, "%4.0f dB   Peak %4.0f Hz", sp.spl_db, sp.dominant_hz);
        lv_obj_set_style_text_color(s_info_lbl, lv_color_hex(accentPrimary()), LV_PART_MAIN);
        if (s_rec_lbl) lv_label_set_text(s_rec_lbl, "RECORD");
        for (int i = 0; i < SpectrumSnapshot::BANDS; ++i) {
            lv_bar_set_value(s_bars[i], static_cast<int>(sp.bands_norm[i] * 100.0f), LV_ANIM_OFF);
        }
    }
}

void onRecToggle(lv_event_t *)
{
    auto &aud = AudioEngine::instance();
    BoardHal::instance().haptic(HapticPattern::Click);
    if (aud.isRecordingToFile()) {
        aud.stopRecordingToFile();
        UiManager::instance().showToast("Saved WAV clip!", COL_GREEN);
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
    if (AudioEngine::instance().playWavFileAsync(s_last_wav, true) == ESP_OK) {
        UiManager::instance().showToast("Playing recording...", COL_GREEN);
    } else {
        UiManager::instance().showToast("Already playing", COL_AMBER);
    }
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
        const char *lbls[3] = {"OCTAVE: LOW", "OCTAVE: MID", "OCTAVE: HIGH"};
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
    UiManager::instance().showToast("Volume: " + std::to_string(v) + "%", COL_GREEN);
}

void onExitAudio()
{
    AudioEngine::instance().stopSpectrum();
    AudioEngine::instance().stopRecordingToFile();
    s_tab_btns[0] = s_tab_btns[1] = nullptr;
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
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(root, 6, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    s_tab_btns[0] = makeButton(root, "MIC + REC", 185, 46, COL_CYAN, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[0], 0, 0);
    lv_obj_add_event_cb(s_tab_btns[0], onAudTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    s_tab_btns[1] = makeButton(root, "SYNTH", 185, 46, COL_PURPLE, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[1], 197, 0);
    lv_obj_add_event_cb(s_tab_btns[1], onAudTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    // === PANEL 0: 32-BAND SPECTRUM + RECORDER ===
    s_pan_viz = lv_obj_create(root);
    lv_obj_set_size(s_pan_viz, CONTENT_W, BODY_H - 60);
    lv_obj_set_pos(s_pan_viz, 0, 52);
    lv_obj_set_style_bg_opa(s_pan_viz, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_viz, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_viz, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_viz, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *scard = makeCard(s_pan_viz, CONTENT_W, 184, COL_CYAN);
    lv_obj_set_pos(scard, 0, 0);

    s_info_lbl = makeLabel(scard, "-80 dB   Peak 0 Hz", fontCaption(), COL_CYAN);
    lv_obj_set_pos(s_info_lbl, 0, -2);

    for (int i = 0; i < SpectrumSnapshot::BANDS; ++i) {
        s_bars[i] = lv_bar_create(scard);
        lv_obj_set_size(s_bars[i], 8, 130);
        lv_obj_set_pos(s_bars[i], 2 + i * 11, 28);
        lv_bar_set_range(s_bars[i], 0, 100);
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(0x0E1622), LV_PART_MAIN);
        uint32_t col = (i < 8) ? COL_GREEN : ((i < 16) ? COL_CYAN : ((i < 24) ? COL_PURPLE : COL_RED));
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(col), LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_bars[i], 2, LV_PART_MAIN);
        lv_obj_set_style_radius(s_bars[i], 2, LV_PART_INDICATOR);
    }

    lv_obj_t *b_rec = lv_button_create(s_pan_viz);
    lv_obj_set_size(b_rec, 185, 54);
    lv_obj_set_pos(b_rec, 0, 194);
    lv_obj_set_style_bg_color(b_rec, lv_color_hex(0x280B14), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_rec, lv_color_hex(COL_RED), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_rec, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(b_rec, 12, LV_PART_MAIN);
    lv_obj_add_event_cb(b_rec, onRecToggle, LV_EVENT_CLICKED, nullptr);
    s_rec_lbl = makeLabel(b_rec, "RECORD", fontBtn(), COL_RED);
    lv_obj_center(s_rec_lbl);

    lv_obj_t *b_play = makeButton(s_pan_viz, "PLAY", 185, 54, COL_GREEN, 0x0A2418, fontBtn());
    lv_obj_set_pos(b_play, 197, 194);
    lv_obj_add_event_cb(b_play, onPlayLast, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *vcard = makeCard(s_pan_viz, CONTENT_W - 12, 60, COL_BORDER);
    lv_obj_align(vcard, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_t *vl = makeLabel(vcard, "VOL", fontBody(), COL_MUTED);
    lv_obj_align(vl, LV_ALIGN_LEFT_MID, 2, 0);

    lv_obj_t *vsl = lv_slider_create(vcard);
    lv_obj_set_size(vsl, 260, 16);
    lv_obj_align(vsl, LV_ALIGN_RIGHT_MID, -6, 0);
    lv_slider_set_range(vsl, 0, 100);
    lv_slider_set_value(vsl, AudioEngine::instance().getVolume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vsl, lv_color_hex(0x1B2738), LV_PART_MAIN);
    lv_obj_set_style_bg_color(vsl, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(vsl, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(vsl, onVolSlider, LV_EVENT_RELEASED, nullptr);

    // === PANEL 1: 8-KEY CYBER SYNTH ===
    s_pan_syn = lv_obj_create(root);
    lv_obj_set_size(s_pan_syn, CONTENT_W, BODY_H - 60);
    lv_obj_set_pos(s_pan_syn, 0, 52);
    lv_obj_set_style_bg_opa(s_pan_syn, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_syn, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_syn, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_syn, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *b_oct = lv_button_create(s_pan_syn);
    lv_obj_set_size(b_oct, 210, 48);
    lv_obj_set_pos(b_oct, 0, 0);
    lv_obj_set_style_bg_color(b_oct, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_oct, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_oct, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(b_oct, 12, LV_PART_MAIN);
    lv_obj_add_event_cb(b_oct, onCycleOctave, LV_EVENT_CLICKED, nullptr);
    s_oct_lbl = makeLabel(b_oct, "OCTAVE: MID", fontBody(), COL_AMBER);
    lv_obj_center(s_oct_lbl);

    lv_obj_t *b_arp = makeButton(s_pan_syn, "DEMO", 160, 48, COL_GREEN, 0x0A2418, fontBody());
    lv_obj_set_pos(b_arp, 222, 0);
    lv_obj_add_event_cb(b_arp, onArpDemo, LV_EVENT_CLICKED, nullptr);

    for (int i = 0; i < 8; ++i) {
        int col = i % 4;
        int row = i / 4;
        lv_obj_t *k = makeButton(s_pan_syn, NOTE_NAMES[i], 88, 126, NOTE_COLS[i], 0x0D1422, fontMetric());
        lv_obj_set_pos(k, 4 + col * 95, 58 + row * 136);
        lv_obj_add_event_cb(k, onSynthKey, LV_EVENT_PRESSED, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
    }

    setAudTab(0);
    lv_timer_t *tmr = lv_timer_create(refreshAudioUi, 80, nullptr);
    return {root, tmr, onExitAudio};
}

} // namespace cipher::ui
