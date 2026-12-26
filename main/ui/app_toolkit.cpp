#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/totp_engine.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_totp_lbl = nullptr;
lv_obj_t *s_totp_bar = nullptr;
lv_obj_t *s_sw_lbl = nullptr;
lv_obj_t *s_probe_lbl = nullptr;

bool s_sw_running = false;
int64_t s_sw_start_us = 0;
int64_t s_sw_accum_us = 0;

void refreshToolkitUi(lv_timer_t *)
{
    if (!s_totp_lbl) return;

    // Live RFC 6238 TOTP codes
    auto cfg = ConfigStore::instance().get();
    std::string out;
    int rem = 30;
    for (size_t i = 0; i < cfg.totp_accounts.size() && i < 4; ++i) {
        auto code = TotpEngine::generate(cfg.totp_accounts[i].secret_b32);
        rem = code.seconds_remaining;
        char line[80];
        std::snprintf(line, sizeof(line), "%-12s  %s %s\n",
                      cfg.totp_accounts[i].label.c_str(),
                      code.code.substr(0, 3).c_str(),
                      code.code.substr(3).c_str());
        out += line;
    }
    if (out.empty()) out = "Add TOTP accounts in Web Deck";
    lv_label_set_text(s_totp_lbl, out.c_str());
    lv_bar_set_value(s_totp_bar, rem, LV_ANIM_OFF);

    // Stopwatch
    int64_t elapsed_us = s_sw_accum_us;
    if (s_sw_running) elapsed_us += (esp_timer_get_time() - s_sw_start_us);
    uint32_t ms = static_cast<uint32_t>(elapsed_us / 1000LL);
    lv_label_set_text_fmt(s_sw_lbl, "%02lu:%02lu.%02lu",
                          static_cast<unsigned long>(ms / 60000),
                          static_cast<unsigned long>((ms / 1000) % 60),
                          static_cast<unsigned long>((ms % 1000) / 10));
}

void onSwToggle(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    if (s_sw_running) {
        s_sw_accum_us += (esp_timer_get_time() - s_sw_start_us);
        s_sw_running = false;
    } else {
        s_sw_start_us = esp_timer_get_time();
        s_sw_running = true;
    }
}

void onSwReset(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    s_sw_running = false;
    s_sw_accum_us = 0;
}

void onTorchBtn(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    UiManager::instance().toggleFlashlightOverlay();
}

void probeTask(void *arg)
{
    int idx = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    const char *host = (idx == 0) ? "1.1.1.1" : "8.8.8.8";
    uint16_t port = (idx == 0) ? 443 : 53;
    int rtt = WifiRecon::instance().probeTcpPort(host, port, 1500);
    static char msg[64];
    if (rtt >= 0) {
        std::snprintf(msg, sizeof(msg), "TCP %s:%u -> OPEN (%d ms)", host, port, rtt);
    } else {
        std::snprintf(msg, sizeof(msg), "TCP %s:%u -> CLOSED/UNREACH", host, port);
    }
    lv_async_call([](void *) {
        if (s_probe_lbl) lv_label_set_text(s_probe_lbl, msg);
    }, nullptr);
    vTaskDelete(nullptr);
}

void onProbeBtn(lv_event_t *e)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    if (s_probe_lbl) lv_label_set_text(s_probe_lbl, "Probing TCP port...");
    xTaskCreate(probeTask, "tcp_probe", 4096, lv_event_get_user_data(e), 3, nullptr);
}

void onExitToolkit()
{
    s_totp_lbl = s_totp_bar = s_sw_lbl = s_probe_lbl = nullptr;
}

} // namespace

AppScreen buildToolkitApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 10, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // TOTP 2FA Vault Card
    lv_obj_t *c1 = makeCard(root, SCREEN_W - 20, 146, COL_CYAN);
    lv_obj_set_pos(c1, 0, 0);
    makeLabel(c1, "TOTP 2FA VAULT (RTC-BACKED)", &lv_font_montserrat_12, COL_MUTED);
    s_totp_lbl = makeLabel(c1, "", &lv_font_montserrat_20, COL_CYAN);
    lv_obj_set_pos(s_totp_lbl, 0, 22);

    s_totp_bar = lv_bar_create(c1);
    lv_obj_set_size(s_totp_bar, SCREEN_W - 44, 8);
    lv_obj_align(s_totp_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_bar_set_range(s_totp_bar, 0, 30);
    lv_obj_set_style_bg_color(s_totp_bar, lv_color_hex(0x162233), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_totp_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);

    // Stopwatch Card
    lv_obj_t *c2 = makeCard(root, SCREEN_W - 20, 104, COL_BORDER);
    lv_obj_set_pos(c2, 0, 156);
    s_sw_lbl = makeLabel(c2, "00:00.00", &lv_font_montserrat_28, COL_GREEN);
    lv_obj_align(s_sw_lbl, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t *b_go = makeButton(c2, "START/STOP", 114, 46, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_align(b_go, LV_ALIGN_RIGHT_MID, -82, 0);
    lv_obj_add_event_cb(b_go, onSwToggle, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_rst = makeButton(c2, "RST", 72, 46, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(b_rst, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(b_rst, onSwReset, LV_EVENT_CLICKED, nullptr);

    // Net Probe & Tactical Flashlight
    lv_obj_t *c3 = makeCard(root, SCREEN_W - 20, 104, COL_BORDER);
    lv_obj_set_pos(c3, 0, 270);
    s_probe_lbl = makeLabel(c3, "NET PROBE: Tap target below", &lv_font_montserrat_14, COL_AMBER);
    lv_obj_set_pos(s_probe_lbl, 0, 2);

    lv_obj_t *p1 = makeButton(c3, "1.1.1.1:443", 174, 44, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(p1, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_add_event_cb(p1, onProbeBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *p2 = makeButton(c3, "8.8.8.8:53", 174, 44, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(p2, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(p2, onProbeBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_torch = makeButton(root, "TACTICAL AMOLED FLASHLIGHT (WHITE / RED)",
                                   SCREEN_W - 20, 56, COL_RED, 0x260A14, &lv_font_montserrat_14);
    lv_obj_set_pos(b_torch, 0, 384);
    lv_obj_add_event_cb(b_torch, onTorchBtn, LV_EVENT_CLICKED, nullptr);

    refreshToolkitUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshToolkitUi, 200, nullptr);
    return {root, tmr, onExitToolkit};
}

} // namespace cipher::ui
