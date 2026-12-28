#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "esp_timer.h"
#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

int s_face = 0; // 0=CyberHUD, 1=Analog, 2=Matrix, 3=MoonOrrery, 4=Ghostgotchi
lv_obj_t *s_hero = nullptr;

// Shared / HUD objects
lv_obj_t *s_hm_lbl = nullptr;
lv_obj_t *s_sec_lbl = nullptr;
lv_obj_t *s_date_lbl = nullptr;
lv_obj_t *s_weather_lbl = nullptr;
lv_obj_t *s_batt_bar = nullptr;
lv_obj_t *s_batt_val = nullptr;
lv_obj_t *s_steps_val = nullptr;
lv_obj_t *s_net_info = nullptr;
lv_obj_t *s_face_badge = nullptr;

// Analog Chronograph objects
lv_obj_t *s_hr_line = nullptr;
lv_obj_t *s_min_line = nullptr;
lv_obj_t *s_sec_line = nullptr;
lv_point_precise_t s_hr_pts[2] = {};
lv_point_precise_t s_min_pts[2] = {};
lv_point_precise_t s_sec_pts[2] = {};
lv_obj_t *s_analog_sub = nullptr;

// Matrix Rain objects
constexpr int MAT_COLS = 14;
lv_obj_t *s_mat_cols[MAT_COLS] = {};
int s_mat_head[MAT_COLS] = {};
lv_obj_t *s_mat_time = nullptr;
lv_obj_t *s_mat_sub = nullptr;

// Moon Phase & Solar Orrery objects
lv_obj_t *s_moon_shadow = nullptr;
lv_obj_t *s_moon_lbl = nullptr;
lv_obj_t *s_orrery_time = nullptr;
lv_obj_t *s_planets[4] = {};
float s_orbit_tick = 0.0f;

// Ghostgotchi Cyber-Pet objects
lv_obj_t *s_pet_face = nullptr;
lv_obj_t *s_pet_say = nullptr;
lv_obj_t *s_pet_time = nullptr;
lv_obj_t *s_pet_stats = nullptr;
lv_obj_t *s_pet_xp_bar = nullptr;
int64_t s_pet_happy_until_us = 0;
int s_pet_anim_tick = 0;

const char *faceName(int idx)
{
    switch (idx % 5) {
        case 1: return "ANALOG CHRONO";
        case 2: return "MATRIX RAIN";
        case 3: return "MOON ORRERY";
        case 4: return "GHOSTGOTCHI";
        default: return "CYBER HUD";
    }
}

void computeMoonPhase(time_t now, float &out_age_days, int &out_illum_pct, const char *&out_name)
{
    constexpr double KNOWN_NEW = 947182440.0;
    constexpr double SYNODIC = 29.53058867;
    double days = (static_cast<double>(now) - KNOWN_NEW) / 86400.0;
    double cycle = std::fmod(days, SYNODIC);
    if (cycle < 0.0) cycle += SYNODIC;
    out_age_days = static_cast<float>(cycle);
    double frac = cycle / SYNODIC;
    double illum = 0.5 * (1.0 - std::cos(2.0 * 3.1415926535 * frac));
    out_illum_pct = static_cast<int>(std::round(illum * 100.0));

    if (frac < 0.03 || frac > 0.97) out_name = "NEW MOON";
    else if (frac < 0.22) out_name = "WAXING CRESCENT";
    else if (frac < 0.28) out_name = "FIRST QUARTER";
    else if (frac < 0.47) out_name = "WAXING GIBBOUS";
    else if (frac < 0.53) out_name = "FULL MOON";
    else if (frac < 0.72) out_name = "WANING GIBBOUS";
    else if (frac < 0.78) out_name = "LAST QUARTER";
    else out_name = "WANING CRESCENT";
}

void onDockBtn(lv_event_t *e)
{
    if (UiManager::instance().isNavGuarded()) return;
    if (lv_indev_t *d = lv_indev_active()) lv_indev_wait_release(d);
    auto app = static_cast<AppId>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    UiManager::instance().openApp(app);
}

void onCycleFace(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    auto cfg = ConfigStore::instance().get();
    cfg.watchface_idx = (cfg.watchface_idx + 1) % 5;
    ConfigStore::instance().update(cfg);
    UiManager::instance().showToast(std::string("FACE: ") + faceName(cfg.watchface_idx), accentPrimary());
    UiManager::instance().openApp(AppId::Watchface);
}

void onPetTap(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Success);
    AudioEngine::instance().playBeepAsync(880.0f, 55);
    AudioEngine::instance().playBeepAsync(1174.0f, 70);
    s_pet_happy_until_us = esp_timer_get_time() + 4500000LL;

    auto cfg = ConfigStore::instance().get();
    cfg.pet_xp += 15;
    cfg.pet_pets += 1;
    ConfigStore::instance().update(cfg);

    static const char *QUIPS[] = {
        "PURR... +15 XP! FEED ME WI-FI!",
        "GHOST LIKES THAT! *BEEP*",
        "READY TO HACK THE PLANET!",
        "RF SIGNAL TASTES DELICIOUS!",
        "BEST WRIST CYBERDECK EVER!",
    };
    if (s_pet_say) {
        lv_label_set_text(s_pet_say, QUIPS[cfg.pet_pets % 5]);
    }
}

void wfRefresh(lv_timer_t *)
{
    if (!s_hero) return;
    time_t now = time(nullptr);
    struct tm t = {};
    localtime_r(&now, &t);

    static const char *WDAYS[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    static const char *MONS[]  = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
    int wd = (t.tm_wday >= 0 && t.tm_wday < 7) ? t.tm_wday : 0;
    int mo = (t.tm_mon >= 0 && t.tm_mon < 12) ? t.tm_mon : 0;

    auto p = BoardHal::instance().getPower();
    auto im = BoardHal::instance().getImu();
    auto ws = WifiRecon::instance().getStatus();
    auto w = DataSync::instance().getWeather();
    auto cr = DataSync::instance().getCrypto();
    auto cfg = ConfigStore::instance().get();

    char wbuf[128];
    if (w.valid && cr.valid) {
        int temp = static_cast<int>(std::round(cfg.weather_fahrenheit ? w.temp_f : w.temp_c));
        std::snprintf(wbuf, sizeof(wbuf), "%d%c %.12s | BTC $%.0f",
                      temp, cfg.weather_fahrenheit ? 'F' : 'C', w.condition, cr.btc_usd);
    } else if (w.valid) {
        if (cfg.weather_fahrenheit) {
            std::snprintf(wbuf, sizeof(wbuf), "%dF %.20s %.18s", static_cast<int>(std::round(w.temp_f)), w.condition, w.city);
        } else {
            std::snprintf(wbuf, sizeof(wbuf), "%dC %.20s %.18s", static_cast<int>(std::round(w.temp_c)), w.condition, w.city);
        }
    } else if (cr.valid) {
        std::snprintf(wbuf, sizeof(wbuf), "BTC $%.0f | ETH $%.0f", cr.btc_usd, cr.eth_usd);
    } else if (ws.sta_connected) {
        std::snprintf(wbuf, sizeof(wbuf), "SYNCING WEATHER & BTC...");
    } else {
        std::snprintf(wbuf, sizeof(wbuf), "JOIN WI-FI FOR WEATHER + BTC");
    }

    int h12 = t.tm_hour % 12;
    if (h12 == 0) h12 = 12;
    const char *ampm = (t.tm_hour >= 12) ? "PM" : "AM";

    if (s_face == 0 && s_hm_lbl) {
        lv_label_set_text_fmt(s_hm_lbl, "%d:%02d", h12, t.tm_min);
        lv_label_set_text_fmt(s_sec_lbl, ":%02d %s", t.tm_sec, ampm);
        lv_label_set_text_fmt(s_date_lbl, "%s  %s %02d  %04d", WDAYS[wd], MONS[mo], t.tm_mday, t.tm_year + 1900);
        if (s_weather_lbl) lv_label_set_text(s_weather_lbl, wbuf);
        if (s_batt_bar) lv_bar_set_value(s_batt_bar, p.battery_percent, LV_ANIM_OFF);
        if (s_batt_val) {
            lv_label_set_text_fmt(s_batt_val, "BATT %d%% (%umV %s)", p.battery_percent, p.battery_mv, p.charge_state);
        }
        if (s_steps_val) {
            auto st = DataSync::instance().getStats();
            lv_label_set_text_fmt(s_steps_val, "STEPS: %lu  |  INTEL: %lu (%lu UP)",
                                  static_cast<unsigned long>(im.steps),
                                  static_cast<unsigned long>(st.total_logged),
                                  static_cast<unsigned long>(st.total_uploaded));
        }
        if (s_net_info) {
            if (ws.sta_connected) {
                lv_label_set_text_fmt(s_net_info, "WEB DECK: http://%s", ws.sta_ip.c_str());
                lv_obj_set_style_text_color(s_net_info, lv_color_hex(COL_GREEN), LV_PART_MAIN);
            } else {
                lv_label_set_text(s_net_info, "BT SETUP READY  |  Tap WI-FI to Join");
                lv_obj_set_style_text_color(s_net_info, lv_color_hex(COL_CYAN), LV_PART_MAIN);
            }
        }
    } else if (s_face == 1 && s_hr_line && s_min_line && s_sec_line) {
        constexpr float CX = 111.0f;
        constexpr float CY = 111.0f;
        float sec_a = (static_cast<float>(t.tm_sec) / 60.0f) * 6.2831853f - 1.5707963f;
        float min_a = ((static_cast<float>(t.tm_min) + static_cast<float>(t.tm_sec) / 60.0f) / 60.0f) * 6.2831853f - 1.5707963f;
        float hr_a  = ((static_cast<float>(t.tm_hour % 12) + static_cast<float>(t.tm_min) / 60.0f) / 12.0f) * 6.2831853f - 1.5707963f;

        s_hr_pts[0]  = {static_cast<lv_value_precise_t>(CX), static_cast<lv_value_precise_t>(CY)};
        s_hr_pts[1]  = {static_cast<lv_value_precise_t>(CX + std::cos(hr_a) * 58.0f),
                        static_cast<lv_value_precise_t>(CY + std::sin(hr_a) * 58.0f)};
        lv_line_set_points(s_hr_line, s_hr_pts, 2);

        s_min_pts[0] = {static_cast<lv_value_precise_t>(CX), static_cast<lv_value_precise_t>(CY)};
        s_min_pts[1] = {static_cast<lv_value_precise_t>(CX + std::cos(min_a) * 84.0f),
                        static_cast<lv_value_precise_t>(CY + std::sin(min_a) * 84.0f)};
        lv_line_set_points(s_min_line, s_min_pts, 2);

        s_sec_pts[0] = {static_cast<lv_value_precise_t>(CX - std::cos(sec_a) * 16.0f),
                        static_cast<lv_value_precise_t>(CY - std::sin(sec_a) * 16.0f)};
        s_sec_pts[1] = {static_cast<lv_value_precise_t>(CX + std::cos(sec_a) * 94.0f),
                        static_cast<lv_value_precise_t>(CY + std::sin(sec_a) * 94.0f)};
        lv_line_set_points(s_sec_line, s_sec_pts, 2);

        if (s_analog_sub) {
            lv_label_set_text_fmt(s_analog_sub, "%s %s %02d  |  %s", WDAYS[wd], MONS[mo], t.tm_mday, wbuf);
        }
    } else if (s_face == 2 && s_mat_time) {
        static const char GLYPHS[] = "0123456789ABCDEF#$%*+-=<>";
        for (int c = 0; c < MAT_COLS; ++c) {
            if (!s_mat_cols[c]) continue;
            s_mat_head[c] = (s_mat_head[c] + 1) % 16;
            char col_txt[48];
            int pos = 0;
            for (int r = 0; r < 11; ++r) {
                int dist = (s_mat_head[c] - r + 16) % 16;
                if (dist < 6) {
                    col_txt[pos++] = GLYPHS[(std::rand() + c * 7 + r * 3) % (sizeof(GLYPHS) - 1)];
                } else {
                    col_txt[pos++] = ' ';
                }
                col_txt[pos++] = '\n';
            }
            col_txt[pos > 0 ? pos - 1 : 0] = '\0';
            lv_label_set_text(s_mat_cols[c], col_txt);
        }
        lv_label_set_text_fmt(s_mat_time, "%d:%02d %s", h12, t.tm_min, ampm);
        if (s_mat_sub) {
            lv_label_set_text_fmt(s_mat_sub, "%s %s %02d | %d%% | %s",
                                  WDAYS[wd], MONS[mo], t.tm_mday, p.battery_percent,
                                  w.valid ? wbuf : "MATRIX LIVE");
        }
    } else if (s_face == 3 && s_orrery_time) {
        float age = 0.0f;
        int pct = 0;
        const char *mname = "MOON";
        computeMoonPhase(now, age, pct, mname);

        if (s_moon_shadow) {
            double frac = age / 29.53058867;
            int shift_x = 0;
            if (frac < 0.5) shift_x = static_cast<int>(-frac * 2.0 * 74.0);
            else shift_x = static_cast<int>((1.0 - frac) * 2.0 * 74.0);
            lv_obj_align(s_moon_shadow, LV_ALIGN_CENTER, shift_x, 0);
        }
        if (s_moon_lbl) {
            lv_label_set_text_fmt(s_moon_lbl, "%s (%d%%)\nDAY %.1f OF 29.5", mname, pct, age);
        }
        lv_label_set_text_fmt(s_orrery_time, "%d:%02d %s", h12, t.tm_min, ampm);

        s_orbit_tick += 0.12f;
        constexpr float RADS[4]   = {30.0f, 48.0f, 66.0f, 84.0f};
        constexpr float SPEEDS[4] = {1.7f, 1.1f, 0.7f, 0.45f};
        for (int i = 0; i < 4; ++i) {
            if (!s_planets[i]) continue;
            float a = s_orbit_tick * SPEEDS[i] + i * 1.5f;
            int px = static_cast<int>(std::cos(a) * RADS[i]);
            int py = static_cast<int>(std::sin(a) * RADS[i]);
            lv_obj_align(s_planets[i], LV_ALIGN_CENTER, px, py);
        }
    } else if (s_face == 4 && s_pet_face) {
        // === FACE 4: GHOSTGOTCHI CYBER-PET ===
        s_pet_anim_tick++;
        int64_t now_us = esp_timer_get_time();
        auto sn = WifiRecon::instance().getSnifferStats();
        auto aps = WifiRecon::instance().getScanResults();
        auto ble = BleRadar::instance().getDevices();
        int trackers = 0;
        for (const auto &d : ble) {
            if (d.is_tracker) trackers++;
        }

        int total_xp = cfg.pet_xp + static_cast<int>(im.steps / 20) +
                       static_cast<int>(aps.size() * 5) + static_cast<int>(ble.size() * 3);
        int lvl = 1 + (total_xp / 100);
        int xp_in_lvl = total_xp % 100;

        const char *face = "( o_o )";
        const char *mood = "SCANNING THE ETHER... TAP TO PET!";
        uint32_t fcol = accentPrimary();

        if (sn.deauth_alert || trackers > 0) {
            face = (s_pet_anim_tick % 2 == 0) ? "( O_O )!!" : "( @_@ )!";
            mood = sn.deauth_alert ? "ALERT! DEAUTH FLOOD DETECTED!" : "TRACKER / FLIPPER NEARBY!";
            fcol = COL_RED;
        } else if (now_us < s_pet_happy_until_us) {
            face = (s_pet_anim_tick % 2 == 0) ? "( ^o^ )" : "( *_* )";
            fcol = COL_GREEN;
            mood = nullptr; // keep quip from onPetTap
        } else if (p.battery_percent <= 20 && !p.charging) {
            face = "( x_x )";
            mood = "HUNGRY... PLUG IN USB POWER!";
            fcol = COL_AMBER;
        } else if (aps.size() >= 5 || ble.size() >= 4) {
            face = (s_pet_anim_tick % 3 == 0) ? "( -_- )" : "( #_# )";
            mood = "FEASTING ON RF SIGNALS! TAP ME";
            fcol = COL_CYAN;
        } else {
            static const char *IDLE_FACES[] = {"( o_o )", "( o_O )", "( -_- )", "( ^_^ )"};
            face = IDLE_FACES[(s_pet_anim_tick / 3) % 4];
            mood = ws.sta_connected ? "ONLINE & CHILLING — TAP TO PET!" : "OFFLINE — FEED ME WI-FI OR PET ME!";
        }

        lv_label_set_text(s_pet_face, face);
        lv_obj_set_style_text_color(s_pet_face, lv_color_hex(fcol), LV_PART_MAIN);
        if (mood && s_pet_say) {
            lv_label_set_text(s_pet_say, mood);
        }
        if (s_pet_time) {
            lv_label_set_text_fmt(s_pet_time, "%d:%02d %s  |  %s %s %02d",
                                  h12, t.tm_min, ampm, WDAYS[wd], MONS[mo], t.tm_mday);
        }
        if (s_pet_stats) {
            lv_label_set_text_fmt(s_pet_stats, "LV.%d GHOST  |  APs:%zu  BLE:%zu  PETS:%d",
                                  lvl, aps.size(), ble.size(), cfg.pet_pets);
        }
        if (s_pet_xp_bar) {
            lv_bar_set_value(s_pet_xp_bar, xp_in_lvl, LV_ANIM_OFF);
        }
    }
}

void onExitWf()
{
    s_hero = nullptr;
    s_hm_lbl = s_sec_lbl = s_date_lbl = s_weather_lbl = nullptr;
    s_batt_bar = s_batt_val = s_steps_val = s_net_info = s_face_badge = nullptr;
    s_hr_line = s_min_line = s_sec_line = s_analog_sub = nullptr;
    for (auto &c : s_mat_cols) c = nullptr;
    s_mat_time = s_mat_sub = nullptr;
    s_moon_shadow = s_moon_lbl = s_orrery_time = nullptr;
    for (auto &pl : s_planets) pl = nullptr;
    s_pet_face = s_pet_say = s_pet_time = s_pet_stats = s_pet_xp_bar = nullptr;
}

} // namespace

AppScreen buildWatchfaceApp(lv_obj_t *parent)
{
    auto cfg = ConfigStore::instance().get();
    s_face = cfg.watchface_idx % 5;
    if (s_face < 0) s_face = 0;
    uint32_t acc = accentPrimary();
    uint32_t acc2 = accentSecondary();

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 12, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    if (s_face == 0) {
        // === FACE 0: CYBER HUD + LIVE WEATHER + BTC ===
        s_hero = makeCard(root, SCREEN_W - 24, 150, acc);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_add_flag(s_hero, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_hero, onCycleFace, LV_EVENT_CLICKED, nullptr);

        s_face_badge = makeLabel(s_hero, "TAP TO SWITCH FACE (1/5)", &lv_font_montserrat_12, COL_MUTED);
        lv_obj_align(s_face_badge, LV_ALIGN_TOP_RIGHT, 0, -4);

        s_hm_lbl = makeLabel(s_hero, "12:00", &lv_font_montserrat_48, acc);
        lv_obj_align(s_hm_lbl, LV_ALIGN_CENTER, -44, -14);

        s_sec_lbl = makeLabel(s_hero, ":00 PM", &lv_font_montserrat_24, acc2);
        lv_obj_align_to(s_sec_lbl, s_hm_lbl, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -6);

        s_date_lbl = makeLabel(s_hero, "MON  DEC 28  2026", &lv_font_montserrat_16, COL_TEXT);
        lv_obj_align(s_date_lbl, LV_ALIGN_BOTTOM_MID, 0, -20);

        s_weather_lbl = makeLabel(s_hero, "WEATHER & BTC", &lv_font_montserrat_14, COL_AMBER);
        lv_obj_align(s_weather_lbl, LV_ALIGN_BOTTOM_MID, 0, 0);

        // Telemetry Card
        lv_obj_t *hud = makeCard(root, SCREEN_W - 24, 112, COL_BORDER);
        lv_obj_align(hud, LV_ALIGN_TOP_MID, 0, 158);
        lv_obj_add_flag(hud, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(hud, onDockBtn, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Settings)));

        s_batt_val = makeLabel(hud, "BATT 100%", &lv_font_montserrat_14, acc2);
        lv_obj_align(s_batt_val, LV_ALIGN_TOP_LEFT, 0, -2);

        s_batt_bar = lv_bar_create(hud);
        lv_obj_set_size(s_batt_bar, SCREEN_W - 50, 9);
        lv_obj_align(s_batt_bar, LV_ALIGN_TOP_MID, 0, 20);
        lv_bar_set_range(s_batt_bar, 0, 100);
        lv_obj_set_style_bg_color(s_batt_bar, lv_color_hex(0x162233), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_batt_bar, lv_color_hex(acc2), LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_batt_bar, 5, LV_PART_MAIN);
        lv_obj_set_style_radius(s_batt_bar, 5, LV_PART_INDICATOR);

        s_steps_val = makeLabel(hud, "STEPS: 0  |  INTEL: 0", &lv_font_montserrat_14, COL_TEXT);
        lv_obj_align(s_steps_val, LV_ALIGN_TOP_LEFT, 0, 38);

        s_net_info = makeLabel(hud, "BT SETUP READY  |  Tap WI-FI to Join", &lv_font_montserrat_14, COL_CYAN);
        lv_obj_align(s_net_info, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    } else if (s_face == 1) {
        // === FACE 1: NEON ANALOG CHRONOGRAPH ===
        s_hero = makeCard(root, SCREEN_W - 24, 270, acc);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x03060B), LV_PART_MAIN);
        lv_obj_add_flag(s_hero, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_hero, onCycleFace, LV_EVENT_CLICKED, nullptr);

        lv_obj_t *dial = lv_obj_create(s_hero);
        lv_obj_set_size(dial, 222, 222);
        lv_obj_align(dial, LV_ALIGN_TOP_MID, 0, -2);
        lv_obj_set_style_bg_color(dial, lv_color_hex(0x050912), LV_PART_MAIN);
        lv_obj_set_style_border_color(dial, lv_color_hex(acc), LV_PART_MAIN);
        lv_obj_set_style_border_width(dial, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(dial, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_pad_all(dial, 0, LV_PART_MAIN);
        lv_obj_clear_flag(dial, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(dial, LV_OBJ_FLAG_CLICKABLE);

        for (int h = 0; h < 12; ++h) {
            float a = static_cast<float>(h) * 0.5235988f - 1.5707963f;
            int tx = static_cast<int>(std::cos(a) * 94.0f);
            int ty = static_cast<int>(std::sin(a) * 94.0f);
            lv_obj_t *tk = lv_obj_create(dial);
            bool major = (h % 3 == 0);
            lv_obj_set_size(tk, major ? 8 : 4, major ? 8 : 4);
            lv_obj_align(tk, LV_ALIGN_CENTER, tx, ty);
            lv_obj_set_style_bg_color(tk, lv_color_hex(major ? acc : COL_MUTED), LV_PART_MAIN);
            lv_obj_set_style_border_width(tk, 0, LV_PART_MAIN);
            lv_obj_set_style_radius(tk, LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_clear_flag(tk, LV_OBJ_FLAG_CLICKABLE);
        }

        s_hr_line = lv_line_create(dial);
        lv_obj_set_style_line_width(s_hr_line, 6, LV_PART_MAIN);
        lv_obj_set_style_line_color(s_hr_line, lv_color_hex(COL_TEXT), LV_PART_MAIN);
        lv_obj_set_style_line_rounded(s_hr_line, true, LV_PART_MAIN);

        s_min_line = lv_line_create(dial);
        lv_obj_set_style_line_width(s_min_line, 4, LV_PART_MAIN);
        lv_obj_set_style_line_color(s_min_line, lv_color_hex(acc), LV_PART_MAIN);
        lv_obj_set_style_line_rounded(s_min_line, true, LV_PART_MAIN);

        s_sec_line = lv_line_create(dial);
        lv_obj_set_style_line_width(s_sec_line, 2, LV_PART_MAIN);
        lv_obj_set_style_line_color(s_sec_line, lv_color_hex(COL_RED), LV_PART_MAIN);
        lv_obj_set_style_line_rounded(s_sec_line, true, LV_PART_MAIN);

        lv_obj_t *cap = lv_obj_create(dial);
        lv_obj_set_size(cap, 12, 12);
        lv_obj_center(cap);
        lv_obj_set_style_bg_color(cap, lv_color_hex(COL_RED), LV_PART_MAIN);
        lv_obj_set_style_border_width(cap, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(cap, LV_RADIUS_CIRCLE, LV_PART_MAIN);

        s_analog_sub = makeLabel(s_hero, "CHRONOGRAPH", &lv_font_montserrat_14, acc2);
        lv_obj_align(s_analog_sub, LV_ALIGN_BOTTOM_MID, 0, 0);
    } else if (s_face == 2) {
        // === FACE 2: LIVE MATRIX DIGITAL RAIN ===
        s_hero = makeCard(root, SCREEN_W - 24, 270, COL_GREEN);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x010703), LV_PART_MAIN);
        lv_obj_add_flag(s_hero, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_hero, onCycleFace, LV_EVENT_CLICKED, nullptr);

        for (int c = 0; c < MAT_COLS; ++c) {
            s_mat_head[c] = (c * 5) % 16;
            s_mat_cols[c] = makeLabel(s_hero, "", &lv_font_montserrat_14, (c % 3 == 0) ? 0x00FF88 : 0x0A6B33);
            lv_obj_set_pos(s_mat_cols[c], 4 + c * 26, 0);
            lv_obj_clear_flag(s_mat_cols[c], LV_OBJ_FLAG_CLICKABLE);
        }

        lv_obj_t *tpill = lv_obj_create(s_hero);
        lv_obj_set_size(tpill, 320, 110);
        lv_obj_center(tpill);
        lv_obj_set_style_bg_color(tpill, lv_color_hex(0x000000), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(tpill, LV_OPA_80, LV_PART_MAIN);
        lv_obj_set_style_border_color(tpill, lv_color_hex(COL_GREEN), LV_PART_MAIN);
        lv_obj_set_style_border_width(tpill, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(tpill, 14, LV_PART_MAIN);
        lv_obj_clear_flag(tpill, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(tpill, LV_OBJ_FLAG_CLICKABLE);

        s_mat_time = makeLabel(tpill, "12:00 PM", &lv_font_montserrat_48, COL_GREEN);
        lv_obj_align(s_mat_time, LV_ALIGN_TOP_MID, 0, 2);

        s_mat_sub = makeLabel(tpill, "MATRIX LIVE", &lv_font_montserrat_14, 0xA0FFCC);
        lv_obj_align(s_mat_sub, LV_ALIGN_BOTTOM_MID, 0, -2);
    } else if (s_face == 3) {
        // === FACE 3: ASTRONOMICAL MOON PHASE & SOLAR ORRERY ===
        s_hero = makeCard(root, SCREEN_W - 24, 270, COL_PURPLE);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x04030D), LV_PART_MAIN);
        lv_obj_add_flag(s_hero, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_hero, onCycleFace, LV_EVENT_CLICKED, nullptr);

        lv_obj_t *orr = lv_obj_create(s_hero);
        lv_obj_set_size(orr, 184, 184);
        lv_obj_align(orr, LV_ALIGN_TOP_LEFT, 0, 2);
        lv_obj_set_style_bg_opa(orr, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_color(orr, lv_color_hex(0x241B47), LV_PART_MAIN);
        lv_obj_set_style_border_width(orr, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(orr, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_clear_flag(orr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(orr, LV_OBJ_FLAG_CLICKABLE);

        const int ring_sz[3] = {132, 96, 60};
        for (int r : ring_sz) {
            lv_obj_t *rg = lv_obj_create(orr);
            lv_obj_set_size(rg, r, r);
            lv_obj_center(rg);
            lv_obj_set_style_bg_opa(rg, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_border_color(rg, lv_color_hex(0x1E1838), LV_PART_MAIN);
            lv_obj_set_style_border_width(rg, 1, LV_PART_MAIN);
            lv_obj_set_style_radius(rg, LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_clear_flag(rg, LV_OBJ_FLAG_CLICKABLE);
        }

        lv_obj_t *sun = lv_obj_create(orr);
        lv_obj_set_size(sun, 22, 22);
        lv_obj_center(sun);
        lv_obj_set_style_bg_color(sun, lv_color_hex(0xFFCC33), LV_PART_MAIN);
        lv_obj_set_style_border_width(sun, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(sun, LV_RADIUS_CIRCLE, LV_PART_MAIN);

        const uint32_t pcols[4] = {0xBBBBCC, 0xFFAA55, 0x00D8FF, 0xFF4455};
        const int pszs[4] = {7, 9, 10, 8};
        for (int i = 0; i < 4; ++i) {
            s_planets[i] = lv_obj_create(orr);
            lv_obj_set_size(s_planets[i], pszs[i], pszs[i]);
            lv_obj_set_style_bg_color(s_planets[i], lv_color_hex(pcols[i]), LV_PART_MAIN);
            lv_obj_set_style_border_width(s_planets[i], 0, LV_PART_MAIN);
            lv_obj_set_style_radius(s_planets[i], LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_clear_flag(s_planets[i], LV_OBJ_FLAG_CLICKABLE);
        }

        lv_obj_t *moon = lv_obj_create(s_hero);
        lv_obj_set_size(moon, 78, 78);
        lv_obj_align(moon, LV_ALIGN_TOP_RIGHT, -36, 12);
        lv_obj_set_style_bg_color(moon, lv_color_hex(0xEEF4FF), LV_PART_MAIN);
        lv_obj_set_style_border_color(moon, lv_color_hex(0x7090FF), LV_PART_MAIN);
        lv_obj_set_style_border_width(moon, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(moon, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_clip_corner(moon, true, LV_PART_MAIN);
        lv_obj_clear_flag(moon, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(moon, LV_OBJ_FLAG_CLICKABLE);

        s_moon_shadow = lv_obj_create(moon);
        lv_obj_set_size(s_moon_shadow, 76, 76);
        lv_obj_center(s_moon_shadow);
        lv_obj_set_style_bg_color(s_moon_shadow, lv_color_hex(0x09081A), LV_PART_MAIN);
        lv_obj_set_style_border_width(s_moon_shadow, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_moon_shadow, LV_RADIUS_CIRCLE, LV_PART_MAIN);

        s_orrery_time = makeLabel(s_hero, "12:00 PM", &lv_font_montserrat_28, COL_TEXT);
        lv_obj_align(s_orrery_time, LV_ALIGN_TOP_RIGHT, -10, 112);

        s_moon_lbl = makeLabel(s_hero, "MOON PHASE", &lv_font_montserrat_14, COL_PURPLE);
        lv_obj_align(s_moon_lbl, LV_ALIGN_BOTTOM_MID, 0, -2);
        lv_obj_set_style_text_align(s_moon_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    } else {
        // === FACE 4: GHOSTGOTCHI CYBER-PET ===
        s_hero = makeCard(root, SCREEN_W - 24, 270, COL_GREEN);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x030B08), LV_PART_MAIN);
        lv_obj_add_flag(s_hero, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_hero, onPetTap, LV_EVENT_CLICKED, nullptr);

        s_pet_time = makeLabel(s_hero, "12:00 PM  |  MON DEC 28", &lv_font_montserrat_14, COL_TEXT);
        lv_obj_align(s_pet_time, LV_ALIGN_TOP_LEFT, 2, 2);

        lv_obj_t *b_next = makeButton(s_hero, "FACE >", 78, 28, acc, COL_CARD_ALT, &lv_font_montserrat_12);
        lv_obj_align(b_next, LV_ALIGN_TOP_RIGHT, 0, -2);
        lv_obj_add_event_cb(b_next, onCycleFace, LV_EVENT_CLICKED, nullptr);

        s_pet_face = makeLabel(s_hero, "( o_o )", &lv_font_montserrat_48, COL_GREEN);
        lv_obj_align(s_pet_face, LV_ALIGN_CENTER, 0, -22);

        s_pet_say = makeLabel(s_hero, "TAP ME TO PET! +15 XP", &lv_font_montserrat_14, COL_AMBER);
        lv_obj_align(s_pet_say, LV_ALIGN_CENTER, 0, 38);

        s_pet_stats = makeLabel(s_hero, "LV.1 GHOST | APs:0 BLE:0", &lv_font_montserrat_14, COL_CYAN);
        lv_obj_align(s_pet_stats, LV_ALIGN_BOTTOM_MID, 0, -22);

        s_pet_xp_bar = lv_bar_create(s_hero);
        lv_obj_set_size(s_pet_xp_bar, SCREEN_W - 56, 10);
        lv_obj_align(s_pet_xp_bar, LV_ALIGN_BOTTOM_MID, 0, -2);
        lv_bar_set_range(s_pet_xp_bar, 0, 100);
        lv_obj_set_style_bg_color(s_pet_xp_bar, lv_color_hex(0x122620), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_pet_xp_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_pet_xp_bar, 5, LV_PART_MAIN);
    }

    // Bottom Quick Dock (inset clear of curved bottom corners!)
    lv_obj_t *btn_ai = makeButton(root, "GHOST AI", 184, 54, COL_PURPLE, 0x160D26, &lv_font_montserrat_20);
    lv_obj_align(btn_ai, LV_ALIGN_BOTTOM_LEFT, 0, -52);
    lv_obj_add_event_cb(btn_ai, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::AiGhost)));

    lv_obj_t *btn_apps = makeButton(root, "ALL APPS", 184, 54, acc, 0x091A26, &lv_font_montserrat_20);
    lv_obj_align(btn_apps, LV_ALIGN_BOTTOM_RIGHT, 0, -52);
    lv_obj_add_event_cb(btn_apps, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Launcher)));

    lv_obj_t *btn_wifi = makeButton(root, "WI-FI", 112, 42, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(btn_wifi, LV_ALIGN_BOTTOM_LEFT, 12, -2);
    lv_obj_add_event_cb(btn_wifi, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::WifiRecon)));

    lv_obj_t *btn_arc = makeButton(root, "ARCADE", 112, 42, COL_RED, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(btn_arc, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_add_event_cb(btn_arc, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Arcade)));

    lv_obj_t *btn_set = makeButton(root, "SETUP", 112, 42, acc, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(btn_set, LV_ALIGN_BOTTOM_RIGHT, -12, -2);
    lv_obj_add_event_cb(btn_set, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Settings)));

    wfRefresh(nullptr);
    uint32_t period_ms = (s_face == 2 || s_face == 3) ? 160 : 450;
    lv_timer_t *tmr = lv_timer_create(wfRefresh, period_ms, nullptr);
    return {root, tmr, onExitWf};
}

} // namespace cipher::ui
