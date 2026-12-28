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

int s_mode = 0; // 0=SCAN+JOIN, 1=CHANNELS, 2=SNIFFER
lv_obj_t *s_root = nullptr;
lv_obj_t *s_pan_scan = nullptr;
lv_obj_t *s_pan_ch = nullptr;
lv_obj_t *s_pan_sniff = nullptr;

lv_obj_t *s_scan_box = nullptr;
lv_obj_t *s_scan_status = nullptr;
lv_obj_t *s_ch_bars[13] = {};
lv_obj_t *s_ch_cnts[13] = {};
lv_obj_t *s_sniff_stats = nullptr;
lv_obj_t *s_ids_banner = nullptr;
lv_obj_t *s_sniff_btn_lbl = nullptr;

// Cached AP list for clickable buttons
std::vector<WifiApInfo> s_cached_aps;
size_t s_last_ap_hash = 0;

// On-watch Wi-Fi Join Keyboard Modal
lv_obj_t *s_join_modal = nullptr;
lv_obj_t *s_join_ta = nullptr;
std::string s_join_ssid;

void closeJoinModal()
{
    if (s_join_modal) {
        lv_obj_delete(s_join_modal);
        s_join_modal = nullptr;
        s_join_ta = nullptr;
    }
}

void doJoinNow()
{
    std::string pass = s_join_ta ? lv_textarea_get_text(s_join_ta) : "";
    std::string ssid = s_join_ssid;
    closeJoinModal();
    if (ssid.empty()) return;

    BoardHal::instance().haptic(HapticPattern::Success);
    WifiRecon::instance().connectSta(ssid, pass);
    UiManager::instance().showToast("Joining " + ssid + "...", COL_GREEN);
}

void onJoinBtn(lv_event_t *)
{
    doJoinNow();
}

void onCancelJoin(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    closeJoinModal();
}

void onKbEvent(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        doJoinNow();
    } else if (code == LV_EVENT_CANCEL) {
        closeJoinModal();
    }
}

void openJoinModal(const WifiApInfo &ap)
{
    if (!s_root) return;
    closeJoinModal();
    s_join_ssid = ap.ssid;

    // Open network? Join immediately without asking for password!
    if (ap.auth_mode == 0) {
        BoardHal::instance().haptic(HapticPattern::Success);
        WifiRecon::instance().connectSta(ap.ssid, "");
        UiManager::instance().showToast("Joining open " + ap.ssid + "...", COL_GREEN);
        return;
    }

    s_join_modal = lv_obj_create(s_root);
    lv_obj_set_size(s_join_modal, SCREEN_W, BODY_H);
    lv_obj_set_pos(s_join_modal, -10, -10);
    lv_obj_set_style_bg_color(s_join_modal, lv_color_hex(0x04070D), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_join_modal, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_join_modal, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_join_modal, 10, LV_PART_MAIN);
    lv_obj_clear_flag(s_join_modal, LV_OBJ_FLAG_SCROLLABLE);

    std::string hdr = "JOIN WI-FI: " + ap.ssid;
    lv_obj_t *hl = makeLabel(s_join_modal, hdr.c_str(), &lv_font_montserrat_16, COL_CYAN);
    lv_obj_set_pos(hl, 4, 4);

    s_join_ta = lv_textarea_create(s_join_modal);
    lv_obj_set_size(s_join_ta, SCREEN_W - 24, 52);
    lv_obj_set_pos(s_join_ta, 2, 34);
    lv_textarea_set_one_line(s_join_ta, true);
    lv_textarea_set_placeholder_text(s_join_ta, "Type Wi-Fi password...");
    lv_obj_set_style_bg_color(s_join_ta, lv_color_hex(0x0C1524), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_join_ta, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_join_ta, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_join_ta, &lv_font_montserrat_18, LV_PART_MAIN);

    // Pre-fill if matching saved SSID
    auto cfg = ConfigStore::instance().get();
    if (cfg.wifi_ssid == ap.ssid && !cfg.wifi_pass.empty()) {
        lv_textarea_set_text(s_join_ta, cfg.wifi_pass.c_str());
    }

    lv_obj_t *b_ok = makeButton(s_join_modal, "JOIN WI-FI", 216, 46, COL_GREEN, 0x0A2418, &lv_font_montserrat_16);
    lv_obj_set_pos(b_ok, 2, 96);
    lv_obj_add_event_cb(b_ok, onJoinBtn, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_cx = makeButton(s_join_modal, "CANCEL", 158, 46, COL_RED, 0x260A14, &lv_font_montserrat_16);
    lv_obj_set_pos(b_cx, 228, 96);
    lv_obj_add_event_cb(b_cx, onCancelJoin, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *kb = lv_keyboard_create(s_join_modal);
    lv_obj_set_size(kb, SCREEN_W - 16, 246);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, s_join_ta);
    lv_obj_set_style_bg_color(kb, lv_color_hex(0x090F18), LV_PART_MAIN);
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
    if (m == 0) lv_obj_remove_flag(s_pan_scan, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_pan_scan, LV_OBJ_FLAG_HIDDEN);
    if (m == 1) lv_obj_remove_flag(s_pan_ch, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_pan_ch, LV_OBJ_FLAG_HIDDEN);
    if (m == 2) lv_obj_remove_flag(s_pan_sniff, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_pan_sniff, LV_OBJ_FLAG_HIDDEN);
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
    if (s_scan_status) lv_label_set_text(s_scan_status, "SCANNING 2.4GHZ...");
}

void onToggleSniff(lv_event_t *e)
{
    bool with_pcap = reinterpret_cast<intptr_t>(lv_event_get_user_data(e)) != 0;
    BoardHal::instance().haptic(HapticPattern::Click);
    auto st = WifiRecon::instance().getSnifferStats();
    if (st.active) {
        WifiRecon::instance().stopSniffer();
    } else {
        WifiRecon::instance().startSniffer(with_pcap, true, 1);
    }
}

void onChStep(lv_event_t *e)
{
    int delta = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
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
        makeLabel(s_scan_box, "Tap [SCAN] to find Wi-Fi networks.\nTap any network to join right on watch!",
                  &lv_font_montserrat_14, COL_MUTED);
        return;
    }

    for (size_t i = 0; i < aps.size() && i < 18; ++i) {
        if (aps[i].hidden) continue;
        size_t idx = s_cached_aps.size();
        s_cached_aps.push_back(aps[i]);

        bool connected = (ws.sta_connected && ws.sta_ssid == aps[i].ssid);
        char lbl[96];
        std::snprintf(lbl, sizeof(lbl), "%s%-16.16s  %ddB  %s",
                      connected ? "* " : "",
                      aps[i].ssid.c_str(), aps[i].rssi, aps[i].authStr());

        uint32_t accent = connected ? COL_GREEN : (aps[i].auth_mode == 0 ? COL_AMBER : COL_CYAN);
        uint32_t bg = connected ? 0x0A2418 : COL_CARD_ALT;
        lv_obj_t *row = makeButton(s_scan_box, lbl, SCREEN_W - 44, 44, accent, bg, &lv_font_montserrat_14);
        lv_obj_add_event_cb(row, onApRowClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(idx));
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
            lv_label_set_text_fmt(s_scan_status, "ONLINE: %s", ws.sta_ip.c_str());
            lv_obj_set_style_text_color(s_scan_status, lv_color_hex(COL_GREEN), LV_PART_MAIN);
        } else {
            lv_label_set_text_fmt(s_scan_status, "%s (%zu) Tap to Join",
                                  scanning ? "SCANNING..." : "TAP WI-FI", aps.size());
            lv_obj_set_style_text_color(s_scan_status, lv_color_hex(COL_AMBER), LV_PART_MAIN);
        }

        size_t h = aps.size() * 131 + (ws.sta_connected ? 17 : 0);
        if (!aps.empty()) h ^= static_cast<size_t>(aps[0].rssi) * 31 + aps[0].ssid.size();
        if (h != s_last_ap_hash) {
            s_last_ap_hash = h;
            rebuildApButtons(aps, ws);
        }
    } else if (s_mode == 1) {
        uint8_t cnts[14] = {};
        int8_t peaks[14] = {};
        WifiRecon::instance().getChannelStats(cnts, peaks);
        for (int c = 1; c <= 13; ++c) {
            int val = std::min<int>(100, cnts[c] * 20);
            lv_bar_set_value(s_ch_bars[c - 1], val, LV_ANIM_OFF);
            lv_label_set_text_fmt(s_ch_cnts[c - 1], "%u", cnts[c]);
        }
    } else if (s_mode == 2 && s_sniff_stats) {
        auto sn = WifiRecon::instance().getSnifferStats();
        lv_label_set_text_fmt(
            s_sniff_stats,
            "STATE : %s   CH: %u (%s)\n"
            "RATE  : %lu pkt/s   TOTAL: %lu\n"
            "MGMT  : %lu   DATA: %lu   CTRL: %lu\n"
            "BEACON: %lu   PROBE: %lu\n"
            "DEAUTH: %lu   PCAP: %s (%lu)\n"
            "LAST PROBE: %s",
            sn.active ? "PROMISCUOUS" : "STOPPED",
            sn.current_channel, sn.channel_hop ? "HOP" : "LOCK",
            static_cast<unsigned long>(sn.pps), static_cast<unsigned long>(sn.total_pkts),
            static_cast<unsigned long>(sn.mgmt_pkts), static_cast<unsigned long>(sn.data_pkts),
            static_cast<unsigned long>(sn.ctrl_pkts),
            static_cast<unsigned long>(sn.beacon_pkts), static_cast<unsigned long>(sn.probe_pkts),
            static_cast<unsigned long>(sn.deauth_pkts),
            sn.pcap_recording ? "REC" : "OFF", static_cast<unsigned long>(sn.pcap_written_pkts),
            sn.last_probe_ssid[0] ? sn.last_probe_ssid : "-"
        );
        if (s_sniff_btn_lbl) {
            lv_label_set_text(s_sniff_btn_lbl, sn.active ? "STOP SNIFFER" : "START MONITOR");
        }
        if (sn.deauth_alert) {
            lv_label_set_text(s_ids_banner, "!! DEAUTH FLOOD ATTACK DETECTED !!");
            lv_obj_set_style_bg_color(s_ids_banner, lv_color_hex(0x4A0816), LV_PART_MAIN);
            lv_obj_set_style_text_color(s_ids_banner, lv_color_hex(COL_RED), LV_PART_MAIN);
        } else {
            lv_label_set_text(s_ids_banner, "IDS STATUS: NORMAL (PASSIVE MONITOR)");
            lv_obj_set_style_bg_color(s_ids_banner, lv_color_hex(0x0A1F14), LV_PART_MAIN);
            lv_obj_set_style_text_color(s_ids_banner, lv_color_hex(COL_GREEN), LV_PART_MAIN);
        }
    }
}

void onExitWifi()
{
    closeJoinModal();
    s_root = s_pan_scan = s_pan_ch = s_pan_sniff = nullptr;
    s_scan_box = s_scan_status = s_sniff_stats = s_ids_banner = s_sniff_btn_lbl = nullptr;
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
    lv_obj_set_style_pad_all(s_root, 10, LV_PART_MAIN);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    // Top mode switcher
    lv_obj_t *t0 = makeButton(s_root, "JOIN / SCAN", 122, 38, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t0, 0, 0);
    lv_obj_add_event_cb(t0, onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *t1 = makeButton(s_root, "CHANNELS", 122, 38, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t1, 134, 0);
    lv_obj_add_event_cb(t1, onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *t2 = makeButton(s_root, "SNIFFER", 122, 38, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t2, 268, 0);
    lv_obj_add_event_cb(t2, onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    // Panel 0: Interactive Tap-to-Join AP Scanner
    s_pan_scan = lv_obj_create(s_root);
    lv_obj_set_size(s_pan_scan, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_scan, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_scan, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_scan, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_scan, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_scan, LV_OBJ_FLAG_SCROLLABLE);

    s_scan_status = makeLabel(s_pan_scan, "TAP WI-FI TO JOIN", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_set_pos(s_scan_status, 2, 10);

    lv_obj_t *btn_scan = makeButton(s_pan_scan, "SCAN", 104, 36, COL_GREEN, 0x092418, &lv_font_montserrat_14);
    lv_obj_align(btn_scan, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(btn_scan, onScanBtn, LV_EVENT_CLICKED, nullptr);

    s_scan_box = lv_obj_create(s_pan_scan);
    lv_obj_set_size(s_scan_box, SCREEN_W - 20, BODY_H - 112);
    lv_obj_set_pos(s_scan_box, 0, 44);
    lv_obj_set_style_bg_color(s_scan_box, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_scan_box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(s_scan_box, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_scan_box, 8, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_scan_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_scan_box, 6, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_scan_box, LV_DIR_VER);

    // Panel 1: 13-Channel Congestion Graph
    s_pan_ch = makeCard(s_root, SCREEN_W - 20, BODY_H - 64, COL_BORDER);
    lv_obj_set_pos(s_pan_ch, 0, 46);
    makeLabel(s_pan_ch, "2.4GHz CHANNEL CONGESTION (CH 1 - 13)", &lv_font_montserrat_14, COL_CYAN);
    for (int i = 0; i < 13; ++i) {
        int x = 6 + i * 28;
        s_ch_bars[i] = lv_bar_create(s_pan_ch);
        lv_obj_set_size(s_ch_bars[i], 18, 214);
        lv_obj_set_pos(s_ch_bars[i], x, 46);
        lv_bar_set_range(s_ch_bars[i], 0, 100);
        lv_obj_set_style_bg_color(s_ch_bars[i], lv_color_hex(0x131D2B), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_ch_bars[i], lv_color_hex((i == 0 || i == 5 || i == 10) ? COL_CYAN : COL_GREEN), LV_PART_INDICATOR);

        s_ch_cnts[i] = makeLabel(s_pan_ch, "0", &lv_font_montserrat_12, COL_AMBER);
        lv_obj_set_pos(s_ch_cnts[i], x + 4, 26);

        char cl[4];
        std::snprintf(cl, sizeof(cl), "%d", i + 1);
        lv_obj_t *nl = makeLabel(s_pan_ch, cl, &lv_font_montserrat_12, COL_MUTED);
        lv_obj_set_pos(nl, x + 2, 266);
    }

    // Panel 2: Promiscuous Sniffer + Deauth IDS + PCAP
    s_pan_sniff = lv_obj_create(s_root);
    lv_obj_set_size(s_pan_sniff, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_sniff, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_sniff, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_sniff, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_sniff, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_sniff, LV_OBJ_FLAG_SCROLLABLE);

    s_ids_banner = lv_label_create(s_pan_sniff);
    lv_obj_set_size(s_ids_banner, SCREEN_W - 20, 32);
    lv_obj_set_pos(s_ids_banner, 0, 0);
    lv_obj_set_style_bg_opa(s_ids_banner, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ids_banner, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_top(s_ids_banner, 7, LV_PART_MAIN);
    lv_obj_set_style_text_align(s_ids_banner, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(s_ids_banner, &lv_font_montserrat_14, LV_PART_MAIN);

    lv_obj_t *scard = makeCard(s_pan_sniff, SCREEN_W - 20, 178, COL_BORDER);
    lv_obj_set_pos(scard, 0, 38);
    s_sniff_stats = makeLabel(scard, "", &lv_font_montserrat_14, COL_TEXT);
    lv_obj_set_width(s_sniff_stats, SCREEN_W - 44);

    lv_obj_t *b_mon = lv_button_create(s_pan_sniff);
    lv_obj_set_size(b_mon, 188, 50);
    lv_obj_set_pos(b_mon, 0, 224);
    lv_obj_set_style_bg_color(b_mon, lv_color_hex(0x0B2418), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_mon, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_mon, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b_mon, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(b_mon, onToggleSniff, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));
    s_sniff_btn_lbl = makeLabel(b_mon, "START MONITOR", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_center(s_sniff_btn_lbl);

    lv_obj_t *b_pcap = makeButton(s_pan_sniff, "REC PCAP (SD)", 188, 50, COL_RED, 0x260A14, &lv_font_montserrat_14);
    lv_obj_set_pos(b_pcap, 202, 224);
    lv_obj_add_event_cb(b_pcap, onToggleSniff, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_chm = makeButton(s_pan_sniff, "CH -", 118, 46, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_16);
    lv_obj_set_pos(b_chm, 0, 282);
    lv_obj_add_event_cb(b_chm, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(-1));

    lv_obj_t *b_hop = makeButton(s_pan_sniff, "HOP/LOCK", 136, 46, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_hop, 127, 282);
    lv_obj_add_event_cb(b_hop, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *b_chp = makeButton(s_pan_sniff, "CH +", 118, 46, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_16);
    lv_obj_set_pos(b_chp, 272, 282);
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
