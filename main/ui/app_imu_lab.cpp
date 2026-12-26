#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "hal/board_hal.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_dot = nullptr;
lv_obj_t *s_vals_lbl = nullptr;
lv_obj_t *s_stats_lbl = nullptr;

void refreshImuUi(lv_timer_t *)
{
    if (!s_dot || !s_vals_lbl) return;
    auto im = BoardHal::instance().getImu();

    int dx = std::clamp(static_cast<int>(im.roll * 1.4f), -78, 78);
    int dy = std::clamp(static_cast<int>(im.pitch * 1.4f), -78, 78);
    lv_obj_align(s_dot, LV_ALIGN_CENTER, dx, dy);

    bool level = (std::fabs(im.pitch) < 2.5f && std::fabs(im.roll) < 2.5f);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(level ? COL_GREEN : COL_CYAN), LV_PART_MAIN);

    lv_label_set_text_fmt(s_vals_lbl,
                          "PITCH : %+6.1f deg    ROLL : %+6.1f deg\n"
                          "ACCEL : X %+.2f  Y %+.2f  Z %+.2f g\n"
                          "GYRO  : X %+5.0f  Y %+5.0f  Z %+5.0f dps",
                          im.pitch, im.roll,
                          im.ax, im.ay, im.az,
                          im.gx, im.gy, im.gz);

    lv_label_set_text_fmt(s_stats_lbl,
                          "STEPS: %lu   |   MAG: %.2fg   |   PEAK: %.2fg",
                          static_cast<unsigned long>(im.steps), im.magnitude_g, im.peak_g);
}

void onResetSteps(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BoardHal::instance().resetSteps();
}

void onResetPeak(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BoardHal::instance().resetPeakG();
}

void onExitImu()
{
    s_dot = s_vals_lbl = s_stats_lbl = nullptr;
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

    // Artificial Horizon / Spirit Level Reticle
    lv_obj_t *reticle = lv_obj_create(root);
    lv_obj_set_size(reticle, 200, 200);
    lv_obj_align(reticle, LV_ALIGN_TOP_MID, 0, 2);
    lv_obj_set_style_bg_color(reticle, lv_color_hex(0x070D16), LV_PART_MAIN);
    lv_obj_set_style_border_color(reticle, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(reticle, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(reticle, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(reticle, LV_OBJ_FLAG_SCROLLABLE);

    // Center crosshair ring
    lv_obj_t *ring = lv_obj_create(reticle);
    lv_obj_set_size(ring, 42, 42);
    lv_obj_center(ring);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_color(ring, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(ring, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    s_dot = lv_obj_create(reticle);
    lv_obj_set_size(s_dot, 22, 22);
    lv_obj_center(s_dot);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_dot, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    lv_obj_t *vcard = makeCard(root, SCREEN_W - 24, 108, COL_BORDER);
    lv_obj_align(vcard, LV_ALIGN_TOP_MID, 0, 214);
    s_vals_lbl = makeLabel(vcard, "", &lv_font_montserrat_14, COL_TEXT);

    lv_obj_t *scard = makeCard(root, SCREEN_W - 24, 48, COL_CYAN);
    lv_obj_align(scard, LV_ALIGN_TOP_MID, 0, 330);
    s_stats_lbl = makeLabel(scard, "", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_center(s_stats_lbl);

    lv_obj_t *b1 = makeButton(root, "RESET STEPS", 184, 52, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(b1, LV_ALIGN_BOTTOM_LEFT, 0, -2);
    lv_obj_add_event_cb(b1, onResetSteps, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b2 = makeButton(root, "RESET PEAK G", 184, 52, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(b2, LV_ALIGN_BOTTOM_RIGHT, 0, -2);
    lv_obj_add_event_cb(b2, onResetPeak, LV_EVENT_CLICKED, nullptr);

    refreshImuUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshImuUi, 80, nullptr);
    return {root, tmr, onExitImu};
}

} // namespace cipher::ui
