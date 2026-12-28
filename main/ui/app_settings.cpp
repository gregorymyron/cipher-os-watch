#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_sleep_lbl = nullptr;
lv_obj_t *s_face_lbl = nullptr;
lv_obj_t *s_theme_lbl = nullptr;

const char *wfName(int idx)
{
    switch (idx % 5) {
        case 1: return "ANALOG CHRONO";
        case 2: return "MATRIX RAIN";
        case 3: return "MOON ORRERY";
        case 4: return "GHOSTGOTCHI";
        default: return "CYBER HUD";
    }
}

void onSwitchChanged(lv_event_t *e)
{
    int which = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    lv_obj_t *sw = static_cast<lv_obj_t *>(lv_event_get_target(e));
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    BoardHal::instance().haptic(HapticPattern::Click);

    auto cfg = ConfigStore::instance().get();
    if (which == 0) cfg.wrist_wake = on;
    else if (which == 1) cfg.shake_to_ai = on;
    else if (which == 2) cfg.tts_enabled = on;
    else if (which == 3) cfg.deauth_ids_alert = on;
    else if (which == 4) cfg.auto_upload_intel = on;
    else if (which == 5) cfg.weather_fahrenheit = on;
    ConfigStore::instance().update(cfg);
    UiManager::instance().showToast("Saved!", COL_GREEN);
}

void onCycleFace(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    auto cfg = ConfigStore::instance().get();
    cfg.watchface_idx = (cfg.watchface_idx + 1) % 5;
    ConfigStore::instance().update(cfg);
    if (s_face_lbl) {
        lv_label_set_text_fmt(s_face_lbl, "WATCHFACE: %s", wfName(cfg.watchface_idx));
    }
    UiManager::instance().showToast(std::string("Face: ") + wfName(cfg.watchface_idx), accentPrimary());
}

void onCycleTheme(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    auto cfg = ConfigStore::instance().get();
    cfg.theme_idx = (cfg.theme_idx + 1) % 4;
    setThemeIdx(cfg.theme_idx);
    ConfigStore::instance().update(cfg);
    UiManager::instance().refreshTheme();
    if (s_theme_lbl) {
        lv_label_set_text_fmt(s_theme_lbl, "THEME: %s", themeName(cfg.theme_idx));
        lv_obj_set_style_text_color(s_theme_lbl, lv_color_hex(accentPrimary()), LV_PART_MAIN);
    }
    UiManager::instance().showToast(std::string("Theme: ") + themeName(cfg.theme_idx), accentPrimary());
}

void onCycleSleep(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    auto cfg = ConfigStore::instance().get();
    if (cfg.sleep_timeout_sec == 30) cfg.sleep_timeout_sec = 90;
    else if (cfg.sleep_timeout_sec == 90) cfg.sleep_timeout_sec = 300;
    else if (cfg.sleep_timeout_sec == 300) cfg.sleep_timeout_sec = 0;
    else cfg.sleep_timeout_sec = 30;
    ConfigStore::instance().update(cfg);

    if (s_sleep_lbl) {
        if (cfg.sleep_timeout_sec == 0) lv_label_set_text(s_sleep_lbl, "SCREEN SLEEP: NEVER");
        else lv_label_set_text_fmt(s_sleep_lbl, "SCREEN SLEEP: %ds", cfg.sleep_timeout_sec);
    }
    UiManager::instance().showToast("Saved!", COL_GREEN);
}

void makeToggleRow(lv_obj_t *parent, int y, const char *label, bool checked, int id)
{
    lv_obj_t *row = makeCard(parent, SCREEN_W - 24, 50, COL_BORDER);
    lv_obj_set_pos(row, 0, y);
    lv_obj_t *lbl = makeLabel(row, label, &lv_font_montserrat_14, COL_TEXT);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 2, 0);

    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -2, 0);
    if (checked) lv_obj_add_state(sw, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(sw, lv_color_hex(0x1E2D42), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, lv_color_hex(COL_GREEN), static_cast<lv_style_selector_t>(LV_PART_INDICATOR) | LV_STATE_CHECKED);
    lv_obj_add_event_cb(sw, onSwitchChanged, LV_EVENT_VALUE_CHANGED, reinterpret_cast<void *>(static_cast<intptr_t>(id)));
}

void onExitSettings()
{
    s_sleep_lbl = s_face_lbl = s_theme_lbl = nullptr;
}

} // namespace

AppScreen buildSettingsApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 12, LV_PART_MAIN);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);

    auto cfg = ConfigStore::instance().get();
    auto ws = WifiRecon::instance().getStatus();

    // Setup Guide Card (Bluetooth OR On-Watch Wi-Fi — No AP switching needed!)
    lv_obj_t *guide = makeCard(root, SCREEN_W - 24, 144, accentPrimary());
    lv_obj_set_pos(guide, 0, 0);
    lv_obj_add_flag(guide, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(guide, [](lv_event_t *) {
        BoardHal::instance().haptic(HapticPattern::Click);
        UiManager::instance().openApp(AppId::WifiRecon);
    }, LV_EVENT_CLICKED, nullptr);
    char gbuf[320];
    if (ws.sta_connected) {
        std::snprintf(gbuf, sizeof(gbuf),
                      "CONNECTED TO HOME WI-FI!\n"
                      "Full Web Deck: http://%s\n"
                      "Bluetooth Setup: ALWAYS READY\n"
                      "Tap here to switch Wi-Fi networks\n"
                      "right on the watch!",
                      ws.sta_ip.c_str());
    } else {
        std::snprintf(gbuf, sizeof(gbuf),
                      "NO WI-FI SWITCH NEEDED!\n"
                      "1. Configure over BLUETOOTH from\n"
                      "   Companion Deck ('CIPHER-WATCH')\n"
                      "2. OR TAP THIS CARD to join Wi-Fi\n"
                      "   right on the watch keyboard!");
    }
    lv_obj_t *gl = makeLabel(guide, gbuf, &lv_font_montserrat_14, COL_TEXT);
    lv_obj_set_width(gl, SCREEN_W - 48);

    // Watchface Cycler
    lv_obj_t *bface = lv_button_create(root);
    lv_obj_set_size(bface, SCREEN_W - 24, 48);
    lv_obj_set_pos(bface, 0, 154);
    lv_obj_set_style_bg_color(bface, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(bface, lv_color_hex(COL_PURPLE), LV_PART_MAIN);
    lv_obj_set_style_border_width(bface, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(bface, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(bface, onCycleFace, LV_EVENT_CLICKED, nullptr);
    char fbuf[64];
    std::snprintf(fbuf, sizeof(fbuf), "WATCHFACE: %s", wfName(cfg.watchface_idx));
    s_face_lbl = makeLabel(bface, fbuf, &lv_font_montserrat_14, COL_PURPLE);
    lv_obj_center(s_face_lbl);

    // Theme Cycler
    lv_obj_t *bthm = lv_button_create(root);
    lv_obj_set_size(bthm, SCREEN_W - 24, 48);
    lv_obj_set_pos(bthm, 0, 210);
    lv_obj_set_style_bg_color(bthm, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(bthm, lv_color_hex(accentPrimary()), LV_PART_MAIN);
    lv_obj_set_style_border_width(bthm, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(bthm, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(bthm, onCycleTheme, LV_EVENT_CLICKED, nullptr);
    char tbuf[64];
    std::snprintf(tbuf, sizeof(tbuf), "THEME: %s", themeName(cfg.theme_idx));
    s_theme_lbl = makeLabel(bthm, tbuf, &lv_font_montserrat_14, accentPrimary());
    lv_obj_center(s_theme_lbl);

    // On-watch toggles (all safe via internal-RAM NVS saver!)
    makeToggleRow(root, 266, "Wrist-Raise Wake",       cfg.wrist_wake,        0);
    makeToggleRow(root, 322, "Shake Wrist -> AI",      cfg.shake_to_ai,       1);
    makeToggleRow(root, 378, "AI Speaker Voice (TTS)", cfg.tts_enabled,       2);
    makeToggleRow(root, 434, "Wi-Fi Deauth IDS Alert", cfg.deauth_ids_alert,  3);
    makeToggleRow(root, 490, "Auto-Upload Intel",      cfg.auto_upload_intel, 4);
    makeToggleRow(root, 546, "Weather in Fahrenheit",  cfg.weather_fahrenheit,5);

    // Screen sleep timeout cycle button
    lv_obj_t *bslp = lv_button_create(root);
    lv_obj_set_size(bslp, SCREEN_W - 24, 48);
    lv_obj_set_pos(bslp, 0, 604);
    lv_obj_set_style_bg_color(bslp, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(bslp, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    lv_obj_set_style_border_width(bslp, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(bslp, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(bslp, onCycleSleep, LV_EVENT_CLICKED, nullptr);
    char sbuf[64];
    if (cfg.sleep_timeout_sec == 0) std::snprintf(sbuf, sizeof(sbuf), "SCREEN SLEEP: NEVER");
    else std::snprintf(sbuf, sizeof(sbuf), "SCREEN SLEEP: %ds (Tap to change)", cfg.sleep_timeout_sec);
    s_sleep_lbl = makeLabel(bslp, sbuf, &lv_font_montserrat_14, COL_AMBER);
    lv_obj_center(s_sleep_lbl);

    // Hardware Controls Cheat-Sheet Card
    lv_obj_t *ctrl = makeCard(root, SCREEN_W - 24, 144, COL_BORDER);
    lv_obj_set_pos(ctrl, 0, 662);
    lv_obj_t *cl = makeLabel(ctrl,
                             "SIDE BUTTON & GESTURE GUIDE\n"
                             "- BOOT (short): Home / All Apps\n"
                             "- BOOT (hold):  Open GHOST AI\n"
                             "- PWR (short):  Screen Sleep / Wake\n"
                             "- PWR (double): White / Red Flashlight\n"
                             "- Tap Clock:    Switch 4 Watchfaces",
                             &lv_font_montserrat_14, COL_MUTED);
    lv_obj_set_width(cl, SCREEN_W - 48);

    return {root, nullptr, onExitSettings};
}

} // namespace cipher::ui
