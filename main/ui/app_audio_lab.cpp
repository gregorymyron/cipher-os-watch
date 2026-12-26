#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <ctime>
#include <string>

#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_bars[SpectrumSnapshot::BANDS] = {};
lv_obj_t *s_info_lbl = nullptr;
lv_obj_t *s_rec_lbl = nullptr;
std::string s_last_wav;

void refreshAudioUi(lv_timer_t *)
{
    if (!s_info_lbl) return;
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
        lv_obj_set_style_text_color(s_info_lbl, lv_color_hex(COL_CYAN), LV_PART_MAIN);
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

void onToneBtn(lv_event_t *e)
{
    int hz = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    AudioEngine::instance().stopSpectrum();
    if (hz == 0) AudioEngine::instance().playChime(true);
    else AudioEngine::instance().playTone(static_cast<float>(hz), 350);
    AudioEngine::instance().startSpectrum();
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
    s_info_lbl = s_rec_lbl = nullptr;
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

    // 32-band FFT Spectrum Canvas Card
    lv_obj_t *scard = makeCard(root, SCREEN_W - 20, 224, COL_CYAN);
    lv_obj_set_pos(scard, 0, 0);

    s_info_lbl = makeLabel(scard, "SPL: -80.0 dBFS   PEAK: 0 Hz", &lv_font_montserrat_14, COL_CYAN);
    lv_obj_set_pos(s_info_lbl, 0, 0);

    for (int i = 0; i < SpectrumSnapshot::BANDS; ++i) {
        s_bars[i] = lv_bar_create(scard);
        lv_obj_set_size(s_bars[i], 8, 174);
        lv_obj_set_pos(s_bars[i], 2 + i * 11, 28);
        lv_bar_set_range(s_bars[i], 0, 100);
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(0x0E1622), LV_PART_MAIN);
        uint32_t col = (i < 10) ? COL_GREEN : ((i < 22) ? COL_CYAN : COL_AMBER);
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(col), LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_bars[i], 2, LV_PART_MAIN);
        lv_obj_set_style_radius(s_bars[i], 2, LV_PART_INDICATOR);
    }

    // Recorder Row
    lv_obj_t *b_rec = lv_button_create(root);
    lv_obj_set_size(b_rec, 188, 56);
    lv_obj_set_pos(b_rec, 0, 236);
    lv_obj_set_style_bg_color(b_rec, lv_color_hex(0x280B14), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_rec, lv_color_hex(COL_RED), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_rec, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b_rec, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(b_rec, onRecToggle, LV_EVENT_CLICKED, nullptr);
    s_rec_lbl = makeLabel(b_rec, "REC WAV", &lv_font_montserrat_16, COL_RED);
    lv_obj_center(s_rec_lbl);

    lv_obj_t *b_play = makeButton(root, "PLAY LAST", 188, 56, COL_GREEN, 0x0A2418, &lv_font_montserrat_16);
    lv_obj_set_pos(b_play, 202, 236);
    lv_obj_add_event_cb(b_play, onPlayLast, LV_EVENT_CLICKED, nullptr);

    // Tone Signal Generator Row
    lv_obj_t *t1 = makeButton(root, "440Hz", 90, 48, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t1, 0, 304);
    lv_obj_add_event_cb(t1, onToneBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(440));

    lv_obj_t *t2 = makeButton(root, "1kHz", 90, 48, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t2, 100, 304);
    lv_obj_add_event_cb(t2, onToneBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(1000));

    lv_obj_t *t3 = makeButton(root, "4kHz", 90, 48, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t3, 200, 304);
    lv_obj_add_event_cb(t3, onToneBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(4000));

    lv_obj_t *t4 = makeButton(root, "CHIME", 90, 48, COL_PURPLE, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t4, 300, 304);
    lv_obj_add_event_cb(t4, onToneBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    // Speaker Volume Slider
    lv_obj_t *vcard = makeCard(root, SCREEN_W - 20, 62, COL_BORDER);
    lv_obj_set_pos(vcard, 0, 366);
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

    AudioEngine::instance().startSpectrum();
    lv_timer_t *tmr = lv_timer_create(refreshAudioUi, 80, nullptr);
    return {root, tmr, onExitAudio};
}

} // namespace cipher::ui
