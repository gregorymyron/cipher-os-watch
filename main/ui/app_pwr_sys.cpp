#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "hal/board_hal.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_pmu_lbl = nullptr;
lv_obj_t *s_sys_lbl = nullptr;
lv_obj_t *s_i2c_lbl = nullptr;
lv_obj_t *s_reb_lbl = nullptr;
lv_obj_t *s_off_lbl = nullptr;
int64_t s_reb_arm_until_us = 0;
int64_t s_off_arm_until_us = 0;

void refreshPwrUi(lv_timer_t *)
{
    if (!s_pmu_lbl) return;
    int64_t now = esp_timer_get_time();
    auto p = BoardHal::instance().getPower();
    auto ws = WifiRecon::instance().getStatus();

    lv_label_set_text_fmt(
        s_pmu_lbl,
        "BATTERY: %d%% (%u mV)\n"
        "STATE: %s  |  %.1f C\n"
        "USB: %u mV  |  SYS: %u mV",
        p.battery_percent, p.battery_mv, p.charge_state, p.die_temp_c, p.vbus_mv, p.sys_mv);

    lv_label_set_text_fmt(
        s_sys_lbl,
        "RAM: %u KB  |  PSRAM: %u KB\n"
        "UPTIME: %lld s\n"
        "DECK: %s",
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
        static_cast<long long>(now / 1000000LL),
        ws.sta_connected ? ws.sta_ip.c_str() : "192.168.4.1");

    if (s_i2c_lbl) {
        if (BoardHal::instance().isI2cScanning()) {
            lv_label_set_text(s_i2c_lbl, "Scanning I2C chips...");
        } else {
            auto devs = BoardHal::instance().getLastI2cScan();
            if (devs.empty()) {
                lv_label_set_text(s_i2c_lbl, "Tap [SCAN I2C] to probe chips.");
            } else {
                std::string out = "I2C CHIPS (" + std::to_string(devs.size()) + " found):\n";
                for (const auto &d : devs) {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), " 0x%02X  %s\n", d.addr, d.name);
                    out += buf;
                }
                lv_label_set_text(s_i2c_lbl, out.c_str());
            }
        }
    }

    if (s_reb_lbl && s_reb_arm_until_us > 0 && now > s_reb_arm_until_us) {
        s_reb_arm_until_us = 0;
        lv_label_set_text(s_reb_lbl, "REBOOT");
    }
    if (s_off_lbl && s_off_arm_until_us > 0 && now > s_off_arm_until_us) {
        s_off_arm_until_us = 0;
        lv_label_set_text(s_off_lbl, "POWER OFF");
    }
}

void onI2cScan(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BoardHal::instance().requestAsyncI2cScan();
    if (s_i2c_lbl) lv_label_set_text(s_i2c_lbl, "Scanning I2C chips...");
}

void onHapticSos(lv_event_t *)
{
    BoardHal::instance().hapticMorse("SOS");
    UiManager::instance().showToast("Pulsing Morse: SOS", COL_AMBER);
}

void onRebootBtn(lv_event_t *)
{
    int64_t now = esp_timer_get_time();
    if (s_reb_arm_until_us > now) {
        BoardHal::instance().haptic(HapticPattern::DoubleClick);
        esp_restart();
    } else {
        s_reb_arm_until_us = now + 3500000LL;
        BoardHal::instance().haptic(HapticPattern::Click);
        if (s_reb_lbl) lv_label_set_text(s_reb_lbl, "CONFIRM?");
        UiManager::instance().showToast("Tap REBOOT again to confirm", COL_AMBER);
    }
}

void onPowerOffBtn(lv_event_t *)
{
    int64_t now = esp_timer_get_time();
    if (s_off_arm_until_us > now) {
        BoardHal::instance().powerOffDevice();
    } else {
        s_off_arm_until_us = now + 3500000LL;
        BoardHal::instance().haptic(HapticPattern::Click);
        if (s_off_lbl) lv_label_set_text(s_off_lbl, "CONFIRM?");
        UiManager::instance().showToast("Tap POWER OFF again to confirm", COL_RED);
    }
}

void onExitPwr()
{
    s_pmu_lbl = s_sys_lbl = s_i2c_lbl = s_reb_lbl = s_off_lbl = nullptr;
    s_reb_arm_until_us = s_off_arm_until_us = 0;
}

} // namespace

AppScreen buildPwrSysApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_top(root, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(root, 34, LV_PART_MAIN);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);

    lv_obj_t *c1 = makeCard(root, CONTENT_W, 102, COL_AMBER);
    lv_obj_set_pos(c1, 0, 0);
    s_pmu_lbl = makeLabel(c1, "", fontCaption(), COL_TEXT);
    lv_obj_set_style_text_line_space(s_pmu_lbl, 4, LV_PART_MAIN);

    lv_obj_t *c2 = makeCard(root, CONTENT_W, 102, COL_CYAN);
    lv_obj_set_pos(c2, 0, 112);
    s_sys_lbl = makeLabel(c2, "", fontCaption(), COL_GREEN);
    lv_obj_set_style_text_line_space(s_sys_lbl, 4, LV_PART_MAIN);

    lv_obj_t *c3 = lv_obj_create(root);
    lv_obj_set_size(c3, CONTENT_W, 152);
    lv_obj_set_pos(c3, 0, 224);
    lv_obj_set_style_bg_color(c3, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(c3, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(c3, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(c3, 10, LV_PART_MAIN);
    lv_obj_set_scroll_dir(c3, LV_DIR_VER);
    s_i2c_lbl = makeLabel(c3, "Scanning I2C chips...", fontCaption(), COL_TEXT);

    lv_obj_t *b_i2c = makeButton(root, "SCAN I2C", 185, 52, COL_CYAN, COL_CARD_ALT, fontBody());
    lv_obj_set_pos(b_i2c, 0, 386);
    lv_obj_add_event_cb(b_i2c, onI2cScan, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_hap = makeButton(root, "BUZZ SOS", 185, 52, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_set_pos(b_hap, 197, 386);
    lv_obj_add_event_cb(b_hap, onHapticSos, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_reb = lv_button_create(root);
    lv_obj_set_size(b_reb, 185, 52);
    lv_obj_set_pos(b_reb, 0, 448);
    lv_obj_set_style_bg_color(b_reb, lv_color_hex(0x160D26), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_reb, lv_color_hex(COL_PURPLE), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_reb, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(b_reb, 12, LV_PART_MAIN);
    lv_obj_add_event_cb(b_reb, onRebootBtn, LV_EVENT_CLICKED, nullptr);
    s_reb_lbl = makeLabel(b_reb, "REBOOT", fontBody(), COL_PURPLE);
    lv_obj_center(s_reb_lbl);

    lv_obj_t *b_off = lv_button_create(root);
    lv_obj_set_size(b_off, 185, 52);
    lv_obj_set_pos(b_off, 197, 448);
    lv_obj_set_style_bg_color(b_off, lv_color_hex(0x260912), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_off, lv_color_hex(COL_RED), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_off, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(b_off, 12, LV_PART_MAIN);
    lv_obj_add_event_cb(b_off, onPowerOffBtn, LV_EVENT_CLICKED, nullptr);
    s_off_lbl = makeLabel(b_off, "POWER OFF", fontBody(), COL_RED);
    lv_obj_center(s_off_lbl);

    // Kick off non-blocking async I2C scan on open
    BoardHal::instance().requestAsyncI2cScan();
    refreshPwrUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshPwrUi, 500, nullptr);
    return {root, tmr, onExitPwr};
}

} // namespace cipher::ui
