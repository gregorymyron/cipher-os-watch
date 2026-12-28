#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_reticle = nullptr;
lv_obj_t *s_dot = nullptr;
lv_obj_t *s_level_lbl = nullptr;
lv_obj_t *s_vals_lbl = nullptr;
lv_obj_t *s_stats_lbl = nullptr;
bool s_was_level = false;

void refreshImuUi(lv_timer_t *)
{
    if (!s_dot || !s_vals_lbl) return;
    auto im = BoardHal::instance().getImu();

    int dx = std::clamp(static_cast<int>(im.roll * 1.8f), -74, 74);
    int dy = std::clamp(static_cast<int>(im.pitch * 1.8f), -74, 74);
    lv_obj_align(s_dot, LV_ALIGN_CENTER, dx, dy);

    bool level = (std::fabs(im.pitch) < 1.8f && std::fabs(im.roll) < 1.8f);
    if (level && !s_was_level) {
        BoardHal::instance().hapticPulseMs(18);
    }
    s_was_level = level;

    lv_obj_set_style_bg_color(s_dot, lv_color_hex(level ? COL_GREEN : accentPrimary()), LV_PART_MAIN);
    if (s_reticle) {
        lv_obj_set_style_border_color(s_reticle, lv_color_hex(level ? COL_GREEN : COL_BORDER), LV_PART_MAIN);
    }
    if (s_level_lbl) {
        lv_label_set_text_fmt(s_level_lbl, level ? "LEVEL LOCKED  (%.1f / %.1f)" : "PITCH %+.1f   ROLL %+.1f",
                              im.pitch, im.roll);
        lv_obj_set_style_text_color(s_level_lbl, lv_color_hex(level ? COL_GREEN : COL_TEXT), LV_PART_MAIN);
    }

    lv_label_set_text_fmt(s_vals_lbl,
                          "ACCEL : X %+.2f  Y %+.2f  Z %+.2f g\n"
                          "GYRO  : X %+5.0f  Y %+5.0f  Z %+5.0f dps",
                          im.ax, im.ay, im.az,
                          im.gx, im.gy, im.gz);

    lv_label_set_text_fmt(s_stats_lbl,
                          "STEPS: %lu  |  MAG: %.2fg  |  PEAK: %.2fg",
                          static_cast<unsigned long>(im.steps), im.magnitude_g, im.peak_g);
}

void onCalibrateZero(lv_event_t *)
{
    float p_off = 0.0f, r_off = 0.0f;
    if (BoardHal::instance().calibrateImuLevel(p_off, r_off)) {
        auto cfg = ConfigStore::instance().get();
        cfg.imu_pitch_offset = p_off;
        cfg.imu_roll_offset = r_off;
        ConfigStore::instance().update(cfg);
        BoardHal::instance().haptic(HapticPattern::Success);
        char msg[64];
        std::snprintf(msg, sizeof(msg), "LEVEL ZEROED (%.1f, %.1f)", p_off, r_off);
        UiManager::instance().showToast(msg, COL_GREEN);
    } else {
        BoardHal::instance().haptic(HapticPattern::Error);
        UiManager::instance().showToast("IMU not ready!", COL_RED);
    }
}

void onResetCal(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BoardHal::instance().setImuCalibrationOffsets(0.0f, 0.0f);
    auto cfg = ConfigStore::instance().get();
    cfg.imu_pitch_offset = 0.0f;
    cfg.imu_roll_offset = 0.0f;
    ConfigStore::instance().update(cfg);
    UiManager::instance().showToast("Calibration reset to 0.0", COL_AMBER);
}

void onResetSteps(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BoardHal::instance().resetSteps();
    BoardHal::instance().resetPeakG();
    UiManager::instance().showToast("Steps & Peak G cleared", COL_CYAN);
}

void onExitImu()
{
    s_reticle = s_dot = s_level_lbl = s_vals_lbl = s_stats_lbl = nullptr;
    s_was_level = false;
}

} // namespace

AppScreen buildImuLabApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 12, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // Bullseye Spirit Level Reticle
    s_reticle = lv_obj_create(root);
    lv_obj_set_size(s_reticle, 186, 186);
    lv_obj_align(s_reticle, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(s_reticle, lv_color_hex(0x070D16), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_reticle, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_reticle, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_reticle, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_reticle, LV_OBJ_FLAG_SCROLLABLE);

    // Crosshair lines
    lv_obj_t *hline = lv_obj_create(s_reticle);
    lv_obj_set_size(hline, 160, 1);
    lv_obj_center(hline);
    lv_obj_set_style_bg_color(hline, lv_color_hex(0x1E2D42), LV_PART_MAIN);
    lv_obj_set_style_border_width(hline, 0, LV_PART_MAIN);

    lv_obj_t *vline = lv_obj_create(s_reticle);
    lv_obj_set_size(vline, 1, 160);
    lv_obj_center(vline);
    lv_obj_set_style_bg_color(vline, lv_color_hex(0x1E2D42), LV_PART_MAIN);
    lv_obj_set_style_border_width(vline, 0, LV_PART_MAIN);

    // Center tolerance ring
    lv_obj_t *ring = lv_obj_create(s_reticle);
    lv_obj_set_size(ring, 38, 38);
    lv_obj_center(ring);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_color(ring, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(ring, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    s_dot = lv_obj_create(s_reticle);
    lv_obj_set_size(s_dot, 22, 22);
    lv_obj_center(s_dot);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_dot, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    s_level_lbl = makeLabel(root, "PITCH 0.0   ROLL 0.0", &lv_font_montserrat_16, COL_TEXT);
    lv_obj_align(s_level_lbl, LV_ALIGN_TOP_MID, 0, 194);

    // Calibrate Zero + Reset Cal Buttons (Right under level!)
    lv_obj_t *b_cal = makeButton(root, "CALIBRATE ZERO", 240, 48, COL_GREEN, 0x0A2418, &lv_font_montserrat_16);
    lv_obj_set_pos(b_cal, 0, 222);
    lv_obj_add_event_cb(b_cal, onCalibrateZero, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_rcal = makeButton(root, "RESET CAL", 136, 48, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_rcal, 250, 222);
    lv_obj_add_event_cb(b_rcal, onResetCal, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *vcard = makeCard(root, SCREEN_W - 24, 68, COL_BORDER);
    lv_obj_set_pos(vcard, 0, 280);
    s_vals_lbl = makeLabel(vcard, "", &lv_font_montserrat_14, COL_TEXT);

    lv_obj_t *scard = makeCard(root, SCREEN_W - 24, 42, COL_CYAN);
    lv_obj_set_pos(scard, 0, 354);
    s_stats_lbl = makeLabel(scard, "", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_center(s_stats_lbl);

    lv_obj_t *b_rst = makeButton(root, "RESET STEPS & PEAK G", SCREEN_W - 24, 40, COL_MUTED, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(b_rst, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(b_rst, onResetSteps, LV_EVENT_CLICKED, nullptr);

    refreshImuUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshImuUi, 70, nullptr);
    return {root, tmr, onExitImu};
}

} // namespace cipher::ui
