#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

#include "hal/board_hal.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

int s_mode = 0; // 0=SCAN, 1=CHANNELS, 2=SNIFFER
lv_obj_t *s_pan_scan = nullptr;
lv_obj_t *s_pan_ch = nullptr;
lv_obj_t *s_pan_sniff = nullptr;

lv_obj_t *s_scan_list = nullptr;
lv_obj_t *s_scan_status = nullptr;
lv_obj_t *s_ch_bars[13] = {};
lv_obj_t *s_ch_cnts[13] = {};
lv_obj_t *s_sniff_stats = nullptr;
lv_obj_t *s_ids_banner = nullptr;
lv_obj_t *s_sniff_btn_lbl = nullptr;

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

void refreshWifiUi(lv_timer_t *)
{
    if (!s_pan_scan) return;

    auto aps = WifiRecon::instance().getScanResults();
    bool scanning = WifiRecon::instance().isScanning();

    if (s_mode == 0 && s_scan_list) {
        lv_label_set_text_fmt(s_scan_status, "%s  (%zu APs)",
                              scanning ? "SCANNING..." : "READY", aps.size());
        std::string txt;
        for (size_t i = 0; i < aps.size() && i < 24; ++i) {
            char line[96];
            std::snprintf(line, sizeof(line), "CH%-2u %4ddB %-6s %s\n",
                          aps[i].channel, aps[i].rssi, aps[i].authStr(), aps[i].ssid.c_str());
            txt += line;
        }
        if (txt.empty()) txt = "Tap [SCAN] to discover 2.4GHz networks.";
        lv_label_set_text(s_scan_list, txt.c_str());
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
    s_pan_scan = s_pan_ch = s_pan_sniff = nullptr;
    s_scan_list = s_scan_status = s_sniff_stats = s_ids_banner = s_sniff_btn_lbl = nullptr;
}

} // namespace

AppScreen buildWifiReconApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 10, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // Top mode switcher
    lv_obj_t *t0 = makeButton(root, "AP SCAN", 122, 38, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t0, 0, 0);
    lv_obj_add_event_cb(t0, onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *t1 = makeButton(root, "CHANNELS", 122, 38, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t1, 134, 0);
    lv_obj_add_event_cb(t1, onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *t2 = makeButton(root, "SNIFFER", 122, 38, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t2, 268, 0);
    lv_obj_add_event_cb(t2, onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    // Panel 0: AP Scanner
    s_pan_scan = lv_obj_create(root);
    lv_obj_set_size(s_pan_scan, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_scan, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_scan, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_scan, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_scan, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_scan, LV_OBJ_FLAG_SCROLLABLE);

    s_scan_status = makeLabel(s_pan_scan, "READY", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_set_pos(s_scan_status, 2, 8);

    lv_obj_t *btn_scan = makeButton(s_pan_scan, "SCAN", 110, 38, COL_GREEN, 0x092418, &lv_font_montserrat_14);
    lv_obj_align(btn_scan, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(btn_scan, onScanBtn, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *sbox = lv_obj_create(s_pan_scan);
    lv_obj_set_size(sbox, SCREEN_W - 20, BODY_H - 114);
    lv_obj_set_pos(sbox, 0, 46);
    lv_obj_set_style_bg_color(sbox, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(sbox, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(sbox, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(sbox, 8, LV_PART_MAIN);
    lv_obj_set_scroll_dir(sbox, LV_DIR_VER);

    s_scan_list = makeLabel(sbox, "", &lv_font_montserrat_14, COL_TEXT);
    lv_obj_set_width(s_scan_list, SCREEN_W - 42);

    // Panel 1: 13-Channel Congestion Graph
    s_pan_ch = makeCard(root, SCREEN_W - 20, BODY_H - 64, COL_BORDER);
    lv_obj_set_pos(s_pan_ch, 0, 46);
    makeLabel(s_pan_ch, "2.4GHz CHANNEL CONGESTION (CH 1 - 13)", &lv_font_montserrat_14, COL_CYAN);
    for (int i = 0; i < 13; ++i) {
        int x = 6 + i * 28;
        s_ch_bars[i] = lv_bar_create(s_pan_ch);
        lv_obj_set_size(s_ch_bars[i], 18, 250);
        lv_obj_set_pos(s_ch_bars[i], x, 48);
        lv_bar_set_range(s_ch_bars[i], 0, 100);
        lv_obj_set_style_bg_color(s_ch_bars[i], lv_color_hex(0x131D2B), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_ch_bars[i], lv_color_hex((i == 0 || i == 5 || i == 10) ? COL_CYAN : COL_GREEN), LV_PART_INDICATOR);

        s_ch_cnts[i] = makeLabel(s_pan_ch, "0", &lv_font_montserrat_12, COL_AMBER);
        lv_obj_set_pos(s_ch_cnts[i], x + 4, 28);

        char cl[4];
        std::snprintf(cl, sizeof(cl), "%d", i + 1);
        lv_obj_t *nl = makeLabel(s_pan_ch, cl, &lv_font_montserrat_12, COL_MUTED);
        lv_obj_set_pos(nl, x + 2, 306);
    }

    // Panel 2: Promiscuous Sniffer + Deauth IDS + PCAP
    s_pan_sniff = lv_obj_create(root);
    lv_obj_set_size(s_pan_sniff, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_sniff, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_sniff, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_sniff, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_sniff, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_sniff, LV_OBJ_FLAG_SCROLLABLE);

    s_ids_banner = lv_label_create(s_pan_sniff);
    lv_obj_set_size(s_ids_banner, SCREEN_W - 20, 34);
    lv_obj_set_pos(s_ids_banner, 0, 0);
    lv_obj_set_style_bg_opa(s_ids_banner, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ids_banner, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_top(s_ids_banner, 8, LV_PART_MAIN);
    lv_obj_set_style_text_align(s_ids_banner, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(s_ids_banner, &lv_font_montserrat_14, LV_PART_MAIN);

    lv_obj_t *scard = makeCard(s_pan_sniff, SCREEN_W - 20, 210, COL_BORDER);
    lv_obj_set_pos(scard, 0, 42);
    s_sniff_stats = makeLabel(scard, "", &lv_font_montserrat_16, COL_TEXT);
    lv_obj_set_width(s_sniff_stats, SCREEN_W - 44);

    lv_obj_t *b_mon = lv_button_create(s_pan_sniff);
    lv_obj_set_size(b_mon, 188, 54);
    lv_obj_set_pos(b_mon, 0, 264);
    lv_obj_set_style_bg_color(b_mon, lv_color_hex(0x0B2418), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_mon, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_mon, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b_mon, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(b_mon, onToggleSniff, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));
    s_sniff_btn_lbl = makeLabel(b_mon, "START MONITOR", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_center(s_sniff_btn_lbl);

    lv_obj_t *b_pcap = makeButton(s_pan_sniff, "REC PCAP (SD)", 188, 54, COL_RED, 0x260A14, &lv_font_montserrat_14);
    lv_obj_set_pos(b_pcap, 202, 264);
    lv_obj_add_event_cb(b_pcap, onToggleSniff, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_chm = makeButton(s_pan_sniff, "CH -", 118, 48, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_16);
    lv_obj_set_pos(b_chm, 0, 328);
    lv_obj_add_event_cb(b_chm, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(-1));

    lv_obj_t *b_hop = makeButton(s_pan_sniff, "HOP/LOCK", 136, 48, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_hop, 127, 328);
    lv_obj_add_event_cb(b_hop, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *b_chp = makeButton(s_pan_sniff, "CH +", 118, 48, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_16);
    lv_obj_set_pos(b_chp, 272, 328);
    lv_obj_add_event_cb(b_chp, onChStep, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    setTab(0);
    if (WifiRecon::instance().getScanResults().empty()) {
        WifiRecon::instance().startScan();
    }
    refreshWifiUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshWifiUi, 400, nullptr);
    return {root, tmr, onExitWifi};
}

} // namespace cipher::ui
