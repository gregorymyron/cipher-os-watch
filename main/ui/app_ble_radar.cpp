#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "esp_timer.h"
#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

int s_ble_tab = 0;     // 0=RADAR, 1=REMOTE, 2=MOUSE
int s_filter_mode = 0; // 0=ALL, 1=PHONES, 2=ALERTS
lv_obj_t *s_tab_btns[3] = {};
lv_obj_t *s_flt_btns[3] = {};
lv_obj_t *s_pan_radar = nullptr;
lv_obj_t *s_pan_hid = nullptr;
lv_obj_t *s_pan_pad = nullptr;

lv_obj_t *s_radar_hdr = nullptr;
lv_obj_t *s_scan_btn = nullptr;
lv_obj_t *s_scan_btn_lbl = nullptr;
lv_obj_t *s_radar_box = nullptr;

lv_obj_t *s_lock_card = nullptr;
lv_obj_t *s_lock_title = nullptr;
lv_obj_t *s_lock_dist = nullptr;
lv_obj_t *s_lock_meta = nullptr;
lv_obj_t *s_lock_bar = nullptr;
lv_obj_t *s_geiger_lbl = nullptr;

lv_obj_t *s_hid_status = nullptr;
lv_obj_t *s_pad_status = nullptr;

std::vector<BleDeviceInfo> s_shown_devs;
size_t s_last_list_hash = 0;
std::string s_locked_mac;
bool s_geiger_on = false;
int64_t s_last_geiger_us = 0;

bool s_pad_tracking = false;
int s_pad_last_x = 0;
int s_pad_last_y = 0;

const char *rssiToDist(int8_t rssi)
{
    if (rssi >= -48) return "~2 ft";
    if (rssi >= -58) return "~5 ft";
    if (rssi >= -68) return "~12 ft";
    if (rssi >= -78) return "~25 ft";
    if (rssi >= -88) return "~45 ft";
    return ">60 ft";
}

void updateFilterPills()
{
    setTabActive(s_flt_btns[0], s_filter_mode == 0, COL_AMBER);
    setTabActive(s_flt_btns[1], s_filter_mode == 1, COL_CYAN);
    setTabActive(s_flt_btns[2], s_filter_mode == 2, COL_RED);
}

void setBleTab(int t)
{
    s_ble_tab = t;
    if (!s_pan_radar) return;
    lv_obj_add_flag(s_pan_radar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pan_hid, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pan_pad, LV_OBJ_FLAG_HIDDEN);
    if (t == 0) lv_obj_remove_flag(s_pan_radar, LV_OBJ_FLAG_HIDDEN);
    else if (t == 1) lv_obj_remove_flag(s_pan_hid, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_pan_pad, LV_OBJ_FLAG_HIDDEN);

    setTabActive(s_tab_btns[0], t == 0, COL_CYAN);
    setTabActive(s_tab_btns[1], t == 1, COL_GREEN);
    setTabActive(s_tab_btns[2], t == 2, COL_AMBER);
}

void onBleTabClick(lv_event_t *e)
{
    int t = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    setBleTab(t);
}

void onFilterClick(lv_event_t *e)
{
    s_filter_mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    s_last_list_hash = 0;
    BoardHal::instance().haptic(HapticPattern::Click);
    updateFilterPills();
}

void onBleScanToggle(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    if (BleRadar::instance().isScanning()) BleRadar::instance().stopScan();
    else BleRadar::instance().startScan();
}

void onDevRowClick(lv_event_t *e)
{
    size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx >= s_shown_devs.size()) return;
    s_locked_mac = s_shown_devs[idx].addrStr();
    BoardHal::instance().haptic(HapticPattern::DoubleClick);
    BleRadar::instance().setContinuousScan(true);
    UiManager::instance().showToast("Tracking " + s_shown_devs[idx].fingerprint, COL_CYAN);
}

void onUnlockTarget(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    s_locked_mac.clear();
    s_geiger_on = false;
    BleRadar::instance().setContinuousScan(false);
}

void onToggleGeiger(lv_event_t *)
{
    s_geiger_on = !s_geiger_on;
    BoardHal::instance().haptic(HapticPattern::Click);
    if (s_geiger_lbl) {
        lv_label_set_text(s_geiger_lbl, s_geiger_on ? "VIBE: ON" : "VIBE: OFF");
    }
}

void onHidAdvToggle(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    bool cur = BleRadar::instance().isHidAdvertising();
    BleRadar::instance().setHidAdvertising(!cur);
    if (!cur) {
        UiManager::instance().showToast("Pair 'CIPHER-WATCH' in BT", COL_CYAN);
    }
}

void onCameraSnap(lv_event_t *)
{
    if (!BleRadar::instance().isHidConnected()) {
        UiManager::instance().showToast("Pair 'CIPHER-WATCH' in phone BT!", COL_AMBER);
        return;
    }
    BoardHal::instance().haptic(HapticPattern::Success);
    BleRadar::instance().runMacroAsync("combo", "MEDIA_VOL_UP");
    UiManager::instance().showToast("Photo snapped!", COL_GREEN);
}

void onMediaKey(lv_event_t *e)
{
    const char *key = static_cast<const char *>(lv_event_get_user_data(e));
    if (!BleRadar::instance().isHidConnected()) {
        UiManager::instance().showToast("Pair 'CIPHER-WATCH' in BT first!", COL_AMBER);
        return;
    }
    BoardHal::instance().haptic(HapticPattern::Click);
    BleRadar::instance().runMacroAsync("combo", key);
}

void onMacroFire(lv_event_t *e)
{
    size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    auto cfg = ConfigStore::instance().get();
    if (idx < cfg.ble_macros.size()) {
        if (!BleRadar::instance().isHidConnected()) {
            UiManager::instance().showToast("Pair 'CIPHER-WATCH' in BT first!", COL_AMBER);
            return;
        }
        BoardHal::instance().haptic(HapticPattern::Click);
        BleRadar::instance().runMacroAsync(cfg.ble_macros[idx].type, cfg.ble_macros[idx].payload);
        UiManager::instance().showToast("Sent: " + cfg.ble_macros[idx].name, COL_GREEN);
    }
}

void onTrackpadEvent(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lv_indev_t *indev = lv_indev_active();
        if (!indev) return;
        lv_point_t pt = {};
        lv_indev_get_point(indev, &pt);
        s_pad_last_x = pt.x;
        s_pad_last_y = pt.y;
        s_pad_tracking = true;
    } else if (code == LV_EVENT_PRESSING && s_pad_tracking) {
        lv_indev_t *indev = lv_indev_active();
        if (!indev) return;
        lv_point_t pt = {};
        lv_indev_get_point(indev, &pt);
        int dx = (pt.x - s_pad_last_x) * 2;
        int dy = (pt.y - s_pad_last_y) * 2;
        s_pad_last_x = pt.x;
        s_pad_last_y = pt.y;
        if ((dx != 0 || dy != 0) && BleRadar::instance().isHidConnected()) {
            BleRadar::instance().sendMouseMove(
                static_cast<int8_t>(std::clamp(dx, -60, 60)),
                static_cast<int8_t>(std::clamp(dy, -60, 60)), 0, 0);
        }
    } else if (code == LV_EVENT_RELEASED) {
        s_pad_tracking = false;
    }
}

void onMouseBtn(lv_event_t *e)
{
    int which = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (!BleRadar::instance().isHidConnected()) {
        UiManager::instance().showToast("Pair 'CIPHER-WATCH' in BT first!", COL_AMBER);
        return;
    }
    BoardHal::instance().haptic(HapticPattern::Click);
    if (which == 1) BleRadar::instance().sendMouseClick(0x01);
    else if (which == 2) BleRadar::instance().sendMouseClick(0x02);
    else if (which == 3) BleRadar::instance().sendMouseMove(0, 0, 0, 3);
    else if (which == 4) BleRadar::instance().sendMouseMove(0, 0, 0, -3);
}

void rebuildRadarRows(const std::vector<BleDeviceInfo> &filtered)
{
    if (!s_radar_box) return;
    lv_obj_clean(s_radar_box);
    s_shown_devs.clear();

    if (filtered.empty()) {
        const char *msg = (s_filter_mode == 1)
                              ? "No phones spotted yet.\nTap [SCAN] to spot iPhones & Galaxies."
                              : (s_filter_mode == 2)
                                    ? "All clear! No AirTags, Flock cams, Axon cams or Flippers."
                                    : "Tap [SCAN] to sweep phones, AirTags & cams.\nTap any device to track its distance!";
        lv_obj_t *l = makeLabel(s_radar_box, msg, fontBody(), COL_MUTED);
        lv_obj_set_width(l, CONTENT_W - 28);
        return;
    }

    for (size_t i = 0; i < filtered.size() && i < 18; ++i) {
        const auto &d = filtered[i];
        size_t idx = s_shown_devs.size();
        s_shown_devs.push_back(d);

        bool alert = (d.is_surveillance || d.is_tracker);
        uint32_t col = alert ? COL_RED : (d.is_phone ? COL_CYAN : COL_AMBER);
        uint32_t bg  = alert ? 0x260A14 : (d.is_phone ? 0x091A26 : COL_CARD_ALT);

        lv_obj_t *row = lv_button_create(s_radar_box);
        lv_obj_set_size(row, CONTENT_W - 22, 64);
        lv_obj_set_style_bg_color(row, lv_color_hex(bg), LV_PART_MAIN);
        lv_obj_set_style_border_color(row, lv_color_hex(col), LV_PART_MAIN);
        lv_obj_set_style_border_width(row, alert ? 2 : 1, LV_PART_MAIN);
        lv_obj_set_style_radius(row, 12, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(row, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(row, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(row, 6, LV_PART_MAIN);
        lv_obj_add_event_cb(row, onDevRowClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(idx));

        std::string title = d.fingerprint;
        if (!d.name.empty() && d.name != d.fingerprint) {
            title += " - " + d.name;
        }
        lv_obj_t *t = makeLabel(row, title.c_str(), fontBody(), alert ? COL_RED : COL_TEXT);
        lv_label_set_long_mode(t, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(t, CONTENT_W - 48);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 0);

        char sub[64];
        std::snprintf(sub, sizeof(sub), "%s  (%ddBm)  -  Tap to Track", rssiToDist(d.rssi), d.rssi);
        lv_obj_t *s = makeLabel(row, sub, fontCaption(), alert ? COL_AMBER : COL_MUTED);
        lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    }
}

void refreshBleUi(lv_timer_t *)
{
    if (!s_pan_radar) return;
    auto devs = BleRadar::instance().getDevices();
    int phn = BleRadar::instance().getPhoneCount();
    int alrt = BleRadar::instance().getTrackerCount() + BleRadar::instance().getSurveillanceCount();
    bool scanning = BleRadar::instance().isScanning();
    bool conn = BleRadar::instance().isHidConnected();
    bool adv = BleRadar::instance().isHidAdvertising();

    if (s_ble_tab == 0 && s_radar_box) {
        lv_label_set_text_fmt(s_radar_hdr, "%d Phones  -  %d Alerts", phn, alrt);
        lv_obj_set_style_text_color(s_radar_hdr, lv_color_hex(alrt > 0 ? COL_RED : COL_CYAN), LV_PART_MAIN);
        if (s_scan_btn_lbl && s_scan_btn) {
            lv_label_set_text(s_scan_btn_lbl, scanning ? "STOP" : "SCAN");
            lv_obj_set_style_border_color(s_scan_btn, lv_color_hex(scanning ? COL_RED : COL_GREEN), LV_PART_MAIN);
            lv_obj_set_style_text_color(s_scan_btn_lbl, lv_color_hex(scanning ? COL_RED : COL_GREEN), LV_PART_MAIN);
        }

        if (!s_locked_mac.empty() && s_lock_card) {
            lv_obj_remove_flag(s_lock_card, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_radar_box, LV_OBJ_FLAG_HIDDEN);
            const BleDeviceInfo *hit = nullptr;
            for (const auto &d : devs) {
                if (d.addrStr() == s_locked_mac) { hit = &d; break; }
            }
            if (hit) {
                int pct = std::clamp((static_cast<int>(hit->rssi) + 100) * 100 / 60, 4, 100);
                lv_bar_set_value(s_lock_bar, pct, LV_ANIM_OFF);
                lv_label_set_text(s_lock_title, hit->fingerprint.c_str());
                lv_label_set_text(s_lock_dist, rssiToDist(hit->rssi));
                lv_label_set_text_fmt(s_lock_meta, "%d dBm  |  %s", hit->rssi, s_locked_mac.c_str());
                if (s_geiger_on) {
                    int64_t interval_us = std::clamp<int64_t>((105 - pct) * 14000LL, 180000LL, 1400000LL);
                    int64_t now_us = esp_timer_get_time();
                    if ((now_us - s_last_geiger_us) >= interval_us) {
                        s_last_geiger_us = now_us;
                        BoardHal::instance().hapticPulseMs(pct > 70 ? 45 : 20);
                    }
                }
            } else {
                lv_bar_set_value(s_lock_bar, 0, LV_ANIM_OFF);
                lv_label_set_text(s_lock_dist, "...");
                lv_label_set_text_fmt(s_lock_meta, "Searching %s", s_locked_mac.c_str());
            }
        } else {
            if (s_lock_card) lv_obj_add_flag(s_lock_card, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_radar_box, LV_OBJ_FLAG_HIDDEN);

            if (!isUserTouchingOrScrolling(s_radar_box)) {
                std::vector<BleDeviceInfo> filtered;
                filtered.reserve(devs.size());
                for (const auto &d : devs) {
                    if (s_filter_mode == 1 && !d.is_phone) continue;
                    if (s_filter_mode == 2 && !d.is_tracker && !d.is_surveillance) continue;
                    filtered.push_back(d);
                }
                size_t h = filtered.size() * 131 + static_cast<size_t>(s_filter_mode) * 17;
                for (size_t i = 0; i < filtered.size() && i < 6; ++i) {
                    h ^= static_cast<size_t>(filtered[i].rssi + 128) * (i + 7) + filtered[i].seen_count;
                }
                if (h != s_last_list_hash) {
                    s_last_list_hash = h;
                    rebuildRadarRows(filtered);
                }
            }
        }
    }

    const char *hstr = conn ? "BT Paired & Ready" : (adv ? "Pair 'CIPHER-WATCH' in BT" : "Tap [PAIR] -> Phone BT");
    uint32_t hcol = conn ? COL_GREEN : (adv ? COL_CYAN : COL_AMBER);
    if (s_hid_status) {
        lv_label_set_text(s_hid_status, hstr);
        lv_obj_set_style_text_color(s_hid_status, lv_color_hex(hcol), LV_PART_MAIN);
    }
    if (s_pad_status) {
        lv_label_set_text(s_pad_status, hstr);
        lv_obj_set_style_text_color(s_pad_status, lv_color_hex(hcol), LV_PART_MAIN);
    }
}

void onExitBle()
{
    BleRadar::instance().setContinuousScan(false);
    s_pan_radar = s_pan_hid = s_pan_pad = nullptr;
    for (auto &b : s_tab_btns) b = nullptr;
    for (auto &b : s_flt_btns) b = nullptr;
    s_radar_hdr = s_scan_btn = s_scan_btn_lbl = s_radar_box = nullptr;
    s_lock_card = s_lock_title = s_lock_dist = s_lock_meta = s_lock_bar = s_geiger_lbl = nullptr;
    s_hid_status = s_pad_status = nullptr;
    s_pad_tracking = false;
    s_geiger_on = false;
    s_last_list_hash = 0;
}

} // namespace

AppScreen buildBleRadarApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(root, 6, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // 3 Top Tabs (46px tall, 18px text)
    s_tab_btns[0] = makeButton(root, "RADAR", 122, 46, COL_CYAN, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[0], 0, 0);
    lv_obj_add_event_cb(s_tab_btns[0], onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    s_tab_btns[1] = makeButton(root, "REMOTE", 126, 46, COL_GREEN, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[1], 128, 0);
    lv_obj_add_event_cb(s_tab_btns[1], onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    s_tab_btns[2] = makeButton(root, "MOUSE", 122, 46, COL_AMBER, COL_CARD, fontBody());
    lv_obj_set_pos(s_tab_btns[2], 260, 0);
    lv_obj_add_event_cb(s_tab_btns[2], onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    // === PANEL 0: PHONE & SURVEILLANCE RADAR ===
    s_pan_radar = lv_obj_create(root);
    lv_obj_set_size(s_pan_radar, CONTENT_W, BODY_H - 60);
    lv_obj_set_pos(s_pan_radar, 0, 52);
    lv_obj_set_style_bg_opa(s_pan_radar, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_radar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_radar, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_radar, LV_OBJ_FLAG_SCROLLABLE);

    s_radar_hdr = makeLabel(s_pan_radar, "0 Phones  -  0 Alerts", fontBody(), COL_CYAN);
    lv_obj_set_pos(s_radar_hdr, 2, 10);

    s_scan_btn = lv_button_create(s_pan_radar);
    lv_obj_set_size(s_scan_btn, 98, 40);
    lv_obj_align(s_scan_btn, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(s_scan_btn, lv_color_hex(0x0A2418), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_scan_btn, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_scan_btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_scan_btn, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(s_scan_btn, onBleScanToggle, LV_EVENT_CLICKED, nullptr);
    s_scan_btn_lbl = makeLabel(s_scan_btn, "SCAN", fontBody(), COL_GREEN);
    lv_obj_center(s_scan_btn_lbl);

    // 3 Filter Pills (40px tall, 16px text)
    s_flt_btns[0] = makeButton(s_pan_radar, "ALL", 122, 40, COL_AMBER, COL_CARD, fontCaption());
    lv_obj_set_pos(s_flt_btns[0], 0, 46);
    lv_obj_add_event_cb(s_flt_btns[0], onFilterClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    s_flt_btns[1] = makeButton(s_pan_radar, "PHONES", 126, 40, COL_CYAN, COL_CARD, fontCaption());
    lv_obj_set_pos(s_flt_btns[1], 128, 46);
    lv_obj_add_event_cb(s_flt_btns[1], onFilterClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    s_flt_btns[2] = makeButton(s_pan_radar, "ALERTS", 122, 40, COL_RED, COL_CARD, fontCaption());
    lv_obj_set_pos(s_flt_btns[2], 260, 46);
    lv_obj_add_event_cb(s_flt_btns[2], onFilterClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    s_radar_box = lv_obj_create(s_pan_radar);
    lv_obj_set_size(s_radar_box, CONTENT_W, BODY_H - 154);
    lv_obj_set_pos(s_radar_box, 0, 92);
    lv_obj_set_style_bg_color(s_radar_box, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_radar_box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(s_radar_box, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_radar_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_radar_box, 26, LV_PART_MAIN);
    lv_obj_set_style_pad_row(s_radar_box, 8, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_radar_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_radar_box, LV_DIR_VER);

    // Target Proximity Lock Card (big 36px distance + Vibe Finder)
    s_lock_card = makeCard(s_pan_radar, CONTENT_W, BODY_H - 154, COL_CYAN);
    lv_obj_set_pos(s_lock_card, 0, 92);
    lv_obj_add_flag(s_lock_card, LV_OBJ_FLAG_HIDDEN);

    s_lock_title = makeLabel(s_lock_card, "TARGET LOCKED", fontTitle(), COL_CYAN);
    lv_obj_align(s_lock_title, LV_ALIGN_TOP_MID, 0, 0);

    s_lock_dist = makeLabel(s_lock_card, "~5 ft", fontHeroSm(), COL_GREEN);
    lv_obj_align(s_lock_dist, LV_ALIGN_TOP_MID, 0, 32);

    s_lock_meta = makeLabel(s_lock_card, "-60 dBm", fontCaption(), COL_MUTED);
    lv_obj_align(s_lock_meta, LV_ALIGN_TOP_MID, 0, 78);

    s_lock_bar = lv_bar_create(s_lock_card);
    lv_obj_set_size(s_lock_bar, CONTENT_W - 36, 20);
    lv_obj_align(s_lock_bar, LV_ALIGN_TOP_MID, 0, 108);
    lv_bar_set_range(s_lock_bar, 0, 100);
    lv_obj_set_style_bg_color(s_lock_bar, lv_color_hex(0x142030), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_lock_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_lock_bar, 8, LV_PART_MAIN);

    lv_obj_t *b_geig = lv_button_create(s_lock_card);
    lv_obj_set_size(b_geig, 164, 52);
    lv_obj_align(b_geig, LV_ALIGN_BOTTOM_LEFT, 4, 0);
    lv_obj_set_style_bg_color(b_geig, lv_color_hex(0x0A2418), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_geig, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_geig, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(b_geig, 12, LV_PART_MAIN);
    lv_obj_add_event_cb(b_geig, onToggleGeiger, LV_EVENT_CLICKED, nullptr);
    s_geiger_lbl = makeLabel(b_geig, "VIBE: OFF", fontBody(), COL_GREEN);
    lv_obj_center(s_geiger_lbl);

    lv_obj_t *b_unlk = makeButton(s_lock_card, "BACK", 164, 52, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_align(b_unlk, LV_ALIGN_BOTTOM_RIGHT, -4, 0);
    lv_obj_add_event_cb(b_unlk, onUnlockTarget, LV_EVENT_CLICKED, nullptr);

    // === PANEL 1: CAMERA SHUTTER + MEDIA REMOTE + MACROS ===
    s_pan_hid = lv_obj_create(root);
    lv_obj_set_size(s_pan_hid, CONTENT_W, BODY_H - 60);
    lv_obj_set_pos(s_pan_hid, 0, 52);
    lv_obj_set_style_bg_opa(s_pan_hid, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_hid, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_hid, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_pan_hid, 28, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_pan_hid, LV_DIR_VER);

    s_hid_status = makeLabel(s_pan_hid, "Tap [PAIR] -> Phone BT", fontCaption(), COL_AMBER);
    lv_obj_set_pos(s_hid_status, 2, 10);

    lv_obj_t *b_pair = makeButton(s_pan_hid, "PAIR", 98, 40, COL_CYAN, 0x0A2230, fontBody());
    lv_obj_align(b_pair, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_pair, onHidAdvToggle, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_cam = makeButton(s_pan_hid, "SNAP PHOTO (CAMERA)", CONTENT_W, 62, COL_GREEN, 0x0A281A, fontBtn());
    lv_obj_set_pos(b_cam, 0, 48);
    lv_obj_add_event_cb(b_cam, onCameraSnap, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *m_prev = makeButton(s_pan_hid, "PREV", 122, 52, COL_CYAN, COL_CARD_ALT, fontBody());
    lv_obj_set_pos(m_prev, 0, 118);
    lv_obj_add_event_cb(m_prev, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_PREV"));

    lv_obj_t *m_play = makeButton(s_pan_hid, "PLAY", 126, 52, COL_PURPLE, 0x1A102E, fontBody());
    lv_obj_set_pos(m_play, 128, 118);
    lv_obj_add_event_cb(m_play, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_PLAY"));

    lv_obj_t *m_next = makeButton(s_pan_hid, "NEXT", 122, 52, COL_CYAN, COL_CARD_ALT, fontBody());
    lv_obj_set_pos(m_next, 260, 118);
    lv_obj_add_event_cb(m_next, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_NEXT"));

    lv_obj_t *m_vdn = makeButton(s_pan_hid, "VOL -", 122, 48, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_set_pos(m_vdn, 0, 178);
    lv_obj_add_event_cb(m_vdn, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_VOL_DN"));

    lv_obj_t *m_mute = makeButton(s_pan_hid, "MUTE", 126, 48, COL_RED, COL_CARD_ALT, fontBody());
    lv_obj_set_pos(m_mute, 128, 178);
    lv_obj_add_event_cb(m_mute, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_MUTE"));

    lv_obj_t *m_vup = makeButton(s_pan_hid, "VOL +", 122, 48, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_set_pos(m_vup, 260, 178);
    lv_obj_add_event_cb(m_vup, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_VOL_UP"));

    auto cfg = ConfigStore::instance().get();
    for (size_t i = 0; i < cfg.ble_macros.size(); ++i) {
        int col = static_cast<int>(i % 2);
        int row = static_cast<int>(i / 2);
        lv_obj_t *mb = makeButton(s_pan_hid, cfg.ble_macros[i].name.c_str(), 185, 52,
                                  (col == 0) ? COL_CYAN : COL_GREEN, COL_CARD, fontCaption());
        lv_obj_set_pos(mb, col * 197, 236 + row * 60);
        lv_obj_add_event_cb(mb, onMacroFire, LV_EVENT_CLICKED, reinterpret_cast<void *>(i));
    }

    // === PANEL 2: WIRELESS TOUCHPAD / MOUSE ===
    s_pan_pad = lv_obj_create(root);
    lv_obj_set_size(s_pan_pad, CONTENT_W, BODY_H - 60);
    lv_obj_set_pos(s_pan_pad, 0, 52);
    lv_obj_set_style_bg_opa(s_pan_pad, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_pad, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_pad, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_pad, LV_OBJ_FLAG_SCROLLABLE);

    s_pad_status = makeLabel(s_pan_pad, "Tap [PAIR] -> Phone BT", fontCaption(), COL_AMBER);
    lv_obj_set_pos(s_pad_status, 2, 10);

    lv_obj_t *b_pair2 = makeButton(s_pan_pad, "PAIR", 98, 40, COL_CYAN, 0x0A2230, fontBody());
    lv_obj_align(b_pair2, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_pair2, onHidAdvToggle, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *pad = lv_obj_create(s_pan_pad);
    lv_obj_set_size(pad, CONTENT_W, 218);
    lv_obj_set_pos(pad, 0, 46);
    lv_obj_set_style_bg_color(pad, lv_color_hex(0x070D17), LV_PART_MAIN);
    lv_obj_set_style_border_color(pad, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(pad, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(pad, 14, LV_PART_MAIN);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pad, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(pad, onTrackpadEvent, LV_EVENT_ALL, nullptr);

    lv_obj_t *plbl = makeLabel(pad, "WIRELESS TRACKPAD\nDrag finger to move cursor", fontBody(), COL_MUTED);
    lv_obj_set_style_text_align(plbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_center(plbl);

    lv_obj_t *b_lclk = makeButton(s_pan_pad, "LEFT", 112, 54, COL_GREEN, 0x0A2418, fontBody());
    lv_obj_align(b_lclk, LV_ALIGN_BOTTOM_LEFT, 10, 0);
    lv_obj_add_event_cb(b_lclk, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_rclk = makeButton(s_pan_pad, "RIGHT", 112, 54, COL_AMBER, COL_CARD_ALT, fontBody());
    lv_obj_align(b_rclk, LV_ALIGN_BOTTOM_LEFT, 130, 0);
    lv_obj_add_event_cb(b_rclk, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    lv_obj_t *b_sup = makeButton(s_pan_pad, "UP", 60, 54, COL_CYAN, COL_CARD_ALT, fontCaption());
    lv_obj_align(b_sup, LV_ALIGN_BOTTOM_RIGHT, -74, 0);
    lv_obj_add_event_cb(b_sup, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(3));

    lv_obj_t *b_sdn = makeButton(s_pan_pad, "DN", 60, 54, COL_CYAN, COL_CARD_ALT, fontCaption());
    lv_obj_align(b_sdn, LV_ALIGN_BOTTOM_RIGHT, -10, 0);
    lv_obj_add_event_cb(b_sdn, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(4));

    updateFilterPills();
    setBleTab(0);
    BleRadar::instance().startScan();
    refreshBleUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshBleUi, 500, nullptr);
    return {root, tmr, onExitBle};
}

} // namespace cipher::ui
