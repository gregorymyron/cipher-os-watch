#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "esp_timer.h"

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/totp_engine.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

int s_tk_tab = 0; // 0=TOOLS, 1=CRYPTO, 2=SPEED
lv_obj_t *s_tab_btns[3] = {};
lv_obj_t *s_pans[3] = {};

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

void setTkTab(int t)
{
    s_tk_tab = t;
    for (int i = 0; i < 3; ++i) {
        if (s_pans[i]) {
            if (i == t) lv_obj_remove_flag(s_pans[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_pans[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    setTabActive(s_tab_btns[0], t == 0, COL_CYAN);
    setTabActive(s_tab_btns[1], t == 1, COL_AMBER);
    setTabActive(s_tab_btns[2], t == 2, COL_GREEN);
}

void onTkTabClick(lv_event_t *e)
{
    int t = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    setTkTab(t);
}

void refreshToolkitUi(lv_timer_t *)
{
    if (s_tk_tab == 0 && s_totp_lbl) {
        auto accs = ConfigStore::instance().getTotpAccounts();
        std::string out;
        int rem = 30;
        for (size_t i = 0; i < accs.size() && i < 2; ++i) {
            auto code = TotpEngine::generate(accs[i].secret_b32);
            rem = code.seconds_remaining;
            char line[64];
            std::snprintf(line, sizeof(line), "%-10.10s  %s %s\n",
                          accs[i].label.c_str(),
                          code.code.substr(0, 3).c_str(),
                          code.code.substr(3).c_str());
            out += line;
        }
        if (out.empty()) out = "Add 2FA keys in Web Deck";
        lv_label_set_text(s_totp_lbl, out.c_str());
        if (s_totp_bar) lv_bar_set_value(s_totp_bar, rem, LV_ANIM_OFF);
        if (s_smart_lbl) lv_label_set_text(s_smart_lbl, DataSync::instance().getLastSmartStatus().c_str());
    } else if (s_tk_tab == 1 && s_btc_lbl) {
        auto cr = DataSync::instance().getCrypto();
        if (cr.valid) {
            lv_label_set_text_fmt(s_btc_lbl, "BTC  $%.0f (%+.1f%%)", cr.btc_usd, cr.btc_chg);
            lv_obj_set_style_text_color(s_btc_lbl, lv_color_hex(cr.btc_chg >= 0 ? COL_GREEN : COL_RED), LV_PART_MAIN);
            lv_label_set_text_fmt(s_eth_lbl, "ETH  $%.0f (%+.1f%%)", cr.eth_usd, cr.eth_chg);
            lv_obj_set_style_text_color(s_eth_lbl, lv_color_hex(cr.eth_chg >= 0 ? COL_GREEN : COL_RED), LV_PART_MAIN);
            lv_label_set_text_fmt(s_sol_lbl, "SOL  $%.2f (%+.1f%%)", cr.sol_usd, cr.sol_chg);
            lv_obj_set_style_text_color(s_sol_lbl, lv_color_hex(cr.sol_chg >= 0 ? COL_GREEN : COL_RED), LV_PART_MAIN);
            lv_label_set_text(s_mkt_sub, "Live CoinGecko (auto 5m)");
        } else {
            lv_label_set_text(s_btc_lbl, "BTC   --");
            lv_label_set_text(s_eth_lbl, "ETH   --");
            lv_label_set_text(s_sol_lbl, "SOL   --");
            lv_label_set_text(s_mkt_sub, WifiRecon::instance().getStatus().sta_connected
                                             ? "Tap REFRESH to load prices"
                                             : "Join Wi-Fi for live prices");
        }
    } else if (s_tk_tab == 2) {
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
}

void onWolClick(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::DoubleClick);
    auto cfg = ConfigStore::instance().get();
    if (cfg.wol_mac.empty()) {
        UiManager::instance().showToast("Set PC MAC in Setup Deck", COL_AMBER);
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
    UiManager::instance().showToast("Refreshing prices...", COL_AMBER);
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
    for (auto &b : s_tab_btns) b = nullptr;
    for (auto &p : s_pans) p = nullptr;
    s_totp_lbl = s_totp_bar = s_smart_lbl = nullptr;
    s_btc_lbl = s_eth_lbl = s_sol_lbl = s_mkt_sub = nullptr;
    s_speed_lbl = s_sw_lbl = nullptr;
}

} // namespace

AppScreen buildToolkitApp(lv_obj_t *parent)
{
    auto cfg = ConfigStore::instance().get();

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(root, 6, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // 3 Top Tabs (no lv_tabview -> never fights swipe-back!)
    s_tab_btns[0] = makeButton(root, "TOOLS", 122, 46, COL_CYAN, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[0], 0, 0);
    lv_obj_add_event_cb(s_tab_btns[0], onTkTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    s_tab_btns[1] = makeButton(root, "CRYPTO", 126, 46, COL_AMBER, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[1], 128, 0);
    lv_obj_add_event_cb(s_tab_btns[1], onTkTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    s_tab_btns[2] = makeButton(root, "SPEED", 122, 46, COL_GREEN, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[2], 260, 0);
    lv_obj_add_event_cb(s_tab_btns[2], onTkTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    for (int i = 0; i < 3; ++i) {
        s_pans[i] = lv_obj_create(root);
        lv_obj_set_size(s_pans[i], CONTENT_W, BODY_H - 60);
        lv_obj_set_pos(s_pans[i], 0, 52);
        lv_obj_set_style_bg_opa(s_pans[i], LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_pans[i], 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(s_pans[i], 0, LV_PART_MAIN);
        lv_obj_set_style_pad_bottom(s_pans[i], 28, LV_PART_MAIN);
        lv_obj_set_scroll_dir(s_pans[i], LV_DIR_VER);
    }

    // === TAB 0: 2FA + WAKE PC + SMART HOME + FLASHLIGHT ===
    lv_obj_t *c1 = makeCard(s_pans[0], CONTENT_W, 114, COL_CYAN);
    lv_obj_set_pos(c1, 0, 0);
    makeLabel(c1, "2FA AUTHENTICATOR", fontCaption(), COL_MUTED);
    s_totp_lbl = makeLabel(c1, "", fontTitle(), COL_CYAN);
    lv_obj_set_pos(s_totp_lbl, 0, 24);

    s_totp_bar = lv_bar_create(c1);
    lv_obj_set_size(s_totp_bar, CONTENT_W - 28, 8);
    lv_obj_align(s_totp_bar, LV_ALIGN_BOTTOM_MID, 0, 2);
    lv_bar_set_range(s_totp_bar, 0, 30);
    lv_obj_set_style_bg_color(s_totp_bar, lv_color_hex(0x162233), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_totp_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);

    std::string wol_lbl = "WAKE PC: " + (cfg.wol_name.empty() ? "Home PC" : cfg.wol_name);
    lv_obj_t *b_wol = makeButton(s_pans[0], wol_lbl.c_str(), CONTENT_W, 52, COL_AMBER, 0x241B08, fontBody());
    lv_obj_set_pos(b_wol, 0, 122);
    lv_obj_add_event_cb(b_wol, onWolClick, LV_EVENT_CLICKED, nullptr);

    std::string s1 = cfg.smart1_name.empty() ? "Smart 1" : cfg.smart1_name;
    std::string s2 = cfg.smart2_name.empty() ? "Smart 2" : cfg.smart2_name;
    lv_obj_t *b_s1 = makeButton(s_pans[0], s1.c_str(), 185, 52, COL_GREEN, 0x0A2216, fontCaption());
    lv_obj_set_pos(b_s1, 0, 182);
    lv_obj_add_event_cb(b_s1, onSmartClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_s2 = makeButton(s_pans[0], s2.c_str(), 185, 52, COL_PURPLE, 0x170E28, fontCaption());
    lv_obj_set_pos(b_s2, 197, 182);
    lv_obj_add_event_cb(b_s2, onSmartClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    s_smart_lbl = makeLabel(s_pans[0], "Set 2FA/WoL/Smart in Web Deck", fontCaption(), COL_MUTED);
    lv_obj_set_pos(s_smart_lbl, 2, 240);

    lv_obj_t *b_torch = makeButton(s_pans[0], "FLASHLIGHT (WHITE / RED)", CONTENT_W, 54, COL_RED, 0x260A14, fontBody());
    lv_obj_set_pos(b_torch, 0, 268);
    lv_obj_add_event_cb(b_torch, onTorchBtn, LV_EVENT_CLICKED, nullptr);

    // === TAB 1: LIVE CRYPTO ===
    lv_obj_t *cm = makeCard(s_pans[1], CONTENT_W, 224, COL_AMBER);
    lv_obj_set_pos(cm, 0, 0);
    makeLabel(cm, "LIVE CRYPTO (USD / 24H)", fontCaption(), COL_AMBER);

    s_btc_lbl = makeLabel(cm, "BTC   --", fontTitle(), COL_GREEN);
    lv_obj_set_pos(s_btc_lbl, 2, 34);

    s_eth_lbl = makeLabel(cm, "ETH   --", fontTitle(), COL_CYAN);
    lv_obj_set_pos(s_eth_lbl, 2, 86);

    s_sol_lbl = makeLabel(cm, "SOL   --", fontTitle(), COL_PURPLE);
    lv_obj_set_pos(s_sol_lbl, 2, 138);

    s_mkt_sub = makeLabel(cm, "Live CoinGecko feed", fontCaption(), COL_MUTED);
    lv_obj_align(s_mkt_sub, LV_ALIGN_BOTTOM_LEFT, 2, 0);

    lv_obj_t *b_ref = makeButton(s_pans[1], "REFRESH PRICES", CONTENT_W - 24, 54, COL_AMBER, 0x241B08, fontBtn());
    lv_obj_set_pos(b_ref, 12, 238);
    lv_obj_add_event_cb(b_ref, onRefreshMarkets, LV_EVENT_CLICKED, nullptr);

    // === TAB 2: WI-FI SPEEDTEST & STOPWATCH ===
    lv_obj_t *cs = makeCard(s_pans[2], CONTENT_W, 158, COL_CYAN);
    lv_obj_set_pos(cs, 0, 0);
    makeLabel(cs, "WI-FI SPEEDTEST", fontCaption(), COL_MUTED);

    s_speed_lbl = makeLabel(cs, "Tap RUN to test", fontBody(), COL_CYAN);
    lv_obj_set_pos(s_speed_lbl, 2, 30);

    lv_obj_t *b_spd = makeButton(cs, "RUN SPEEDTEST", CONTENT_W - 28, 52, COL_GREEN, 0x0A2418, fontBtn());
    lv_obj_align(b_spd, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(b_spd, onRunSpeedTest, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *csw = makeCard(s_pans[2], CONTENT_W, 136, COL_BORDER);
    lv_obj_set_pos(csw, 0, 168);
    s_sw_lbl = makeLabel(csw, "00:00.00", fontHeroSm(), COL_GREEN);
    lv_obj_align(s_sw_lbl, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t *b_go = makeButton(csw, "START / STOP", 200, 48, COL_GREEN, COL_CARD_ALT, fontBody());
    lv_obj_align(b_go, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_add_event_cb(b_go, onSwToggle, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_rst = makeButton(csw, "RESET", 142, 48, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_align(b_rst, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_rst, onSwReset, LV_EVENT_CLICKED, nullptr);

    setTkTab(0);
    refreshToolkitUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshToolkitUi, 200, nullptr);
    return {root, tmr, onExitToolkit};
}

} // namespace cipher::ui
