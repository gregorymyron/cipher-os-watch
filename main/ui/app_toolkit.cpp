#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/totp_engine.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_totp_lbl = nullptr;
lv_obj_t *s_totp_bar = nullptr;
lv_obj_t *s_smart_lbl = nullptr;
lv_obj_t *s_btc_lbl = nullptr;
lv_obj_t *s_eth_lbl = nullptr;
lv_obj_t *s_sol_lbl = nullptr;
lv_obj_t *s_mkt_sub = nullptr;
lv_obj_t *s_speed_lbl = nullptr;
lv_obj_t *s_sw_lbl = nullptr;

bool s_sw_running = false;
int64_t s_sw_start_us = 0;
int64_t s_sw_accum_us = 0;

void refreshToolkitUi(lv_timer_t *)
{
    auto cfg = ConfigStore::instance().get();

    // 1. Live RFC 6238 TOTP codes
    if (s_totp_lbl) {
        std::string out;
        int rem = 30;
        for (size_t i = 0; i < cfg.totp_accounts.size() && i < 3; ++i) {
            auto code = TotpEngine::generate(cfg.totp_accounts[i].secret_b32);
            rem = code.seconds_remaining;
            char line[72];
            std::snprintf(line, sizeof(line), "%-12.12s %s %s\n",
                          cfg.totp_accounts[i].label.c_str(),
                          code.code.substr(0, 3).c_str(),
                          code.code.substr(3).c_str());
            out += line;
        }
        if (out.empty()) out = "Add 2FA accounts in Web Deck";
        lv_label_set_text(s_totp_lbl, out.c_str());
        if (s_totp_bar) lv_bar_set_value(s_totp_bar, rem, LV_ANIM_OFF);
    }

    if (s_smart_lbl) {
        lv_label_set_text(s_smart_lbl, DataSync::instance().getLastSmartStatus().c_str());
    }

    // 2. Live Crypto Markets
    if (s_btc_lbl) {
        auto cr = DataSync::instance().getCrypto();
        if (cr.valid) {
            lv_label_set_text_fmt(s_btc_lbl, "BTC   $%.0f   (%+.1f%%)", cr.btc_usd, cr.btc_chg);
            lv_obj_set_style_text_color(s_btc_lbl, lv_color_hex(cr.btc_chg >= 0 ? COL_GREEN : COL_RED), LV_PART_MAIN);
            lv_label_set_text_fmt(s_eth_lbl, "ETH   $%.0f   (%+.1f%%)", cr.eth_usd, cr.eth_chg);
            lv_obj_set_style_text_color(s_eth_lbl, lv_color_hex(cr.eth_chg >= 0 ? COL_GREEN : COL_RED), LV_PART_MAIN);
            lv_label_set_text_fmt(s_sol_lbl, "SOL   $%.2f   (%+.1f%%)", cr.sol_usd, cr.sol_chg);
            lv_obj_set_style_text_color(s_sol_lbl, lv_color_hex(cr.sol_chg >= 0 ? COL_GREEN : COL_RED), LV_PART_MAIN);
            lv_label_set_text(s_mkt_sub, "LIVE ZERO-KEY COINGECKO FEED (AUTO 5m)");
        } else {
            lv_label_set_text(s_btc_lbl, "BTC   --");
            lv_label_set_text(s_eth_lbl, "ETH   --");
            lv_label_set_text(s_sol_lbl, "SOL   --");
            lv_label_set_text(s_mkt_sub, WifiRecon::instance().getStatus().sta_connected
                                             ? "Tap REFRESH to pull live prices"
                                             : "Join Wi-Fi to load live markets");
        }
    }

    // 3. Speedtest + Stopwatch
    if (s_speed_lbl) {
        auto sp = DataSync::instance().getSpeedTest();
        lv_label_set_text(s_speed_lbl, sp.status);
        lv_obj_set_style_text_color(s_speed_lbl, lv_color_hex(sp.running ? COL_AMBER : (sp.valid ? COL_GREEN : COL_CYAN)), LV_PART_MAIN);
    }
    if (s_sw_lbl) {
        int64_t elapsed_us = s_sw_accum_us;
        if (s_sw_running) elapsed_us += (esp_timer_get_time() - s_sw_start_us);
        uint32_t ms = static_cast<uint32_t>(elapsed_us / 1000LL);
        lv_label_set_text_fmt(s_sw_lbl, "%02lu:%02lu.%02lu",
                              static_cast<unsigned long>(ms / 60000),
                              static_cast<unsigned long>((ms / 1000) % 60),
                              static_cast<unsigned long>((ms % 1000) / 10));
    }
}

void onWolClick(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::DoubleClick);
    auto cfg = ConfigStore::instance().get();
    if (cfg.wol_mac.empty()) {
        UiManager::instance().showToast("Set PC MAC in Web/BLE Deck first", COL_AMBER);
        return;
    }
    std::string msg;
    bool ok = DataSync::instance().sendWakeOnLan(cfg.wol_mac, msg);
    UiManager::instance().showToast(msg, ok ? COL_GREEN : COL_RED);
}

void onSmartClick(lv_event_t *e)
{
    int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    DataSync::instance().triggerSmartActionAsync(idx);
    UiManager::instance().showToast("Trigger sent...", COL_CYAN);
}

void onRefreshMarkets(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    DataSync::instance().requestCryptoRefresh();
    UiManager::instance().showToast("Refreshing BTC/ETH/SOL...", COL_AMBER);
}

void onRunSpeedTest(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    DataSync::instance().startSpeedTestAsync();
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

void onExitToolkit()
{
    s_totp_lbl = s_totp_bar = s_smart_lbl = nullptr;
    s_btc_lbl = s_eth_lbl = s_sol_lbl = s_mkt_sub = nullptr;
    s_speed_lbl = s_sw_lbl = nullptr;
}

} // namespace

AppScreen buildToolkitApp(lv_obj_t *parent)
{
    auto cfg = ConfigStore::instance().get();

    lv_obj_t *tv = lv_tabview_create(parent);
    lv_obj_set_size(tv, SCREEN_W, BODY_H);
    lv_tabview_set_tab_bar_size(tv, 40);
    lv_obj_set_style_bg_color(tv, lv_color_hex(COL_BG), LV_PART_MAIN);

    lv_obj_t *tbar = lv_tabview_get_tab_bar(tv);
    lv_obj_set_style_bg_color(tbar, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_text_color(tbar, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(tbar, &lv_font_montserrat_14, LV_PART_MAIN);

    lv_obj_t *t_ops = lv_tabview_add_tab(tv, "OPS / WoL");
    lv_obj_t *t_mkt = lv_tabview_add_tab(tv, "MARKETS");
    lv_obj_t *t_net = lv_tabview_add_tab(tv, "SPEEDTEST");
    for (lv_obj_t *tab : {t_ops, t_mkt, t_net}) {
        lv_obj_set_style_bg_color(tab, lv_color_hex(COL_BG), LV_PART_MAIN);
        lv_obj_set_style_pad_all(tab, 10, LV_PART_MAIN);
        lv_obj_set_scroll_dir(tab, LV_DIR_VER);
    }

    // === TAB 1: OPS (2FA + Wake-on-LAN + Smart Home + Torch) ===
    lv_obj_t *c1 = makeCard(t_ops, SCREEN_W - 20, 104, COL_CYAN);
    lv_obj_set_pos(c1, 0, 0);
    makeLabel(c1, "2FA TOTP VAULT (RTC-BACKED)", &lv_font_montserrat_12, COL_MUTED);
    s_totp_lbl = makeLabel(c1, "", &lv_font_montserrat_20, COL_CYAN);
    lv_obj_set_pos(s_totp_lbl, 0, 20);

    s_totp_bar = lv_bar_create(c1);
    lv_obj_set_size(s_totp_bar, SCREEN_W - 44, 7);
    lv_obj_align(s_totp_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_bar_set_range(s_totp_bar, 0, 30);
    lv_obj_set_style_bg_color(s_totp_bar, lv_color_hex(0x162233), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_totp_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);

    // Wake-on-LAN PC Blaster
    std::string wol_lbl = "WAKE PC: " + (cfg.wol_name.empty() ? "Home PC" : cfg.wol_name);
    lv_obj_t *b_wol = makeButton(t_ops, wol_lbl.c_str(), SCREEN_W - 20, 50, COL_AMBER, 0x241B08, &lv_font_montserrat_16);
    lv_obj_set_pos(b_wol, 0, 112);
    lv_obj_add_event_cb(b_wol, onWolClick, LV_EVENT_CLICKED, nullptr);

    // 2 Smart Home / Webhook Quick Triggers
    std::string s1 = cfg.smart1_name.empty() ? "Smart 1" : cfg.smart1_name;
    std::string s2 = cfg.smart2_name.empty() ? "Smart 2" : cfg.smart2_name;
    lv_obj_t *b_s1 = makeButton(t_ops, s1.c_str(), 188, 48, COL_GREEN, 0x0A2216, &lv_font_montserrat_14);
    lv_obj_set_pos(b_s1, 0, 170);
    lv_obj_add_event_cb(b_s1, onSmartClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_s2 = makeButton(t_ops, s2.c_str(), 188, 48, COL_PURPLE, 0x170E28, &lv_font_montserrat_14);
    lv_obj_set_pos(b_s2, 200, 170);
    lv_obj_add_event_cb(b_s2, onSmartClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    s_smart_lbl = makeLabel(t_ops, "Smart Home / WoL configured in Web & BLE Deck", &lv_font_montserrat_12, COL_MUTED);
    lv_obj_set_pos(s_smart_lbl, 2, 224);

    // Tactical Flashlight
    lv_obj_t *b_torch = makeButton(t_ops, "TACTICAL AMOLED FLASHLIGHT (W / R)",
                                   SCREEN_W - 20, 52, COL_RED, 0x260A14, &lv_font_montserrat_14);
    lv_obj_set_pos(b_torch, 0, 248);
    lv_obj_add_event_cb(b_torch, onTorchBtn, LV_EVENT_CLICKED, nullptr);

    // === TAB 2: LIVE CRYPTO MARKETS ===
    lv_obj_t *cm = makeCard(t_mkt, SCREEN_W - 20, 214, COL_AMBER);
    lv_obj_set_pos(cm, 0, 0);
    makeLabel(cm, "LIVE CRYPTO TICKER (USD / 24H)", &lv_font_montserrat_12, COL_AMBER);

    s_btc_lbl = makeLabel(cm, "BTC   --", &lv_font_montserrat_24, COL_GREEN);
    lv_obj_set_pos(s_btc_lbl, 4, 30);

    s_eth_lbl = makeLabel(cm, "ETH   --", &lv_font_montserrat_24, COL_CYAN);
    lv_obj_set_pos(s_eth_lbl, 4, 82);

    s_sol_lbl = makeLabel(cm, "SOL   --", &lv_font_montserrat_24, COL_PURPLE);
    lv_obj_set_pos(s_sol_lbl, 4, 134);

    s_mkt_sub = makeLabel(cm, "LIVE ZERO-KEY FEED", &lv_font_montserrat_12, COL_MUTED);
    lv_obj_align(s_mkt_sub, LV_ALIGN_BOTTOM_LEFT, 4, 0);

    lv_obj_t *b_ref = makeButton(t_mkt, "REFRESH LIVE PRICES", SCREEN_W - 20, 54, COL_AMBER, 0x241B08, &lv_font_montserrat_16);
    lv_obj_set_pos(b_ref, 0, 226);
    lv_obj_add_event_cb(b_ref, onRefreshMarkets, LV_EVENT_CLICKED, nullptr);

    // === TAB 3: WI-FI SPEEDTEST & STOPWATCH ===
    lv_obj_t *cs = makeCard(t_net, SCREEN_W - 20, 152, COL_CYAN);
    lv_obj_set_pos(cs, 0, 0);
    makeLabel(cs, "WI-FI LATENCY & SPEEDTEST", &lv_font_montserrat_12, COL_MUTED);

    s_speed_lbl = makeLabel(cs, "TAP RUN TO TEST", &lv_font_montserrat_18, COL_CYAN);
    lv_obj_set_pos(s_speed_lbl, 2, 28);

    lv_obj_t *b_spd = makeButton(cs, "RUN PING + SPEEDTEST", SCREEN_W - 44, 52, COL_GREEN, 0x0A2418, &lv_font_montserrat_16);
    lv_obj_align(b_spd, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(b_spd, onRunSpeedTest, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *csw = makeCard(t_net, SCREEN_W - 20, 104, COL_BORDER);
    lv_obj_set_pos(csw, 0, 164);
    s_sw_lbl = makeLabel(csw, "00:00.00", &lv_font_montserrat_28, COL_GREEN);
    lv_obj_align(s_sw_lbl, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t *b_go = makeButton(csw, "GO/STOP", 104, 46, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(b_go, LV_ALIGN_RIGHT_MID, -82, 0);
    lv_obj_add_event_cb(b_go, onSwToggle, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_rst = makeButton(csw, "RST", 72, 46, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(b_rst, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(b_rst, onSwReset, LV_EVENT_CLICKED, nullptr);

    refreshToolkitUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshToolkitUi, 200, nullptr);
    return {tv, tmr, onExitToolkit};
}

} // namespace cipher::ui
