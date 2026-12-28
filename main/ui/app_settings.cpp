#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_sleep_lbl = nullptr;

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
    ConfigStore::instance().update(cfg);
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
        if (cfg.sleep_timeout_sec == 0) lv_label_set_text(s_sleep_lbl, "SLEEP: NEVER");
        else lv_label_set_text_fmt(s_sleep_lbl, "SLEEP: %ds", cfg.sleep_timeout_sec);
    }
}

void makeToggleRow(lv_obj_t *parent, int y, const char *label, bool checked, int id)
{
    lv_obj_t *row = makeCard(parent, SCREEN_W - 24, 52, COL_BORDER);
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
    s_sleep_lbl = nullptr;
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

    // Web Setup Guide Card
    lv_obj_t *guide = makeCard(root, SCREEN_W - 24, 154, COL_CYAN);
    lv_obj_set_pos(guide, 0, 0);
    char gbuf[320];
    std::snprintf(gbuf, sizeof(gbuf),
                  "WEB COMMAND DECK (WI-FI / AI SETUP)\n"
                  "1. Connect phone/PC to Wi-Fi:\n"
                  "   SSID: %s   Pass: %s\n"
                  "2. Open browser: http://%s\n"
                  "3. Configure home Wi-Fi, AI model,\n"
                  "   unfiltered prompt, 2FA & OTA!",
                  cfg.ap_ssid.c_str(), cfg.ap_pass.c_str(),
                  ws.sta_connected ? ws.sta_ip.c_str() : "192.168.4.1");
    lv_obj_t *gl = makeLabel(guide, gbuf, &lv_font_montserrat_14, COL_TEXT);
    lv_obj_set_width(gl, SCREEN_W - 48);

    // On-watch toggles
    makeToggleRow(root, 164, "Wrist-Raise Wake",      cfg.wrist_wake,       0);
    makeToggleRow(root, 224, "Shake Wrist -> AI",     cfg.shake_to_ai,      1);
    makeToggleRow(root, 284, "AI Speaker Voice (TTS)",cfg.tts_enabled,      2);
    makeToggleRow(root, 344, "Wi-Fi Deauth Alert",    cfg.deauth_ids_alert, 3);

    // Screen sleep timeout cycle button
    lv_obj_t *bslp = lv_button_create(root);
    lv_obj_set_size(bslp, SCREEN_W - 24, 50);
    lv_obj_set_pos(bslp, 0, 404);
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
    lv_obj_t *ctrl = makeCard(root, SCREEN_W - 24, 140, COL_BORDER);
    lv_obj_set_pos(ctrl, 0, 464);
    lv_obj_t *cl = makeLabel(ctrl,
                             "SIDE BUTTON & GESTURE GUIDE\n"
                             "- BOOT (short): Home / All Apps\n"
                             "- BOOT (hold):  Open GHOST AI\n"
                             "- PWR (short):  Screen Sleep / Wake\n"
                             "- PWR (double): White / Red Flashlight\n"
                             "- Swipe Right:  Go Back",
                             &lv_font_montserrat_14, COL_MUTED);
    lv_obj_set_width(cl, SCREEN_W - 48);

    return {root, nullptr, onExitSettings};
}

} // namespace cipher::ui
