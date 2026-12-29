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

int s_ble_tab = 0; // 0=CELL/RF RECON, 1=CAM/REMOTE, 2=TRACKPAD
int s_filter_mode = 0; // 0=ALL, 1=PHONES, 2=ALERTS (Trackers/Cams/Flippers)
lv_obj_t *s_pan_radar = nullptr;
lv_obj_t *s_pan_hid = nullptr;
lv_obj_t *s_pan_pad = nullptr;
lv_obj_t *s_radar_hdr = nullptr;
lv_obj_t *s_radar_box = nullptr;
lv_obj_t *s_lock_card = nullptr;
lv_obj_t *s_lock_lbl = nullptr;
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
    if (rssi >= -48) return "~2ft";
    if (rssi >= -58) return "~5ft";
    if (rssi >= -68) return "~12ft";
    if (rssi >= -78) return "~25ft";
    if (rssi >= -88) return "~45ft";
    return ">60ft";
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
    const char *names[] = {"Filter: ALL BLE", "Filter: PHONES ONLY", "Filter: ALERTS & CAMS"};
    UiManager::instance().showToast(names[s_filter_mode % 3], COL_AMBER);
}

void onBleScanToggle(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    if (BleRadar::instance().isScanning()) BleRadar::instance().stopScan();
    else BleRadar::instance().startScan();
}

void onBleClear(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    s_locked_mac.clear();
    s_geiger_on = false;
    s_last_list_hash = 0;
    BleRadar::instance().clearDevices();
}

void onDevRowClick(lv_event_t *e)
{
    size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx >= s_shown_devs.size()) return;
    s_locked_mac = s_shown_devs[idx].addrStr();
    BoardHal::instance().haptic(HapticPattern::DoubleClick);
    if (!BleRadar::instance().isScanning()) {
        BleRadar::instance().startScan();
    }
    UiManager::instance().showToast("TRACKING: " + s_shown_devs[idx].fingerprint, COL_CYAN);
}

void onUnlockTarget(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    s_locked_mac.clear();
    s_geiger_on = false;
}

void onToggleGeiger(lv_event_t *)
{
    s_geiger_on = !s_geiger_on;
    BoardHal::instance().haptic(HapticPattern::Click);
    if (s_geiger_lbl) {
        lv_label_set_text(s_geiger_lbl, s_geiger_on ? "PING: ON" : "PING: OFF");
    }
}

void onHidAdvToggle(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    bool cur = BleRadar::instance().isHidAdvertising();
    BleRadar::instance().setHidAdvertising(!cur);
    if (!cur) {
        UiManager::instance().showToast("Pair 'CIPHER-WATCH' in BT settings", COL_CYAN);
    }
}

void onCameraSnap(lv_event_t *)
{
    if (!BleRadar::instance().isHidConnected()) {
        UiManager::instance().showToast("Tap PAIR first & connect phone BT!", COL_AMBER);
        return;
    }
    BoardHal::instance().haptic(HapticPattern::Success);
    BleRadar::instance().sendCameraShutter();
    UiManager::instance().showToast("SNAP! Photo triggered", COL_GREEN);
}

void onMediaKey(lv_event_t *e)
{
    const char *key = static_cast<const char *>(lv_event_get_user_data(e));
    if (!BleRadar::instance().isHidConnected()) {
        UiManager::instance().showToast("Pair 'CIPHER-WATCH' via BT first!", COL_AMBER);
        return;
    }
    BoardHal::instance().haptic(HapticPattern::Click);
    BleRadar::instance().sendKeyCombo(key);
}

void onMacroFire(lv_event_t *e)
{
    size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    auto cfg = ConfigStore::instance().get();
    if (idx < cfg.ble_macros.size()) {
        if (!BleRadar::instance().isHidConnected()) {
            UiManager::instance().showToast("Pair 'CIPHER-WATCH' via BT first!", COL_AMBER);
            return;
        }
        BoardHal::instance().haptic(HapticPattern::Click);
        BleRadar::instance().runMacro(cfg.ble_macros[idx].type, cfg.ble_macros[idx].payload);
        UiManager::instance().showToast("SENT: " + cfg.ble_macros[idx].name, COL_GREEN);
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
            int8_t cx = static_cast<int8_t>(std::clamp(dx, -60, 60));
            int8_t cy = static_cast<int8_t>(std::clamp(dy, -60, 60));
            BleRadar::instance().sendMouseMove(cx, cy, 0, 0);
        }
    } else if (code == LV_EVENT_RELEASED) {
        s_pad_tracking = false;
    }
}

void onMouseBtn(lv_event_t *e)
{
    int which = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (!BleRadar::instance().isHidConnected()) {
        UiManager::instance().showToast("Pair 'CIPHER-WATCH' via BT first!", COL_AMBER);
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
                              ? "No phones spotted yet.\nTap [SCAN] to detect nearby iPhones, Galaxies & Androids."
                              : (s_filter_mode == 2)
                                    ? "No AirTags, Flock ALPR, Axon Cams, Meta Glasses or Flippers spotted."
                                    : "Tap [SCAN] to sweep phones, AirTags, Flock/Axon cams & BLE gear.\nTap any hit to LOCK ON with proximity radar!";
        lv_obj_t *l = makeLabel(s_radar_box, msg, &lv_font_montserrat_14, COL_MUTED);
        lv_obj_set_width(l, SCREEN_W - 44);
        return;
    }

    for (size_t i = 0; i < filtered.size() && i < 20; ++i) {
        const auto &d = filtered[i];
        size_t idx = s_shown_devs.size();
        s_shown_devs.push_back(d);

        const char *tag = d.is_surveillance ? "[CAM] " : (d.is_tracker ? "[TRK] " : (d.is_phone ? "[PHN] " : ""));
        uint32_t col = d.is_surveillance ? COL_RED : (d.is_tracker ? COL_RED : (d.is_phone ? COL_CYAN : COL_AMBER));
        uint32_t bg = (d.is_surveillance || d.is_tracker) ? 0x260A14 : (d.is_phone ? 0x091A26 : COL_CARD_ALT);

        std::string extra = !d.name.empty() ? d.name : (!d.detail.empty() ? d.detail : d.addrStr().substr(9));
        char line[96];
        std::snprintf(line, sizeof(line), "%s%s (%s)  %ddB %s",
                      tag, d.fingerprint.c_str(), extra.c_str(), d.rssi, rssiToDist(d.rssi));

        lv_obj_t *row = makeButton(s_radar_box, line, SCREEN_W - 42, 42, col, bg, &lv_font_montserrat_12);
        lv_obj_add_event_cb(row, onDevRowClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(idx));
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
        lv_label_set_text_fmt(s_radar_hdr, "%s PHN:%d ALT:%d (%zu)",
                              scanning ? "SCAN" : "IDLE", phn, alrt, devs.size());
        lv_obj_set_style_text_color(s_radar_hdr, lv_color_hex(alrt > 0 ? COL_RED : COL_CYAN), LV_PART_MAIN);

        // Proximity Lock Card if user tapped a target phone/AirTag/camera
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
                lv_label_set_text_fmt(s_lock_lbl,
                                      "TARGET LOCKED: %s\n"
                                      "NAME: %s\n"
                                      "MAC:  %s\n"
                                      "SIG:  %d dBm  (%s)  HITS:%lu",
                                      hit->fingerprint.c_str(),
                                      hit->name.empty() ? (hit->detail.empty() ? "Private/Random" : hit->detail.c_str()) : hit->name.c_str(),
                                      s_locked_mac.c_str(),
                                      hit->rssi, rssiToDist(hit->rssi),
                                      static_cast<unsigned long>(hit->seen_count));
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
                lv_label_set_text_fmt(s_lock_lbl, "SEARCHING TARGET...\nMAC: %s", s_locked_mac.c_str());
            }
        } else {
            if (s_lock_card) lv_obj_add_flag(s_lock_card, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_radar_box, LV_OBJ_FLAG_HIDDEN);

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

    const char *hstr = conn ? "BT PAIRED & READY" : (adv ? "PAIRING: 'CIPHER-WATCH'..." : "NOT PAIRED (TAP PAIR)");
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
    s_pan_radar = s_pan_hid = s_pan_pad = nullptr;
    s_radar_hdr = s_radar_box = s_lock_card = s_lock_lbl = s_lock_bar = s_geiger_lbl = nullptr;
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
    lv_obj_set_style_pad_all(root, 10, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // 3 Top Tabs
    lv_obj_t *t0 = makeButton(root, "PHONE RECON", 132, 38, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(t0, 0, 0);
    lv_obj_add_event_cb(t0, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *t1 = makeButton(root, "CAM/MEDIA", 124, 38, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(t1, 136, 0);
    lv_obj_add_event_cb(t1, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *t2 = makeButton(root, "TRACKPAD", 124, 38, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(t2, 266, 0);
    lv_obj_add_event_cb(t2, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    // === PANEL 0: CELLPHONE, TRACKER & SURVEILLANCE RECON ===
    s_pan_radar = lv_obj_create(root);
    lv_obj_set_size(s_pan_radar, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_radar, 0, 44);
    lv_obj_set_style_bg_opa(s_pan_radar, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_radar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_radar, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_radar, LV_OBJ_FLAG_SCROLLABLE);

    s_radar_hdr = makeLabel(s_pan_radar, "IDLE", &lv_font_montserrat_14, COL_CYAN);
    lv_obj_set_pos(s_radar_hdr, 2, 8);

    lv_obj_t *b_clr = makeButton(s_pan_radar, "CLR", 60, 34, COL_MUTED, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_align(b_clr, LV_ALIGN_TOP_RIGHT, -88, 0);
    lv_obj_add_event_cb(b_clr, onBleClear, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_scn = makeButton(s_pan_radar, "SCAN", 82, 34, COL_GREEN, 0x0A2418, &lv_font_montserrat_14);
    lv_obj_align(b_scn, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_scn, onBleScanToggle, LV_EVENT_CLICKED, nullptr);

    // Filter Pills: ALL | PHONES | ALERTS (Trackers/Flock/Axon/Meta)
    lv_obj_t *f0 = makeButton(s_pan_radar, "ALL", 122, 30, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(f0, 0, 38);
    lv_obj_add_event_cb(f0, onFilterClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *f1 = makeButton(s_pan_radar, "PHONES", 126, 30, COL_CYAN, 0x091A26, &lv_font_montserrat_12);
    lv_obj_set_pos(f1, 130, 38);
    lv_obj_add_event_cb(f1, onFilterClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *f2 = makeButton(s_pan_radar, "ALERTS/CAMS", 126, 30, COL_RED, 0x260A14, &lv_font_montserrat_12);
    lv_obj_set_pos(f2, 264, 38);
    lv_obj_add_event_cb(f2, onFilterClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    // Scrollable Clickable Device List
    s_radar_box = lv_obj_create(s_pan_radar);
    lv_obj_set_size(s_radar_box, SCREEN_W - 20, BODY_H - 142);
    lv_obj_set_pos(s_radar_box, 0, 74);
    lv_obj_set_style_bg_color(s_radar_box, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_radar_box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(s_radar_box, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_radar_box, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(s_radar_box, 6, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_radar_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_radar_box, LV_DIR_VER);

    // Target Proximity Lock + Haptic Geiger Card (shown when user taps a device)
    s_lock_card = makeCard(s_pan_radar, SCREEN_W - 20, BODY_H - 142, COL_CYAN);
    lv_obj_set_pos(s_lock_card, 0, 74);
    lv_obj_add_flag(s_lock_card, LV_OBJ_FLAG_HIDDEN);

    s_lock_lbl = makeLabel(s_lock_card, "TARGET LOCKED", &lv_font_montserrat_16, COL_TEXT);
    lv_obj_set_width(s_lock_lbl, SCREEN_W - 48);
    lv_obj_set_pos(s_lock_lbl, 2, 2);

    s_lock_bar = lv_bar_create(s_lock_card);
    lv_obj_set_size(s_lock_bar, SCREEN_W - 48, 22);
    lv_obj_set_pos(s_lock_bar, 2, 118);
    lv_bar_set_range(s_lock_bar, 0, 100);
    lv_obj_set_style_bg_color(s_lock_bar, lv_color_hex(0x142030), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_lock_bar, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_lock_bar, 8, LV_PART_MAIN);

    lv_obj_t *b_geig = lv_button_create(s_lock_card);
    lv_obj_set_size(b_geig, 166, 52);
    lv_obj_align(b_geig, LV_ALIGN_BOTTOM_LEFT, 0, -4);
    lv_obj_set_style_bg_color(b_geig, lv_color_hex(0x0A2418), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_geig, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_geig, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(b_geig, 10, LV_PART_MAIN);
    lv_obj_add_event_cb(b_geig, onToggleGeiger, LV_EVENT_CLICKED, nullptr);
    s_geiger_lbl = makeLabel(b_geig, "PING: OFF", &lv_font_montserrat_16, COL_GREEN);
    lv_obj_center(s_geiger_lbl);

    lv_obj_t *b_unlk = makeButton(s_lock_card, "BACK TO LIST", 166, 52, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_align(b_unlk, LV_ALIGN_BOTTOM_RIGHT, 0, -4);
    lv_obj_add_event_cb(b_unlk, onUnlockTarget, LV_EVENT_CLICKED, nullptr);

    // === PANEL 1: CAMERA SHUTTER + MEDIA REMOTE + MACROS ===
    s_pan_hid = lv_obj_create(root);
    lv_obj_set_size(s_pan_hid, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_hid, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_hid, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_hid, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_hid, 0, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_pan_hid, LV_DIR_VER);

    s_hid_status = makeLabel(s_pan_hid, "NOT PAIRED", &lv_font_montserrat_14, COL_AMBER);
    lv_obj_set_pos(s_hid_status, 2, 10);

    lv_obj_t *b_pair = makeButton(s_pan_hid, "PAIR BT", 112, 36, COL_CYAN, 0x0A2230, &lv_font_montserrat_14);
    lv_obj_align(b_pair, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_pair, onHidAdvToggle, LV_EVENT_CLICKED, nullptr);

    // Giant Wireless Camera Shutter Hero Button!
    lv_obj_t *b_cam = makeButton(s_pan_hid, "SNAP PHOTO (CAMERA SHUTTER)", SCREEN_W - 20, 68,
                                 COL_GREEN, 0x0A281A, &lv_font_montserrat_18);
    lv_obj_set_pos(b_cam, 0, 46);
    lv_obj_add_event_cb(b_cam, onCameraSnap, LV_EVENT_CLICKED, nullptr);

    // Media Transport Controls
    lv_obj_t *m_prev = makeButton(s_pan_hid, "<< PREV", 124, 52, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(m_prev, 0, 124);
    lv_obj_add_event_cb(m_prev, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_PREV"));

    lv_obj_t *m_play = makeButton(s_pan_hid, "PLAY/PAUSE", 128, 52, COL_PURPLE, 0x1A102E, &lv_font_montserrat_14);
    lv_obj_set_pos(m_play, 131, 124);
    lv_obj_add_event_cb(m_play, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_PLAY"));

    lv_obj_t *m_next = makeButton(s_pan_hid, "NEXT >>", 124, 52, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(m_next, 266, 124);
    lv_obj_add_event_cb(m_next, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_NEXT"));

    lv_obj_t *m_vdn = makeButton(s_pan_hid, "VOL -", 124, 46, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(m_vdn, 0, 184);
    lv_obj_add_event_cb(m_vdn, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_VOL_DN"));

    lv_obj_t *m_mute = makeButton(s_pan_hid, "MUTE", 128, 46, COL_RED, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(m_mute, 131, 184);
    lv_obj_add_event_cb(m_mute, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_MUTE"));

    lv_obj_t *m_vup = makeButton(s_pan_hid, "VOL +", 124, 46, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(m_vup, 266, 184);
    lv_obj_add_event_cb(m_vup, onMediaKey, LV_EVENT_CLICKED, const_cast<char *>("MEDIA_VOL_UP"));

    // Custom Macros below
    auto cfg = ConfigStore::instance().get();
    for (size_t i = 0; i < cfg.ble_macros.size(); ++i) {
        int col = static_cast<int>(i % 2);
        int row = static_cast<int>(i / 2);
        lv_obj_t *mb = makeButton(s_pan_hid, cfg.ble_macros[i].name.c_str(), 188, 52,
                                  (col == 0) ? COL_CYAN : COL_GREEN, COL_CARD, &lv_font_montserrat_14);
        lv_obj_set_pos(mb, col * 202, 244 + row * 62);
        lv_obj_add_event_cb(mb, onMacroFire, LV_EVENT_CLICKED, reinterpret_cast<void *>(i));
    }

    // === PANEL 2: WIRELESS TOUCHPAD / MOUSE ===
    s_pan_pad = lv_obj_create(root);
    lv_obj_set_size(s_pan_pad, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_pad, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_pad, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_pad, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_pad, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_pad, LV_OBJ_FLAG_SCROLLABLE);

    s_pad_status = makeLabel(s_pan_pad, "NOT PAIRED", &lv_font_montserrat_14, COL_AMBER);
    lv_obj_set_pos(s_pad_status, 2, 10);

    lv_obj_t *b_pair2 = makeButton(s_pan_pad, "PAIR BT", 112, 36, COL_CYAN, 0x0A2230, &lv_font_montserrat_14);
    lv_obj_align(b_pair2, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_pair2, onHidAdvToggle, LV_EVENT_CLICKED, nullptr);

    // Interactive Trackpad Touch Surface
    lv_obj_t *pad = lv_obj_create(s_pan_pad);
    lv_obj_set_size(pad, SCREEN_W - 20, 232);
    lv_obj_set_pos(pad, 0, 44);
    lv_obj_set_style_bg_color(pad, lv_color_hex(0x070D17), LV_PART_MAIN);
    lv_obj_set_style_border_color(pad, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(pad, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(pad, 14, LV_PART_MAIN);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pad, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(pad, onTrackpadEvent, LV_EVENT_ALL, nullptr);

    lv_obj_t *plbl = makeLabel(pad, "WIRELESS TRACKPAD\nDRAG FINGER TO MOVE CURSOR",
                               &lv_font_montserrat_16, COL_MUTED);
    lv_obj_set_style_text_align(plbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_center(plbl);
    lv_obj_clear_flag(plbl, LV_OBJ_FLAG_CLICKABLE);

    // Mouse Click & Scroll Row
    lv_obj_t *b_lclk = makeButton(s_pan_pad, "LEFT CLICK", 136, 54, COL_GREEN, 0x0A2418, &lv_font_montserrat_14);
    lv_obj_set_pos(b_lclk, 0, 286);
    lv_obj_add_event_cb(b_lclk, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *b_rclk = makeButton(s_pan_pad, "RIGHT CLICK", 136, 54, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_rclk, 144, 286);
    lv_obj_add_event_cb(b_rclk, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    lv_obj_t *b_sup = makeButton(s_pan_pad, "UP", 48, 54, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(b_sup, 288, 286);
    lv_obj_add_event_cb(b_sup, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(3));

    lv_obj_t *b_sdn = makeButton(s_pan_pad, "DN", 48, 54, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(b_sdn, 342, 286);
    lv_obj_add_event_cb(b_sdn, onMouseBtn, LV_EVENT_CLICKED, reinterpret_cast<void *>(4));

    setBleTab(0);
    BleRadar::instance().startScan();
    refreshBleUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshBleUi, 500, nullptr);
    return {root, tmr, onExitBle};
}

} // namespace cipher::ui
