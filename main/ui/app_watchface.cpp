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

// Face 0 (Cyber HUD)
lv_obj_t *s_hm_lbl = nullptr;
lv_obj_t *s_sec_lbl = nullptr;
lv_obj_t *s_date_lbl = nullptr;
lv_obj_t *s_weather_lbl = nullptr;
lv_obj_t *s_steps_num = nullptr;
lv_obj_t *s_steps_sub = nullptr;
lv_obj_t *s_net_lbl = nullptr;
lv_obj_t *s_net_sub = nullptr;

// Face 1 (Analog Chronograph)
lv_obj_t *s_hr_line = nullptr;
lv_obj_t *s_min_line = nullptr;
lv_obj_t *s_sec_line = nullptr;
lv_point_precise_t s_hr_pts[2] = {};
lv_point_precise_t s_min_pts[2] = {};
lv_point_precise_t s_sec_pts[2] = {};
lv_obj_t *s_analog_sub = nullptr;

// Face 2 (Matrix Rain)
constexpr int MAT_COLS = 12;
lv_obj_t *s_mat_cols[MAT_COLS] = {};
int s_mat_head[MAT_COLS] = {};
lv_obj_t *s_mat_time = nullptr;
lv_obj_t *s_mat_sub = nullptr;

// Face 3 (Moon Orrery)
lv_obj_t *s_moon_shadow = nullptr;
lv_obj_t *s_moon_lbl = nullptr;
lv_obj_t *s_orrery_time = nullptr;
lv_obj_t *s_planets[4] = {};
float s_orbit_tick = 0.0f;

// Face 4 (Ghostgotchi)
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
        case 1: return "ANALOG";
        case 2: return "MATRIX";
        case 3: return "ORRERY";
        case 4: return "GHOST PET";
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
    else if (frac < 0.22) out_name = "WAX CRESCENT";
    else if (frac < 0.28) out_name = "1ST QUARTER";
    else if (frac < 0.47) out_name = "WAX GIBBOUS";
    else if (frac < 0.53) out_name = "FULL MOON";
    else if (frac < 0.72) out_name = "WAN GIBBOUS";
    else if (frac < 0.78) out_name = "LAST QUARTER";
    else out_name = "WAN CRESCENT";
}

void onDockBtn(lv_event_t *e)
{
    if (UiManager::instance().isNavGuarded()) return;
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
        "READY TO SCAN THE ETHER!",
        "RF SIGNAL TASTES DELICIOUS!",
        "BEST WRIST CYBERDECK EVER!",
    };
    if (s_pet_say) {
        lv_label_set_text(s_pet_say, QUIPS[cfg.pet_pets % 5]);
    }
}

void addFacePill(lv_obj_t *parent, uint32_t acc)
{
    lv_obj_t *b = makeButton(parent, "FACE >", 92, 34, acc, COL_CARD_ALT, fontCaption());
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, 2, -2);
    lv_obj_add_event_cb(b, onCycleFace, LV_EVENT_CLICKED, nullptr);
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
    bool use_f = ConfigStore::instance().isWeatherFahrenheit();

    char wbuf[96];
    if (w.valid && cr.valid) {
        int temp = static_cast<int>(std::round(use_f ? w.temp_f : w.temp_c));
        std::snprintf(wbuf, sizeof(wbuf), "%d%c %.10s | BTC $%.0f",
                      temp, use_f ? 'F' : 'C', w.condition, cr.btc_usd);
    } else if (w.valid) {
        int temp = static_cast<int>(std::round(use_f ? w.temp_f : w.temp_c));
        std::snprintf(wbuf, sizeof(wbuf), "%d%c  %.18s", temp, use_f ? 'F' : 'C', w.condition);
    } else if (cr.valid) {
        std::snprintf(wbuf, sizeof(wbuf), "BTC $%.0f | ETH $%.0f", cr.btc_usd, cr.eth_usd);
    } else if (ws.sta_connected) {
        std::snprintf(wbuf, sizeof(wbuf), "Syncing Weather & BTC...");
    } else {
        std::snprintf(wbuf, sizeof(wbuf), "Join Wi-Fi for Weather");
    }

    int h12 = t.tm_hour % 12;
    if (h12 == 0) h12 = 12;
    const char *ampm = (t.tm_hour >= 12) ? "PM" : "AM";

    if (s_face == 0 && s_hm_lbl) {
        lv_label_set_text_fmt(s_hm_lbl, "%d:%02d", h12, t.tm_min);
        lv_label_set_text_fmt(s_sec_lbl, ":%02d %s", t.tm_sec, ampm);
        lv_label_set_text_fmt(s_date_lbl, "%s  %s %02d", WDAYS[wd], MONS[mo], t.tm_mday);
        if (s_weather_lbl) lv_label_set_text(s_weather_lbl, wbuf);

        if (s_steps_num) {
            lv_label_set_text_fmt(s_steps_num, "%lu", static_cast<unsigned long>(im.steps));
        }
        if (s_steps_sub) {
            int pct = std::min<int>(100, static_cast<int>((im.steps * 100UL) / 6000UL));
            lv_label_set_text_fmt(s_steps_sub, "STEPS (%d%%)", pct);
        }
        if (s_net_lbl && s_net_sub) {
            if (ws.sta_connected) {
                lv_label_set_text(s_net_lbl, ws.sta_ip.c_str());
                lv_obj_set_style_text_color(s_net_lbl, lv_color_hex(COL_GREEN), LV_PART_MAIN);
                lv_label_set_text(s_net_sub, "WEB DECK IP");
            } else {
                lv_label_set_text(s_net_lbl, "192.168.4.1");
                lv_obj_set_style_text_color(s_net_lbl, lv_color_hex(COL_AMBER), LV_PART_MAIN);
                lv_label_set_text(s_net_sub, "AP / BT READY");
            }
        }
    } else if (s_face == 1 && s_hr_line && s_min_line && s_sec_line) {
        constexpr float CX = 104.0f;
        constexpr float CY = 104.0f;
        float sec_a = (static_cast<float>(t.tm_sec) / 60.0f) * 6.2831853f - 1.5707963f;
        float min_a = ((static_cast<float>(t.tm_min) + static_cast<float>(t.tm_sec) / 60.0f) / 60.0f) * 6.2831853f - 1.5707963f;
        float hr_a  = ((static_cast<float>(t.tm_hour % 12) + static_cast<float>(t.tm_min) / 60.0f) / 12.0f) * 6.2831853f - 1.5707963f;

        s_hr_pts[0]  = {static_cast<lv_value_precise_t>(CX), static_cast<lv_value_precise_t>(CY)};
        s_hr_pts[1]  = {static_cast<lv_value_precise_t>(CX + std::cos(hr_a) * 52.0f),
                        static_cast<lv_value_precise_t>(CY + std::sin(hr_a) * 52.0f)};
        lv_line_set_points(s_hr_line, s_hr_pts, 2);

        s_min_pts[0] = {static_cast<lv_value_precise_t>(CX), static_cast<lv_value_precise_t>(CY)};
        s_min_pts[1] = {static_cast<lv_value_precise_t>(CX + std::cos(min_a) * 78.0f),
                        static_cast<lv_value_precise_t>(CY + std::sin(min_a) * 78.0f)};
        lv_line_set_points(s_min_line, s_min_pts, 2);

        s_sec_pts[0] = {static_cast<lv_value_precise_t>(CX - std::cos(sec_a) * 14.0f),
                        static_cast<lv_value_precise_t>(CY - std::sin(sec_a) * 14.0f)};
        s_sec_pts[1] = {static_cast<lv_value_precise_t>(CX + std::cos(sec_a) * 88.0f),
                        static_cast<lv_value_precise_t>(CY + std::sin(sec_a) * 88.0f)};
        lv_line_set_points(s_sec_line, s_sec_pts, 2);

        if (s_analog_sub) {
            lv_label_set_text_fmt(s_analog_sub, "%s %s %02d  |  %lu STEPS",
                                  WDAYS[wd], MONS[mo], t.tm_mday, static_cast<unsigned long>(im.steps));
        }
    } else if (s_face == 2 && s_mat_time) {
        static const char GLYPHS[] = "0123456789ABCDEF#$%*+-=<>";
        for (int c = 0; c < MAT_COLS; ++c) {
            if (!s_mat_cols[c]) continue;
            s_mat_head[c] = (s_mat_head[c] + 1) % 14;
            char col_txt[40];
            int pos = 0;
            for (int r = 0; r < 10; ++r) {
                int dist = (s_mat_head[c] - r + 14) % 14;
                col_txt[pos++] = (dist < 5)
                    ? GLYPHS[(std::rand() + c * 7 + r * 3) % (sizeof(GLYPHS) - 1)]
                    : ' ';
                col_txt[pos++] = '\n';
            }
            col_txt[pos > 0 ? pos - 1 : 0] = '\0';
            lv_label_set_text(s_mat_cols[c], col_txt);
        }
        lv_label_set_text_fmt(s_mat_time, "%d:%02d %s", h12, t.tm_min, ampm);
        if (s_mat_sub) {
            lv_label_set_text_fmt(s_mat_sub, "%s %s %02d | %lu STEPS",
                                  WDAYS[wd], MONS[mo], t.tm_mday, static_cast<unsigned long>(im.steps));
        }
    } else if (s_face == 3 && s_orrery_time) {
        float age = 0.0f;
        int pct = 0;
        const char *mname = "MOON";
        computeMoonPhase(now, age, pct, mname);

        if (s_moon_shadow) {
            double frac = age / 29.53058867;
            int shift_x = (frac < 0.5)
                ? static_cast<int>(-frac * 2.0 * 74.0)
                : static_cast<int>((1.0 - frac) * 2.0 * 74.0);
            lv_obj_align(s_moon_shadow, LV_ALIGN_CENTER, shift_x, 0);
        }
        if (s_moon_lbl) {
            lv_label_set_text_fmt(s_moon_lbl, "%s (%d%%)", mname, pct);
        }
        lv_label_set_text_fmt(s_orrery_time, "%d:%02d %s", h12, t.tm_min, ampm);

        s_orbit_tick += 0.12f;
        constexpr float RADS[4]   = {28.0f, 44.0f, 62.0f, 78.0f};
        constexpr float SPEEDS[4] = {1.7f, 1.1f, 0.7f, 0.45f};
        for (int i = 0; i < 4; ++i) {
            if (!s_planets[i]) continue;
            float a = s_orbit_tick * SPEEDS[i] + i * 1.5f;
            lv_obj_align(s_planets[i], LV_ALIGN_CENTER,
                         static_cast<int>(std::cos(a) * RADS[i]),
                         static_cast<int>(std::sin(a) * RADS[i]));
        }
    } else if (s_face == 4 && s_pet_face) {
        s_pet_anim_tick++;
        int64_t now_us = esp_timer_get_time();
        auto sn = WifiRecon::instance().getSnifferStats();
        auto aps = WifiRecon::instance().getScanResults();
        int ble_cnt = BleRadar::instance().getPhoneCount() + BleRadar::instance().getTrackerCount() +
                      BleRadar::instance().getSurveillanceCount();
        int alerts = BleRadar::instance().getTrackerCount() + BleRadar::instance().getSurveillanceCount();

        int pet_xp = ConfigStore::instance().getPetXp();
        int pet_pets = ConfigStore::instance().getPetPets();
        int total_xp = pet_xp + static_cast<int>(im.steps / 20) +
                       static_cast<int>(aps.size() * 5) + ble_cnt * 3;
        int lvl = 1 + (total_xp / 100);
        int xp_in_lvl = total_xp % 100;

        const char *face = "( o_o )";
        const char *mood = "TAP ME TO PET! +15 XP";
        uint32_t fcol = accentPrimary();

        if (sn.deauth_alert || alerts > 0) {
            face = (s_pet_anim_tick % 2 == 0) ? "( O_O )!" : "( @_@ )!";
            mood = sn.deauth_alert ? "DEAUTH FLOOD ALERT!" : "TRACKER / CAM NEARBY!";
            fcol = COL_RED;
        } else if (now_us < s_pet_happy_until_us) {
            face = (s_pet_anim_tick % 2 == 0) ? "( ^o^ )" : "( *_* )";
            fcol = COL_GREEN;
            mood = nullptr;
        } else if (p.battery_percent <= 20 && !p.charging) {
            face = "( x_x )";
            mood = "LOW BATTERY! PLUG IN!";
            fcol = COL_AMBER;
        } else {
            static const char *IDLE_FACES[] = {"( o_o )", "( o_O )", "( -_- )", "( ^_^ )"};
            face = IDLE_FACES[(s_pet_anim_tick / 3) % 4];
            mood = ws.sta_connected ? "ONLINE — TAP TO PET!" : "TAP TO PET! +15 XP";
        }

        lv_label_set_text(s_pet_face, face);
        lv_obj_set_style_text_color(s_pet_face, lv_color_hex(fcol), LV_PART_MAIN);
        if (mood && s_pet_say) lv_label_set_text(s_pet_say, mood);
        if (s_pet_time) {
            lv_label_set_text_fmt(s_pet_time, "%d:%02d %s  %s %02d", h12, t.tm_min, ampm, MONS[mo], t.tm_mday);
        }
        if (s_pet_stats) {
            lv_label_set_text_fmt(s_pet_stats, "LV.%d | APs:%zu | PETS:%d", lvl, aps.size(), pet_pets);
        }
        if (s_pet_xp_bar) lv_bar_set_value(s_pet_xp_bar, xp_in_lvl, LV_ANIM_OFF);
    }
}

void onExitWf()
{
    s_hero = nullptr;
    s_hm_lbl = s_sec_lbl = s_date_lbl = s_weather_lbl = nullptr;
    s_steps_num = s_steps_sub = s_net_lbl = s_net_sub = nullptr;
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
    s_face = ConfigStore::instance().getWatchfaceIdx() % 5;
    if (s_face < 0) s_face = 0;
    uint32_t acc = accentPrimary();
    uint32_t acc2 = accentSecondary();

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(root, 8, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    if (s_face == 0) {
        // === FACE 0: CYBER HUD (168px clock + 84px 2-col Steps/Net + 114px dock) ===
        s_hero = makeCard(root, CONTENT_W, 168, acc);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_border_width(s_hero, 2, LV_PART_MAIN);

        s_date_lbl = makeLabel(s_hero, "MON  DEC 28", fontBody(), COL_TEXT);
        lv_obj_align(s_date_lbl, LV_ALIGN_TOP_LEFT, 0, 2);

        addFacePill(s_hero, acc);

        s_hm_lbl = makeLabel(s_hero, "12:00", fontHero(), acc);
        lv_obj_align(s_hm_lbl, LV_ALIGN_CENTER, -46, 2);

        s_sec_lbl = makeLabel(s_hero, ":00 PM", &lv_font_montserrat_24, acc2);
        lv_obj_align_to(s_sec_lbl, s_hm_lbl, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -6);

        s_weather_lbl = makeLabel(s_hero, "Weather & BTC", fontCaption(), COL_AMBER);
        lv_label_set_long_mode(s_weather_lbl, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(s_weather_lbl, CONTENT_W - 28);
        lv_obj_set_style_text_align(s_weather_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_align(s_weather_lbl, LV_ALIGN_BOTTOM_MID, 0, 2);

        // Two tappable glanceable tiles: STEPS (left) + WEB/NET (right)
        lv_obj_t *c_steps = makeCard(root, 185, 84, COL_GREEN);
        lv_obj_set_pos(c_steps, 0, 176);
        lv_obj_set_style_pad_all(c_steps, 10, LV_PART_MAIN);
        lv_obj_add_flag(c_steps, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(c_steps, onDockBtn, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<intptr_t>(AppId::ImuLab)));
        s_steps_num = makeLabel(c_steps, "0", fontMetric(), COL_GREEN);
        lv_obj_align(s_steps_num, LV_ALIGN_TOP_LEFT, 2, 0);
        s_steps_sub = makeLabel(c_steps, "STEPS (0%)", fontCaption(), COL_MUTED);
        lv_obj_align(s_steps_sub, LV_ALIGN_BOTTOM_LEFT, 2, 0);

        lv_obj_t *c_net = makeCard(root, 185, 84, COL_BORDER);
        lv_obj_set_pos(c_net, 197, 176);
        lv_obj_set_style_pad_all(c_net, 10, LV_PART_MAIN);
        lv_obj_add_flag(c_net, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(c_net, onDockBtn, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Settings)));
        s_net_lbl = makeLabel(c_net, "192.168.4.1", fontBody(), COL_CYAN);
        lv_label_set_long_mode(s_net_lbl, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(s_net_lbl, 162);
        lv_obj_align(s_net_lbl, LV_ALIGN_TOP_LEFT, 2, 6);
        s_net_sub = makeLabel(c_net, "AP / BT READY", fontCaption(), COL_MUTED);
        lv_obj_align(s_net_sub, LV_ALIGN_BOTTOM_LEFT, 2, 0);
    } else if (s_face == 1) {
        // === FACE 1: NEON ANALOG CHRONOGRAPH ===
        s_hero = makeCard(root, CONTENT_W, 260, acc);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x03060B), LV_PART_MAIN);
        addFacePill(s_hero, acc);

        lv_obj_t *dial = lv_obj_create(s_hero);
        lv_obj_set_size(dial, 208, 208);
        lv_obj_align(dial, LV_ALIGN_TOP_MID, -16, -2);
        lv_obj_set_style_bg_color(dial, lv_color_hex(0x050912), LV_PART_MAIN);
        lv_obj_set_style_border_color(dial, lv_color_hex(acc), LV_PART_MAIN);
        lv_obj_set_style_border_width(dial, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(dial, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_pad_all(dial, 0, LV_PART_MAIN);
        lv_obj_clear_flag(dial, LV_OBJ_FLAG_SCROLLABLE);

        for (int h = 0; h < 12; ++h) {
            float a = static_cast<float>(h) * 0.5235988f - 1.5707963f;
            lv_obj_t *tk = lv_obj_create(dial);
            bool major = (h % 3 == 0);
            lv_obj_set_size(tk, major ? 8 : 4, major ? 8 : 4);
            lv_obj_align(tk, LV_ALIGN_CENTER, static_cast<int>(std::cos(a) * 88.0f), static_cast<int>(std::sin(a) * 88.0f));
            lv_obj_set_style_bg_color(tk, lv_color_hex(major ? acc : COL_MUTED), LV_PART_MAIN);
            lv_obj_set_style_border_width(tk, 0, LV_PART_MAIN);
            lv_obj_set_style_radius(tk, LV_RADIUS_CIRCLE, LV_PART_MAIN);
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

        s_analog_sub = makeLabel(s_hero, "CHRONOGRAPH", fontCaption(), acc2);
        lv_obj_align(s_analog_sub, LV_ALIGN_BOTTOM_MID, 0, 2);
    } else if (s_face == 2) {
        // === FACE 2: MATRIX DIGITAL RAIN ===
        s_hero = makeCard(root, CONTENT_W, 260, COL_GREEN);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x010703), LV_PART_MAIN);

        for (int c = 0; c < MAT_COLS; ++c) {
            s_mat_head[c] = (c * 5) % 14;
            s_mat_cols[c] = makeLabel(s_hero, "", fontCaption(), (c % 3 == 0) ? 0x00FF88 : 0x0A6B33);
            lv_obj_set_pos(s_mat_cols[c], 4 + c * 29, 0);
        }

        lv_obj_t *tpill = lv_obj_create(s_hero);
        lv_obj_set_size(tpill, 324, 114);
        lv_obj_center(tpill);
        lv_obj_set_style_bg_color(tpill, lv_color_hex(0x000000), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(tpill, LV_OPA_80, LV_PART_MAIN);
        lv_obj_set_style_border_color(tpill, lv_color_hex(COL_GREEN), LV_PART_MAIN);
        lv_obj_set_style_border_width(tpill, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(tpill, 14, LV_PART_MAIN);
        lv_obj_clear_flag(tpill, LV_OBJ_FLAG_SCROLLABLE);

        s_mat_time = makeLabel(tpill, "12:00 PM", fontHero(), COL_GREEN);
        lv_obj_align(s_mat_time, LV_ALIGN_TOP_MID, 0, 4);

        s_mat_sub = makeLabel(tpill, "MATRIX LIVE", fontCaption(), 0xA0FFCC);
        lv_obj_align(s_mat_sub, LV_ALIGN_BOTTOM_MID, 0, -2);

        addFacePill(s_hero, COL_GREEN);
    } else if (s_face == 3) {
        // === FACE 3: MOON PHASE & SOLAR ORRERY ===
        s_hero = makeCard(root, CONTENT_W, 260, COL_PURPLE);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x04030D), LV_PART_MAIN);

        lv_obj_t *orr = lv_obj_create(s_hero);
        lv_obj_set_size(orr, 174, 174);
        lv_obj_align(orr, LV_ALIGN_TOP_LEFT, 0, 6);
        lv_obj_set_style_bg_opa(orr, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_color(orr, lv_color_hex(0x241B47), LV_PART_MAIN);
        lv_obj_set_style_border_width(orr, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(orr, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_clear_flag(orr, LV_OBJ_FLAG_SCROLLABLE);

        for (int r : {124, 88, 56}) {
            lv_obj_t *rg = lv_obj_create(orr);
            lv_obj_set_size(rg, r, r);
            lv_obj_center(rg);
            lv_obj_set_style_bg_opa(rg, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_border_color(rg, lv_color_hex(0x1E1838), LV_PART_MAIN);
            lv_obj_set_style_border_width(rg, 1, LV_PART_MAIN);
            lv_obj_set_style_radius(rg, LV_RADIUS_CIRCLE, LV_PART_MAIN);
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
        }

        lv_obj_t *moon = lv_obj_create(s_hero);
        lv_obj_set_size(moon, 74, 74);
        lv_obj_align(moon, LV_ALIGN_TOP_RIGHT, -36, 44);
        lv_obj_set_style_bg_color(moon, lv_color_hex(0xEEF4FF), LV_PART_MAIN);
        lv_obj_set_style_border_color(moon, lv_color_hex(0x7090FF), LV_PART_MAIN);
        lv_obj_set_style_border_width(moon, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(moon, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_clip_corner(moon, true, LV_PART_MAIN);
        lv_obj_clear_flag(moon, LV_OBJ_FLAG_SCROLLABLE);

        s_moon_shadow = lv_obj_create(moon);
        lv_obj_set_size(s_moon_shadow, 72, 72);
        lv_obj_center(s_moon_shadow);
        lv_obj_set_style_bg_color(s_moon_shadow, lv_color_hex(0x09081A), LV_PART_MAIN);
        lv_obj_set_style_border_width(s_moon_shadow, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_moon_shadow, LV_RADIUS_CIRCLE, LV_PART_MAIN);

        s_orrery_time = makeLabel(s_hero, "12:00 PM", fontMetric(), COL_TEXT);
        lv_obj_align(s_orrery_time, LV_ALIGN_TOP_RIGHT, -4, 132);

        s_moon_lbl = makeLabel(s_hero, "MOON PHASE", fontBody(), COL_PURPLE);
        lv_obj_align(s_moon_lbl, LV_ALIGN_BOTTOM_MID, 0, 0);

        addFacePill(s_hero, COL_PURPLE);
    } else {
        // === FACE 4: GHOSTGOTCHI CYBER-PET ===
        s_hero = makeCard(root, CONTENT_W, 260, COL_GREEN);
        lv_obj_align(s_hero, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(s_hero, lv_color_hex(0x030B08), LV_PART_MAIN);
        lv_obj_add_flag(s_hero, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_hero, onPetTap, LV_EVENT_CLICKED, nullptr);

        s_pet_time = makeLabel(s_hero, "12:00 PM", fontBody(), COL_TEXT);
        lv_obj_align(s_pet_time, LV_ALIGN_TOP_LEFT, 2, 2);

        addFacePill(s_hero, acc);

        s_pet_face = makeLabel(s_hero, "( o_o )", fontHero(), COL_GREEN);
        lv_obj_align(s_pet_face, LV_ALIGN_CENTER, 0, -18);

        s_pet_say = makeLabel(s_hero, "TAP ME TO PET! +15 XP", fontCaption(), COL_AMBER);
        lv_obj_align(s_pet_say, LV_ALIGN_CENTER, 0, 42);

        s_pet_stats = makeLabel(s_hero, "LV.1 | APs:0 | PETS:0", fontCaption(), COL_CYAN);
        lv_obj_align(s_pet_stats, LV_ALIGN_BOTTOM_MID, 0, -20);

        s_pet_xp_bar = lv_bar_create(s_hero);
        lv_obj_set_size(s_pet_xp_bar, CONTENT_W - 32, 10);
        lv_obj_align(s_pet_xp_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_bar_set_range(s_pet_xp_bar, 0, 100);
        lv_obj_set_style_bg_color(s_pet_xp_bar, lv_color_hex(0x122620), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_pet_xp_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_pet_xp_bar, 5, LV_PART_MAIN);
    }

    // Bottom Quick Dock (2 big rows, bottom row inset clear of curved bezel corners!)
    lv_obj_t *btn_ai = makeButton(root, "GHOST AI", 185, 56, COL_PURPLE, 0x160D26, fontBtn());
    lv_obj_align(btn_ai, LV_ALIGN_BOTTOM_LEFT, 0, -56);
    lv_obj_add_event_cb(btn_ai, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::AiGhost)));

    lv_obj_t *btn_apps = makeButton(root, "ALL APPS", 185, 56, acc, 0x091A26, fontBtn());
    lv_obj_align(btn_apps, LV_ALIGN_BOTTOM_RIGHT, 0, -56);
    lv_obj_add_event_cb(btn_apps, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Launcher)));

    lv_obj_t *btn_wifi = makeButton(root, "WI-FI", 110, 46, COL_GREEN, COL_CARD_ALT, fontBody());
    lv_obj_align(btn_wifi, LV_ALIGN_BOTTOM_LEFT, 12, 0);
    lv_obj_add_event_cb(btn_wifi, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::WifiRecon)));

    lv_obj_t *btn_ble = makeButton(root, "RADAR", 112, 46, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_align(btn_ble, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(btn_ble, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::BleRadar)));

    lv_obj_t *btn_set = makeButton(root, "SETUP", 110, 46, acc, COL_CARD_ALT, fontBody());
    lv_obj_align(btn_set, LV_ALIGN_BOTTOM_RIGHT, -12, 0);
    lv_obj_add_event_cb(btn_set, onDockBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(AppId::Settings)));

    wfRefresh(nullptr);
    uint32_t period_ms = (s_face == 2 || s_face == 3) ? 180 : 450;
    lv_timer_t *tmr = lv_timer_create(wfRefresh, period_ms, nullptr);
    return {root, tmr, onExitWf};
}

} // namespace cipher::ui
