#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

int s_imu_tab = 0; // 0=STEPS, 1=LEVEL
lv_obj_t *s_tab_btns[2] = {};
lv_obj_t *s_pan_steps = nullptr;
lv_obj_t *s_pan_level = nullptr;

// Steps tab
lv_obj_t *s_steps_big = nullptr;
lv_obj_t *s_steps_bar = nullptr;
lv_obj_t *s_steps_meta = nullptr;
lv_obj_t *s_steps_g = nullptr;

// Level tab
lv_obj_t *s_reticle = nullptr;
lv_obj_t *s_dot = nullptr;
lv_obj_t *s_level_lbl = nullptr;
bool s_was_level = false;

void setImuTab(int t)
{
    s_imu_tab = t;
    if (!s_pan_steps || !s_pan_level) return;
    if (t == 0) {
        lv_obj_remove_flag(s_pan_steps, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_pan_level, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_pan_steps, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_pan_level, LV_OBJ_FLAG_HIDDEN);
    }
    setTabActive(s_tab_btns[0], t == 0, COL_GREEN);
    setTabActive(s_tab_btns[1], t == 1, COL_CYAN);
}

void onImuTabClick(lv_event_t *e)
{
    int t = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    setImuTab(t);
}

void refreshImuUi(lv_timer_t *)
{
    auto im = BoardHal::instance().getImu();

    if (s_imu_tab == 0 && s_steps_big) {
        lv_label_set_text_fmt(s_steps_big, "%lu", static_cast<unsigned long>(im.steps));
        int pct = std::min<int>(100, static_cast<int>((im.steps * 100UL) / 6000UL));
        if (s_steps_bar) lv_bar_set_value(s_steps_bar, pct, LV_ANIM_OFF);
        float miles = static_cast<float>(im.steps) * 0.00047f;
        int kcal = static_cast<int>(im.steps * 0.04f);
        if (s_steps_meta) {
            lv_label_set_text_fmt(s_steps_meta, "Goal: 6,000 (%d%%)\n~%.2f mi   |   ~%d kcal", pct, miles, kcal);
        }
        if (s_steps_g) {
            lv_label_set_text_fmt(s_steps_g, "Motion: %.2fg   Peak: %.2fg", im.magnitude_g, im.peak_g);
        }
    } else if (s_imu_tab == 1 && s_dot) {
        int dx = std::clamp(static_cast<int>(im.roll * 1.6f), -64, 64);
        int dy = std::clamp(static_cast<int>(im.pitch * 1.6f), -64, 64);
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
            if (level) {
                lv_label_set_text_fmt(s_level_lbl, "LEVEL!  %+.1f / %+.1f", im.pitch, im.roll);
            } else {
                lv_label_set_text_fmt(s_level_lbl, "P %+.1f   R %+.1f", im.pitch, im.roll);
            }
            lv_obj_set_style_text_color(s_level_lbl, lv_color_hex(level ? COL_GREEN : COL_TEXT), LV_PART_MAIN);
        }
    }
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
        UiManager::instance().showToast("Level zero saved!", COL_GREEN);
    } else {
        BoardHal::instance().haptic(HapticPattern::Error);
        UiManager::instance().showToast("IMU not ready", COL_RED);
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
    UiManager::instance().showToast("Calibration reset", COL_AMBER);
}

void onResetSteps(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BoardHal::instance().resetSteps();
    BoardHal::instance().resetPeakG();
    UiManager::instance().showToast("Steps reset to 0", COL_CYAN);
}

void onExitImu()
{
    s_tab_btns[0] = s_tab_btns[1] = nullptr;
    s_pan_steps = s_pan_level = nullptr;
    s_steps_big = s_steps_bar = s_steps_meta = s_steps_g = nullptr;
    s_reticle = s_dot = s_level_lbl = nullptr;
    s_was_level = false;
}

} // namespace

AppScreen buildImuLabApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(root, 8, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // 2 Clean Top Tabs: STEPS | LEVEL
    s_tab_btns[0] = makeButton(root, "STEPS", 185, 46, COL_GREEN, COL_CARD, fontBtn());
    lv_obj_set_pos(s_tab_btns[0], 0, 0);
    lv_obj_add_event_cb(s_tab_btns[0], onImuTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    s_tab_btns[1] = makeButton(root, "LEVEL", 185, 46, COL_CYAN, COL_CARD, fontBtn());
    lv_obj_set_pos(s_tab_btns[1], 197, 0);
    lv_obj_add_event_cb(s_tab_btns[1], onImuTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    // === PANEL 0: DAILY STEPS ===
    s_pan_steps = lv_obj_create(root);
    lv_obj_set_size(s_pan_steps, CONTENT_W, BODY_H - 68);
    lv_obj_set_pos(s_pan_steps, 0, 56);
    lv_obj_set_style_bg_opa(s_pan_steps, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_steps, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_steps, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_steps, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *scard = makeCard(s_pan_steps, CONTENT_W, 188, COL_GREEN);
    lv_obj_set_pos(scard, 0, 0);
    lv_obj_t *stitle = makeLabel(scard, "TODAY'S STEPS", fontCaption(), COL_MUTED);
    lv_obj_align(stitle, LV_ALIGN_TOP_MID, 0, 0);

    s_steps_big = makeLabel(scard, "0", fontHero(), COL_GREEN);
    lv_obj_align(s_steps_big, LV_ALIGN_CENTER, 0, -14);

    s_steps_bar = lv_bar_create(scard);
    lv_obj_set_size(s_steps_bar, CONTENT_W - 44, 14);
    lv_obj_align(s_steps_bar, LV_ALIGN_CENTER, 0, 32);
    lv_bar_set_range(s_steps_bar, 0, 100);
    lv_obj_set_style_bg_color(s_steps_bar, lv_color_hex(0x142230), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_steps_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_steps_bar, 7, LV_PART_MAIN);

    s_steps_meta = makeLabel(scard, "Goal: 6,000 (0%)", fontCaption(), COL_TEXT);
    lv_obj_set_style_text_align(s_steps_meta, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_steps_meta, LV_ALIGN_BOTTOM_MID, 0, 2);

    lv_obj_t *gcard = makeCard(s_pan_steps, CONTENT_W, 66, COL_BORDER);
    lv_obj_set_pos(gcard, 0, 198);
    s_steps_g = makeLabel(gcard, "Motion: 1.00g   Peak: 1.00g", fontBody(), COL_CYAN);
    lv_obj_center(s_steps_g);

    lv_obj_t *b_rst = makeButton(s_pan_steps, "RESET STEPS", CONTENT_W - 24, 52, COL_AMBER, COL_CARD_ALT, fontBtn());
    lv_obj_align(b_rst, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_add_event_cb(b_rst, onResetSteps, LV_EVENT_CLICKED, nullptr);

    // === PANEL 1: 2-AXIS BUBBLE LEVEL ===
    s_pan_level = lv_obj_create(root);
    lv_obj_set_size(s_pan_level, CONTENT_W, BODY_H - 68);
    lv_obj_set_pos(s_pan_level, 0, 56);
    lv_obj_set_style_bg_opa(s_pan_level, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_level, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_level, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_level, LV_OBJ_FLAG_SCROLLABLE);

    s_reticle = lv_obj_create(s_pan_level);
    lv_obj_set_size(s_reticle, 186, 186);
    lv_obj_align(s_reticle, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_bg_color(s_reticle, lv_color_hex(0x070D16), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_reticle, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_reticle, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_reticle, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_reticle, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hline = lv_obj_create(s_reticle);
    lv_obj_set_size(hline, 160, 1);
    lv_obj_center(hline);
    lv_obj_set_style_bg_color(hline, lv_color_hex(0x253852), LV_PART_MAIN);
    lv_obj_set_style_border_width(hline, 0, LV_PART_MAIN);

    lv_obj_t *vline = lv_obj_create(s_reticle);
    lv_obj_set_size(vline, 1, 160);
    lv_obj_center(vline);
    lv_obj_set_style_bg_color(vline, lv_color_hex(0x253852), LV_PART_MAIN);
    lv_obj_set_style_border_width(vline, 0, LV_PART_MAIN);

    lv_obj_t *ring = lv_obj_create(s_reticle);
    lv_obj_set_size(ring, 42, 42);
    lv_obj_center(ring);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_color(ring, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(ring, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    s_dot = lv_obj_create(s_reticle);
    lv_obj_set_size(s_dot, 22, 22);
    lv_obj_center(s_dot);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_dot, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    s_level_lbl = makeLabel(s_pan_level, "P +0.0   R +0.0", fontTitle(), COL_TEXT);
    lv_obj_align(s_level_lbl, LV_ALIGN_TOP_MID, 0, 204);

    lv_obj_t *b_cal = makeButton(s_pan_level, "SET ZERO", 216, 54, COL_GREEN, 0x0A2418, fontBtn());
    lv_obj_align(b_cal, LV_ALIGN_BOTTOM_LEFT, 12, -2);
    lv_obj_add_event_cb(b_cal, onCalibrateZero, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_rcal = makeButton(s_pan_level, "RESET", 132, 54, COL_AMBER, COL_CARD_ALT, fontBtn());
    lv_obj_align(b_rcal, LV_ALIGN_BOTTOM_RIGHT, -12, -2);
    lv_obj_add_event_cb(b_rcal, onResetCal, LV_EVENT_CLICKED, nullptr);

    setImuTab(s_imu_tab);
    refreshImuUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshImuUi, 80, nullptr);
    return {root, tmr, onExitImu};
}

} // namespace cipher::ui
