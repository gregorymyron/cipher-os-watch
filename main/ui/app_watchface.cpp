#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <ctime>

#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_hm_lbl = nullptr;
lv_obj_t *s_sec_lbl = nullptr;
lv_obj_t *s_date_lbl = nullptr;
lv_obj_t *s_batt_bar = nullptr;
lv_obj_t *s_batt_val = nullptr;
lv_obj_t *s_steps_val = nullptr;
lv_obj_t *s_net_info = nullptr;
lv_obj_t *s_rf_info = nullptr;

void wfRefresh(lv_timer_t *)
{
    if (!s_hm_lbl) return;
    time_t now = time(nullptr);
    struct tm t = {};
    localtime_r(&now, &t);

    static const char *WDAYS[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    static const char *MONS[]  = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
    int wd = (t.tm_wday >= 0 && t.tm_wday < 7) ? t.tm_wday : 0;
    int mo = (t.tm_mon >= 0 && t.tm_mon < 12) ? t.tm_mon : 0;

    lv_label_set_text_fmt(s_hm_lbl, "%02d:%02d", t.tm_hour, t.tm_min);
    lv_label_set_text_fmt(s_sec_lbl, ":%02d", t.tm_sec);
    lv_label_set_text_fmt(s_date_lbl, "%s  %s %02d  %04d", WDAYS[wd], MONS[mo], t.tm_mday, t.tm_year + 1900);

    auto p = BoardHal::instance().getPower();
    auto im = BoardHal::instance().getImu();
    auto ws = WifiRecon::instance().getStatus();
    auto sn = WifiRecon::instance().getSnifferStats();

    lv_bar_set_value(s_batt_bar, p.battery_percent, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_batt_val, "BATTERY %d%%  (%umV  %s)", p.battery_percent, p.battery_mv, p.charge_state);
    lv_label_set_text_fmt(s_steps_val, "STEPS: %lu   TEMP: %.0f C",
                          static_cast<unsigned long>(im.steps), p.die_temp_c);

    if (ws.sta_connected) {
        lv_label_set_text_fmt(s_net_info, "WEB PORTAL: http://%s  (Tap Setup)", ws.sta_ip.c_str());
        lv_obj_set_style_text_color(s_net_info, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    } else if (ws.ap_active) {
        lv_label_set_text_fmt(s_net_info, "SETUP: Join '%s' -> 192.168.4.1", ws.ap_ssid.c_str());
        lv_obj_set_style_text_color(s_net_info, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    } else {
        lv_label_set_text(s_net_info, "WI-FI OFFLINE  (Tap Setup)");
        lv_obj_set_style_text_color(s_net_info, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    }

    if (sn.deauth_alert) {
        lv_label_set_text(s_rf_info, "!! DEAUTH ATTACK DETECTED !!");
        lv_obj_set_style_text_color(s_rf_info, lv_color_hex(COL_RED), LV_PART_MAIN);
    } else {
        lv_label_set_text(s_rf_info, "Swipe left or tap ALL APPS to explore");
        lv_obj_set_style_text_color(s_rf_info, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    }
}

void onDockBtn(lv_event_t *e)
{
    auto app = static_cast<AppId>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    UiManager::instance().openApp(app);
}

void onExitWf()
{
    s_hm_lbl = s_sec_lbl = s_date_lbl = s_batt_bar = s_batt_val = s_steps_val = s_net_info = s_rf_info = nullptr;
}

} // namespace

AppScreen buildWatchfaceApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 12, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // Cyber Clock Hero Card
    lv_obj_t *clk_card = makeCard(root, SCREEN_W - 24, 152, COL_CYAN);
    lv_obj_align(clk_card, LV_ALIGN_TOP_MID, 0, 2);

    s_hm_lbl = makeLabel(clk_card, "00:00", &lv_font_montserrat_48, COL_CYAN);
    lv_obj_align(s_hm_lbl, LV_ALIGN_CENTER, -24, -14);

    s_sec_lbl = makeLabel(clk_card, ":00", &lv_font_montserrat_24, COL_GREEN);
    lv_obj_align_to(s_sec_lbl, s_hm_lbl, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -6);

    s_date_lbl = makeLabel(clk_card, "MON  DEC 28  2026", &lv_font_montserrat_16, COL_TEXT);
    lv_obj_align(s_date_lbl, LV_ALIGN_BOTTOM_MID, 0, -6);

    // Clickable Telemetry / Setup Card
    lv_obj_t *hud = makeCard(root, SCREEN_W - 24, 134, COL_BORDER);
    lv_obj_align(hud, LV_ALIGN_TOP_MID, 0, 166);
    lv_obj_add_flag(hud, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(hud, onDockBtn, LV_EVENT_CLICKED,
                        reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Settings)));

    s_batt_val = makeLabel(hud, "BATTERY 100%", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_align(s_batt_val, LV_ALIGN_TOP_LEFT, 0, 0);

    s_batt_bar = lv_bar_create(hud);
    lv_obj_set_size(s_batt_bar, SCREEN_W - 50, 10);
    lv_obj_align(s_batt_bar, LV_ALIGN_TOP_MID, 0, 24);
    lv_bar_set_range(s_batt_bar, 0, 100);
    lv_obj_set_style_bg_color(s_batt_bar, lv_color_hex(0x162233), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_batt_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_batt_bar, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(s_batt_bar, 5, LV_PART_INDICATOR);

    s_steps_val = makeLabel(hud, "STEPS: 0", &lv_font_montserrat_14, COL_TEXT);
    lv_obj_align(s_steps_val, LV_ALIGN_TOP_LEFT, 0, 44);

    s_net_info = makeLabel(hud, "SETUP: Join 'CIPHER-WATCH' -> 192.168.4.1", &lv_font_montserrat_14, COL_AMBER);
    lv_obj_align(s_net_info, LV_ALIGN_TOP_LEFT, 0, 72);

    s_rf_info = makeLabel(hud, "Swipe left or tap ALL APPS to explore", &lv_font_montserrat_12, COL_MUTED);
    lv_obj_align(s_rf_info, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    // Bottom Quick Dock
    lv_obj_t *btn_ai = makeButton(root, "GHOST AI", 184, 64, COL_PURPLE, 0x160D26, &lv_font_montserrat_20);
    lv_obj_align(btn_ai, LV_ALIGN_BOTTOM_LEFT, 0, -68);
    lv_obj_add_event_cb(btn_ai, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::AiGhost)));

    lv_obj_t *btn_apps = makeButton(root, "ALL APPS", 184, 64, COL_CYAN, 0x091A26, &lv_font_montserrat_20);
    lv_obj_align(btn_apps, LV_ALIGN_BOTTOM_RIGHT, 0, -68);
    lv_obj_add_event_cb(btn_apps, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Launcher)));

    lv_obj_t *btn_wifi = makeButton(root, "WI-FI", 120, 52, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(btn_wifi, LV_ALIGN_BOTTOM_LEFT, 0, -4);
    lv_obj_add_event_cb(btn_wifi, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::WifiRecon)));

    lv_obj_t *btn_ble = makeButton(root, "BLUETOOTH", 120, 52, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(btn_ble, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_add_event_cb(btn_ble, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::BleRadar)));

    lv_obj_t *btn_set = makeButton(root, "SETUP", 120, 52, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(btn_set, LV_ALIGN_BOTTOM_RIGHT, 0, -4);
    lv_obj_add_event_cb(btn_set, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Settings)));

    wfRefresh(nullptr);
    lv_timer_t *tmr = lv_timer_create(wfRefresh, 500, nullptr);
    return {root, tmr, onExitWf};
}

} // namespace cipher::ui
