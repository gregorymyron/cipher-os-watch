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

void refreshPwrUi(lv_timer_t *)
{
    if (!s_pmu_lbl) return;
    auto p = BoardHal::instance().getPower();
    auto ws = WifiRecon::instance().getStatus();

    lv_label_set_text_fmt(
        s_pmu_lbl,
        "AXP2101 PMIC  [%s]\n"
        "BATT: %d%% (%u mV)   VBUS: %u mV\n"
        "SYS : %u mV   TEMP: %.1f C",
        p.charge_state, p.battery_percent, p.battery_mv, p.vbus_mv, p.sys_mv, p.die_temp_c);

    lv_label_set_text_fmt(
        s_sys_lbl,
        "SRAM FREE: %u KB  |  PSRAM: %u KB\n"
        "UPTIME: %lld s  |  STA: %s\n"
        "WEB DECK: http://%s",
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
        static_cast<long long>(esp_timer_get_time() / 1000000LL),
        ws.sta_connected ? ws.sta_ip.c_str() : "OFF",
        ws.sta_connected ? ws.sta_ip.c_str() : "192.168.4.1");
}

void onI2cScan(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    auto devs = BoardHal::instance().scanI2cBus();
    std::string out = "I2C BUS (GPIO14/15) — " + std::to_string(devs.size()) + " FOUND:\n";
    for (const auto &d : devs) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), " 0x%02X  %s\n", d.addr, d.name);
        out += buf;
    }
    if (s_i2c_lbl) lv_label_set_text(s_i2c_lbl, out.c_str());
}

void onHapticSos(lv_event_t *)
{
    BoardHal::instance().hapticMorse("SOS");
    UiManager::instance().showToast("HAPTIC MORSE: SOS", COL_AMBER);
}

void onRebootBtn(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::DoubleClick);
    esp_restart();
}

void onPowerOffBtn(lv_event_t *)
{
    BoardHal::instance().powerOffDevice();
}

void onExitPwr()
{
    s_pmu_lbl = s_sys_lbl = s_i2c_lbl = nullptr;
}

} // namespace

AppScreen buildPwrSysApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 10, LV_PART_MAIN);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);

    lv_obj_t *c1 = makeCard(root, SCREEN_W - 20, 92, COL_AMBER);
    lv_obj_set_pos(c1, 0, 0);
    s_pmu_lbl = makeLabel(c1, "", &lv_font_montserrat_14, COL_TEXT);

    lv_obj_t *c2 = makeCard(root, SCREEN_W - 20, 88, COL_CYAN);
    lv_obj_set_pos(c2, 0, 100);
    s_sys_lbl = makeLabel(c2, "", &lv_font_montserrat_14, COL_GREEN);

    // I2C Scanner Card
    lv_obj_t *c3 = lv_obj_create(root);
    lv_obj_set_size(c3, SCREEN_W - 20, 134);
    lv_obj_set_pos(c3, 0, 196);
    lv_obj_set_style_bg_color(c3, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(c3, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(c3, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(c3, 8, LV_PART_MAIN);
    lv_obj_set_scroll_dir(c3, LV_DIR_VER);
    s_i2c_lbl = makeLabel(c3, "Tap [SCAN I2C] to probe onboard & ext I2C chips.", &lv_font_montserrat_14, COL_TEXT);

    lv_obj_t *b_i2c = makeButton(root, "SCAN I2C", 188, 48, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_i2c, 0, 340);
    lv_obj_add_event_cb(b_i2c, onI2cScan, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_hap = makeButton(root, "HAPTIC SOS", 188, 48, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_hap, 202, 340);
    lv_obj_add_event_cb(b_hap, onHapticSos, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_reb = makeButton(root, "REBOOT", 188, 46, COL_PURPLE, 0x160D26, &lv_font_montserrat_14);
    lv_obj_set_pos(b_reb, 0, 396);
    lv_obj_add_event_cb(b_reb, onRebootBtn, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_off = makeButton(root, "POWER OFF", 188, 46, COL_RED, 0x260912, &lv_font_montserrat_14);
    lv_obj_set_pos(b_off, 202, 396);
    lv_obj_add_event_cb(b_off, onPowerOffBtn, LV_EVENT_CLICKED, nullptr);

    refreshPwrUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshPwrUi, 1000, nullptr);
    return {root, tmr, onExitPwr};
}

} // namespace cipher::ui
