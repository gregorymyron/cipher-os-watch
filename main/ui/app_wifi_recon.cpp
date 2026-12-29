#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

int s_mode = 0; // 0=JOIN, 1=CHANNELS, 2=GUARD
lv_obj_t *s_root = nullptr;
lv_obj_t *s_tab_btns[3] = {};
lv_obj_t *s_pan_scan = nullptr;
lv_obj_t *s_pan_ch = nullptr;
lv_obj_t *s_pan_sniff = nullptr;

lv_obj_t *s_scan_box = nullptr;
lv_obj_t *s_scan_status = nullptr;
lv_obj_t *s_ch_bars[13] = {};
lv_obj_t *s_ch_best_lbl = nullptr;

lv_obj_t *s_ids_banner = nullptr;
lv_obj_t *s_stat_pps = nullptr;
lv_obj_t *s_stat_kick = nullptr;
lv_obj_t *s_stat_ch = nullptr;
lv_obj_t *s_stat_pcap = nullptr;
lv_obj_t *s_probes_lbl = nullptr;
lv_obj_t *s_sniff_btn = nullptr;
lv_obj_t *s_sniff_btn_lbl = nullptr;

std::vector<WifiApInfo> s_cached_aps;
size_t s_last_ap_hash = 0;

// Deferred-delete Join / Password Modal
lv_obj_t *s_join_modal = nullptr;
lv_obj_t *s_join_ta = nullptr;
WifiApInfo s_join_ap = {};

const char *rssiStrength(int8_t rssi)
{
    if (rssi >= -55) return "Strong";
    if (rssi >= -70) return "Good";
    if (rssi >= -82) return "Fair";
    return "Weak";
}

void closeJoinModalAsync()
{
    if (s_join_modal) {
        lv_obj_t *m = s_join_modal;
        s_join_modal = nullptr;
        s_join_ta = nullptr;
        lv_obj_add_flag(m, LV_OBJ_FLAG_HIDDEN);
        lv_obj_delete_async(m);
    }
}

void doJoinNow()
{
    std::string pass = s_join_ta ? lv_textarea_get_text(s_join_ta) : "";
    std::string ssid = s_join_ap.ssid;
    closeJoinModalAsync();
    if (ssid.empty()) return;

    BoardHal::instance().haptic(HapticPattern::Success);
    WifiRecon::instance().connectSta(ssid, pass);
    UiManager::instance().showToast("Joining " + ssid + "...", COL_GREEN);
}

void onJoinBtn(lv_event_t *) { doJoinNow(); }

void onCancelJoin(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    closeJoinModalAsync();
}

void setTab(int m);

void onMonitorApCh(lv_event_t *)
{
    uint8_t ch = s_join_ap.channel ? s_join_ap.channel : 6;
    closeJoinModalAsync();
    BoardHal::instance().haptic(HapticPattern::Click);
    WifiRecon::instance().startSniffer(false, false, ch);
    setTab(2);
    UiManager::instance().showToast("Monitoring CH " + std::to_string(ch), COL_AMBER);
}

void onKbEvent(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) doJoinNow();
    else if (code == LV_EVENT_CANCEL) closeJoinModalAsync();
}

void openJoinModal(const WifiApInfo &ap)
{
    if (!s_root) return;
    closeJoinModalAsync();
    s_join_ap = ap;

    s_join_modal = lv_obj_create(s_root);
    lv_obj_set_size(s_join_modal, SCREEN_W, BODY_H);
    lv_obj_set_pos(s_join_modal, -SAFE_SIDE, -6);
    lv_obj_set_style_bg_color(s_join_modal, lv_color_hex(0x04070D), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_join_modal, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_join_modal, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_join_modal, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_join_modal, 6, LV_PART_MAIN);
    lv_obj_clear_flag(s_join_modal, LV_OBJ_FLAG_SCROLLABLE);

    char hdr[64];
    std::snprintf(hdr, sizeof(hdr), "%.20s (CH %u)", ap.ssid.c_str(), ap.channel);
    lv_obj_t *hl = makeLabel(s_join_modal, hdr, fontBody(), COL_CYAN);
    lv_obj_set_pos(hl, 2, 2);

    if (ap.auth_mode == 0) {
        // Open Wi-Fi: big clean Join + Monitor CH buttons
        lv_obj_t *info = makeLabel(s_join_modal, "Open network (no password).\nJoin now or monitor its channel.",
                                   fontBody(), COL_TEXT);
        lv_obj_set_width(info, CONTENT_W - 8);
        lv_obj_set_pos(info, 2, 48);

        lv_obj_t *b_ok = makeButton(s_join_modal, "JOIN OPEN WI-FI", CONTENT_W, 56, COL_GREEN, 0x0A2418, fontBtn());
        lv_obj_set_pos(b_ok, 0, 128);
        lv_obj_add_event_cb(b_ok, onJoinBtn, LV_EVENT_CLICKED, nullptr);

        char mtxt[32];
        std::snprintf(mtxt, sizeof(mtxt), "MONITOR CH %u", ap.channel ? ap.channel : 1);
        lv_obj_t *b_mon = makeButton(s_join_modal, mtxt, CONTENT_W, 54, COL_AMBER, COL_CARD_ALT, fontBtn());
        lv_obj_set_pos(b_mon, 0, 196);
        lv_obj_add_event_cb(b_mon, onMonitorApCh, LV_EVENT_CLICKED, nullptr);

        lv_obj_t *b_cx = makeButton(s_join_modal, "CANCEL", CONTENT_W - 24, 52, COL_RED, 0x260A14, fontBtn());
        lv_obj_align(b_cx, LV_ALIGN_BOTTOM_MID, 0, -4);
        lv_obj_add_event_cb(b_cx, onCancelJoin, LV_EVENT_CLICKED, nullptr);
        return;
    }

    s_join_ta = lv_textarea_create(s_join_modal);
    lv_obj_set_size(s_join_ta, CONTENT_W, 48);
    lv_obj_set_pos(s_join_ta, 0, 32);
    lv_textarea_set_one_line(s_join_ta, true);
    lv_textarea_set_placeholder_text(s_join_ta, "Wi-Fi password...");
    lv_obj_set_style_bg_color(s_join_ta, lv_color_hex(0x0C1524), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_join_ta, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_join_ta, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_join_ta, fontBody(), LV_PART_MAIN);

    auto cfg = ConfigStore::instance().get();
    if (cfg.wifi_ssid == ap.ssid && !cfg.wifi_pass.empty()) {
        lv_textarea_set_text(s_join_ta, cfg.wifi_pass.c_str());
    }

    lv_obj_t *b_ok = makeButton(s_join_modal, "JOIN", 140, 44, COL_GREEN, 0x0A2418, fontBody());
    lv_obj_set_pos(b_ok, 0, 88);
    lv_obj_add_event_cb(b_ok, onJoinBtn, LV_EVENT_CLICKED, nullptr);

    char mtxt[24];
    std::snprintf(mtxt, sizeof(mtxt), "GUARD CH%u", ap.channel ? ap.channel : 1);
    lv_obj_t *b_mon = makeButton(s_join_modal, mtxt, 134, 44, COL_AMBER, COL_CARD_ALT, fontCaption());
    lv_obj_set_pos(b_mon, 146, 88);
    lv_obj_add_event_cb(b_mon, onMonitorApCh, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_cx = makeButton(s_join_modal, "BACK", 96, 44, COL_RED, 0x260A14, fontCaption());
    lv_obj_set_pos(b_cx, 286, 88);
    lv_obj_add_event_cb(b_cx, onCancelJoin, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *kb = lv_keyboard_create(s_join_modal);
    lv_obj_set_size(kb, CONTENT_W, 244);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    styleKeyboard(kb);
    lv_keyboard_set_textarea(kb, s_join_ta);
    lv_obj_add_event_cb(kb, onKbEvent, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(kb, onKbEvent, LV_EVENT_CANCEL, nullptr);
}

void onApRowClick(lv_event_t *e)
{
    size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx >= s_cached_aps.size()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    openJoinModal(s_cached_aps[idx]);
}

void setTab(int m)
{
    s_mode = m;
    if (!s_pan_scan) return;
    lv_obj_add_flag(s_pan_scan, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pan_ch, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pan_sniff, LV_OBJ_FLAG_HIDDEN);
    if (m == 0) lv_obj_remove_flag(s_pan_scan, LV_OBJ_FLAG_HIDDEN);
    else if (m == 1) lv_obj_remove_flag(s_pan_ch, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_pan_sniff, LV_OBJ_FLAG_HIDDEN);

    setTabActive(s_tab_btns[0], m == 0, COL_GREEN);
    setTabActive(s_tab_btns[1], m == 1, COL_CYAN);
    setTabActive(s_tab_btns[2], m == 2, COL_AMBER);
}

void onTabClick(lv_event_t *e)
{
    int m = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    setTab(m);
}

void onScanBtn(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    s_last_ap_hash = 0;
    WifiRecon::instance().startScan();
    if (s_scan_status) lv_label_set_text(s_scan_status, "Scanning...");
}

void onToggleSniff(lv_event_t *e)
{
    bool with_pcap = reinterpret_cast<intptr_t>(lv_event_get_user_data(e)) != 0;
    BoardHal::instance().haptic(HapticPattern::Click);
    auto st = WifiRecon::instance().getSnifferStats();
    if (st.active) {
        WifiRecon::instance().stopSniffer();
        UiManager::instance().showToast("Guard stopped", COL_MUTED);
    } else {
        if (with_pcap && !BoardHal::instance().getStorage().sd_mounted) {
            UiManager::instance().showToast("Insert microSD card for PCAP!", COL_AMBER);
            return;
        }
        WifiRecon::instance().startSniffer(with_pcap, true, 1);
        UiManager::instance().showToast(with_pcap ? "PCAP recording ON" : "Guard monitor ON", COL_GREEN);
    }
}

void onChStep(lv_event_t *e)
{
    int delta = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    auto st = WifiRecon::instance().getSnifferStats();
    if (delta == 0) {
        WifiRecon::instance().setSnifferChannel(st.current_channel, !st.channel_hop);
    } else {
        int next = static_cast<int>(st.current_channel) + delta;
        if (next < 1) next = 13;
        if (next > 13) next = 1;
        WifiRecon::instance().setSnifferChannel(static_cast<uint8_t>(next), false);
    }
}

void rebuildApButtons(const std::vector<WifiApInfo> &aps, const WifiStatus &ws)
{
    if (!s_scan_box) return;
    lv_obj_clean(s_scan_box);
    s_cached_aps.clear();

    if (aps.empty()) {
        lv_obj_t *l = makeLabel(s_scan_box, "Tap [SCAN] to find nearby Wi-Fi.\nTap any network to join or guard.",
                                fontBody(), COL_MUTED);
        lv_obj_set_width(l, CONTENT_W - 28);
        return;
    }

    for (size_t i = 0; i < aps.size() && i < 16; ++i) {
        if (aps[i].hidden) continue;
        size_t idx = s_cached_aps.size();
        s_cached_aps.push_back(aps[i]);

        bool connected = (ws.sta_connected && ws.sta_ssid == aps[i].ssid);
        uint32_t accent = connected ? COL_GREEN : (aps[i].auth_mode == 0 ? COL_AMBER : COL_CYAN);
        uint32_t bg = connected ? 0x0A2418 : COL_CARD_ALT;

        lv_obj_t *row = lv_button_create(s_scan_box);
        lv_obj_set_size(row, CONTENT_W - 24, 62);
        lv_obj_set_style_bg_color(row, lv_color_hex(bg), LV_PART_MAIN);
        lv_obj_set_style_border_color(row, lv_color_hex(accent), LV_PART_MAIN);
        lv_obj_set_style_border_width(row, connected ? 2 : 1, LV_PART_MAIN);
        lv_obj_set_style_radius(row, 12, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(row, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(row, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(row, 6, LV_PART_MAIN);
        lv_obj_add_event_cb(row, onApRowClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(idx));

        std::string title = (connected ? "* " : "") + aps[i].ssid;
        lv_obj_t *t = makeLabel(row, title.c_str(), fontBody(), connected ? COL_GREEN : COL_TEXT);
        lv_label_set_long_mode(t, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(t, CONTENT_W - 52);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 0);

        char sub[64];
        std::snprintf(sub, sizeof(sub), "%s (%ddBm)  -  %s  -  CH %u",
                      rssiStrength(aps[i].rssi), aps[i].rssi, aps[i].authStr(), aps[i].channel);
        lv_obj_t *s = makeLabel(row, sub, fontCaption(), connected ? COL_GREEN : COL_MUTED);
        lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    }
}

void refreshWifiUi(lv_timer_t *)
{
    if (!s_pan_scan || s_join_modal) return;

    auto aps = WifiRecon::instance().getScanResults();
    auto ws = WifiRecon::instance().getStatus();
    bool scanning = WifiRecon::instance().isScanning();

    if (s_mode == 0 && s_scan_box) {
        if (ws.sta_connected) {
            lv_label_set_text_fmt(s_scan_status, "Online: %s", ws.sta_ip.c_str());
            lv_obj_set_style_text_color(s_scan_status, lv_color_hex(COL_GREEN), LV_PART_MAIN);
        } else {
            lv_label_set_text_fmt(s_scan_status, "%s (%zu)", scanning ? "Scanning..." : "Networks", aps.size());
            lv_obj_set_style_text_color(s_scan_status, lv_color_hex(COL_AMBER), LV_PART_MAIN);
        }

        if (!isUserTouchingOrScrolling(s_scan_box)) {
            size_t h = aps.size() * 131 + (ws.sta_connected ? 17 : 0);
            if (!aps.empty()) h ^= static_cast<size_t>(aps[0].rssi) * 31 + aps[0].ssid.size();
            if (h != s_last_ap_hash) {
                s_last_ap_hash = h;
                rebuildApButtons(aps, ws);
            }
        }
    } else if (s_mode == 1) {
        uint8_t cnts[14] = {};
        int8_t peaks[14] = {};
        WifiRecon::instance().getChannelStats(cnts, peaks);
        int best_ch = 1;
        int best_cnt = 999;
        for (int c = 1; c <= 13; ++c) {
            int val = std::min<int>(100, cnts[c] * 20);
            if (s_ch_bars[c - 1]) lv_bar_set_value(s_ch_bars[c - 1], val, LV_ANIM_OFF);
            if ((c == 1 || c == 6 || c == 11) && cnts[c] < best_cnt) {
                best_cnt = cnts[c];
                best_ch = c;
            }
        }
        if (s_ch_best_lbl) {
            lv_label_set_text_fmt(s_ch_best_lbl, "Best Clean Channel: CH %d (%d APs)", best_ch, best_cnt);
        }
    } else if (s_mode == 2 && s_stat_pps) {
        auto sn = WifiRecon::instance().getSnifferStats();
        lv_label_set_text_fmt(s_stat_pps, "%lu /s", static_cast<unsigned long>(sn.pps));
        lv_label_set_text_fmt(s_stat_kick, "%lu", static_cast<unsigned long>(sn.deauth_pkts));
        lv_obj_set_style_text_color(s_stat_kick, lv_color_hex(sn.deauth_pkts > 0 ? COL_RED : COL_GREEN), LV_PART_MAIN);
        lv_label_set_text_fmt(s_stat_ch, "CH %u %s", sn.current_channel, sn.channel_hop ? "HOP" : "FIX");
        lv_label_set_text_fmt(s_stat_pcap, sn.pcap_recording ? "%lu" : "OFF",
                              static_cast<unsigned long>(sn.pcap_written_pkts));

        if (s_probes_lbl) {
            auto probes = WifiRecon::instance().getRecentProbes();
            if (probes.empty()) {
                lv_label_set_text(s_probes_lbl, sn.active ? "Listening for nearby probes..." : "Tap [START GUARD] to scan");
            } else {
                std::string ptxt = "Probed Wi-Fi: ";
                for (size_t i = 0; i < probes.size() && i < 3; ++i) {
                    if (i > 0) ptxt += ", ";
                    ptxt += probes[i];
                }
                lv_label_set_text(s_probes_lbl, ptxt.c_str());
            }
        }

        if (s_sniff_btn_lbl && s_sniff_btn) {
            lv_label_set_text(s_sniff_btn_lbl, sn.active ? "STOP GUARD" : "START GUARD");
            lv_obj_set_style_border_color(s_sniff_btn, lv_color_hex(sn.active ? COL_RED : COL_GREEN), LV_PART_MAIN);
            lv_obj_set_style_text_color(s_sniff_btn_lbl, lv_color_hex(sn.active ? COL_RED : COL_GREEN), LV_PART_MAIN);
        }

        if (sn.deauth_alert) {
            lv_label_set_text(s_ids_banner, "!! WI-FI KICK ATTACK DETECTED !!");
            lv_obj_set_style_bg_color(s_ids_banner, lv_color_hex(0x4A0816), LV_PART_MAIN);
            lv_obj_set_style_text_color(s_ids_banner, lv_color_hex(COL_RED), LV_PART_MAIN);
        } else {
            lv_label_set_text(s_ids_banner, sn.active ? "GUARD ACTIVE: ALL CLEAR" : "GUARD IDLE (PASSIVE)");
            lv_obj_set_style_bg_color(s_ids_banner, lv_color_hex(0x0A1F14), LV_PART_MAIN);
            lv_obj_set_style_text_color(s_ids_banner, lv_color_hex(COL_GREEN), LV_PART_MAIN);
        }
    }
}

void onExitWifi()
{
    closeJoinModalAsync();
    s_root = s_pan_scan = s_pan_ch = s_pan_sniff = nullptr;
    for (auto &b : s_tab_btns) b = nullptr;
    for (auto &b : s_ch_bars) b = nullptr;
    s_scan_box = s_scan_status = s_ch_best_lbl = nullptr;
    s_ids_banner = s_stat_pps = s_stat_kick = s_stat_ch = s_stat_pcap = nullptr;
    s_probes_lbl = s_sniff_btn = s_sniff_btn_lbl = nullptr;
    s_cached_aps.clear();
    s_last_ap_hash = 0;
}

} // namespace

AppScreen buildWifiReconApp(lv_obj_t *parent)
{
    s_last_ap_hash = 0;
    s_root = lv_obj_create(parent);
    lv_obj_set_size(s_root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_root, 6, LV_PART_MAIN);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    // 3 Top Tabs (46px tall, 18px crisp font)
    s_tab_btns[0] = makeButton(s_root, "JOIN", 122, 46, COL_GREEN, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[0], 0, 0);
    lv_obj_add_event_cb(s_tab_btns[0], onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    s_tab_btns[1] = makeButton(s_root, "CHANNELS", 126, 46, COL_CYAN, COL_CARD, fontCaption());
    lv_obj_set_pos(s_tab_btns[1], 128, 0);
    lv_obj_add_event_cb(s_tab_btns[1], onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    s_tab_btns[2] = makeButton(s_root, "GUARD", 122, 46, COL_AMBER, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[2], 260, 0);
    lv_obj_add_event_cb(s_tab_btns[2], onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    // === PANEL 0: JOIN WI-FI ===
    s_pan_scan = lv_obj_create(s_root);
    lv_obj_set_size(s_pan_scan, CONTENT_W, BODY_H - 60);
    lv_obj_set_pos(s_pan_scan, 0, 52);
    lv_obj_set_style_bg_opa(s_pan_scan, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_scan, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_scan, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_scan, LV_OBJ_FLAG_SCROLLABLE);

    s_scan_status = makeLabel(s_pan_scan, "Scanning...", fontBody(), COL_GREEN);
    lv_label_set_long_mode(s_scan_status, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_scan_status, CONTENT_W - 114);
    lv_obj_set_pos(s_scan_status, 2, 10);

    lv_obj_t *btn_scan = makeButton(s_pan_scan, "SCAN", 104, 42, COL_GREEN, 0x092418, fontBody());
    lv_obj_align(btn_scan, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(btn_scan, onScanBtn, LV_EVENT_CLICKED, nullptr);

    s_scan_box = lv_obj_create(s_pan_scan);
    lv_obj_set_size(s_scan_box, CONTENT_W, BODY_H - 110);
    lv_obj_set_pos(s_scan_box, 0, 48);
    lv_obj_set_style_bg_color(s_scan_box, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_scan_box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(s_scan_box, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_scan_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_scan_box, 26, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_scan_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_scan_box, 8, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_scan_box, LV_DIR_VER);

    // === PANEL 1: CHANNEL CROWDING ===
    s_pan_ch = makeCard(s_root, CONTENT_W, BODY_H - 64, COL_BORDER);
    lv_obj_set_pos(s_pan_ch, 0, 52);
    s_ch_best_lbl = makeLabel(s_pan_ch, "Best Clean Channel: CH 1", fontBody(), COL_GREEN);
    lv_obj_align(s_ch_best_lbl, LV_ALIGN_TOP_MID, 0, 0);

    for (int i = 0; i < 13; ++i) {
        int x = 6 + i * 27;
        s_ch_bars[i] = lv_bar_create(s_pan_ch);
        lv_obj_set_size(s_ch_bars[i], 18, 224);
        lv_obj_set_pos(s_ch_bars[i], x, 38);
        lv_bar_set_range(s_ch_bars[i], 0, 100);
        lv_obj_set_style_bg_color(s_ch_bars[i], lv_color_hex(0x131D2B), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_ch_bars[i], lv_color_hex((i == 0 || i == 5 || i == 10) ? COL_CYAN : COL_GREEN), LV_PART_INDICATOR);

        if (i == 0 || i == 5 || i == 10 || i == 12) {
            char cl[4];
            std::snprintf(cl, sizeof(cl), "%d", i + 1);
            lv_obj_t *nl = makeLabel(s_pan_ch, cl, fontCaption(), COL_TEXT);
            lv_obj_set_pos(nl, x - 2, 270);
        }
    }

    // === PANEL 2: WI-FI GUARD (SNIFFER + KICK IDS + PROBES) ===
    s_pan_sniff = lv_obj_create(s_root);
    lv_obj_set_size(s_pan_sniff, CONTENT_W, BODY_H - 60);
    lv_obj_set_pos(s_pan_sniff, 0, 52);
    lv_obj_set_style_bg_opa(s_pan_sniff, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_sniff, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_sniff, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_sniff, LV_OBJ_FLAG_SCROLLABLE);

    s_ids_banner = lv_label_create(s_pan_sniff);
    lv_obj_set_size(s_ids_banner, CONTENT_W, 38);
    lv_obj_set_pos(s_ids_banner, 0, 0);
    lv_obj_set_style_bg_opa(s_ids_banner, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ids_banner, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_top(s_ids_banner, 8, LV_PART_MAIN);
    lv_obj_set_style_text_align(s_ids_banner, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(s_ids_banner, fontBody(), LV_PART_MAIN);

    // 2x2 Plain-English Stat Cards
    auto mkStat = [&](int x, int y, const char *cap, uint32_t col, lv_obj_t **out_val) {
        lv_obj_t *c = makeCard(s_pan_sniff, 185, 68, COL_BORDER);
        lv_obj_set_pos(c, x, y);
        lv_obj_set_style_pad_all(c, 8, LV_PART_MAIN);
        lv_obj_t *k = makeLabel(c, cap, fontCaption(), COL_MUTED);
        lv_obj_align(k, LV_ALIGN_TOP_LEFT, 2, 0);
        *out_val = makeLabel(c, "0", fontTitle(), col);
        lv_obj_align(*out_val, LV_ALIGN_BOTTOM_LEFT, 2, 0);
    };
    mkStat(0,   44, "Traffic",     COL_CYAN,  &s_stat_pps);
    mkStat(197, 44, "Kick Alerts", COL_GREEN, &s_stat_kick);
    mkStat(0,  118, "Channel",     COL_AMBER, &s_stat_ch);
    mkStat(197,118, "SD Capture",  COL_PURPLE,&s_stat_pcap);

    lv_obj_t *pcard = makeCard(s_pan_sniff, CONTENT_W, 44, COL_BORDER);
    lv_obj_set_pos(pcard, 0, 192);
    lv_obj_set_style_pad_all(pcard, 8, LV_PART_MAIN);
    s_probes_lbl = makeLabel(pcard, "Tap [START GUARD] to scan", fontCaption(), COL_TEXT);
    lv_label_set_long_mode(s_probes_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_probes_lbl, CONTENT_W - 20);
    lv_obj_center(s_probes_lbl);

    s_sniff_btn = lv_button_create(s_pan_sniff);
    lv_obj_set_size(s_sniff_btn, 185, 50);
    lv_obj_set_pos(s_sniff_btn, 0, 242);
    lv_obj_set_style_bg_color(s_sniff_btn, lv_color_hex(0x0B2418), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_sniff_btn, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_sniff_btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_sniff_btn, 12, LV_PART_MAIN);
    lv_obj_add_event_cb(s_sniff_btn, onToggleSniff, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));
    s_sniff_btn_lbl = makeLabel(s_sniff_btn, "START GUARD", fontBody(), COL_GREEN);
    lv_obj_center(s_sniff_btn_lbl);

    lv_obj_t *b_pcap = makeButton(s_pan_sniff, "REC PCAP", 185, 50, COL_RED, 0x260A14, fontBody());
    lv_obj_set_pos(b_pcap, 197, 242);
    lv_obj_add_event_cb(b_pcap, onToggleSniff, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_chm = makeButton(s_pan_sniff, "CH -", 112, 44, COL_CYAN, COL_CARD_ALT, fontBody());
    lv_obj_align(b_chm, LV_ALIGN_BOTTOM_LEFT, 10, 0);
    lv_obj_add_event_cb(b_chm, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(-1));

    lv_obj_t *b_hop = makeButton(s_pan_sniff, "HOP", 118, 44, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_align(b_hop, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(b_hop, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *b_chp = makeButton(s_pan_sniff, "CH +", 112, 44, COL_CYAN, COL_CARD_ALT, fontBody());
    lv_obj_align(b_chp, LV_ALIGN_BOTTOM_RIGHT, -10, 0);
    lv_obj_add_event_cb(b_chp, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    setTab(0);
    if (WifiRecon::instance().getScanResults().empty()) {
        WifiRecon::instance().startScan();
    }
    refreshWifiUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshWifiUi, 500, nullptr);
    return {s_root, tmr, onExitWifi};
}

} // namespace cipher::ui
