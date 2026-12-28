#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

int s_ble_tab = 0; // 0=RADAR, 1=CAM/REMOTE, 2=TRACKPAD
lv_obj_t *s_pan_radar = nullptr;
lv_obj_t *s_pan_hid = nullptr;
lv_obj_t *s_pan_pad = nullptr;
lv_obj_t *s_radar_hdr = nullptr;
lv_obj_t *s_radar_list = nullptr;
lv_obj_t *s_hid_status = nullptr;
lv_obj_t *s_pad_status = nullptr;

bool s_pad_tracking = false;
int s_pad_last_x = 0;
int s_pad_last_y = 0;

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

void onBleScanToggle(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    if (BleRadar::instance().isScanning()) BleRadar::instance().stopScan();
    else BleRadar::instance().startScan();
}

void onBleClear(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BleRadar::instance().clearDevices();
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

void refreshBleUi(lv_timer_t *)
{
    if (!s_pan_radar) return;
    auto devs = BleRadar::instance().getDevices();
    int trk = BleRadar::instance().getTrackerCount();
    bool scanning = BleRadar::instance().isScanning();
    bool conn = BleRadar::instance().isHidConnected();
    bool adv = BleRadar::instance().isHidAdvertising();

    if (s_ble_tab == 0 && s_radar_list) {
        lv_label_set_text_fmt(s_radar_hdr, "%s  DEVS:%zu  TRACKERS:%d",
                              scanning ? "SCANNING" : "IDLE", devs.size(), trk);
        lv_obj_set_style_text_color(s_radar_hdr, lv_color_hex(trk > 0 ? COL_RED : COL_AMBER), LV_PART_MAIN);

        std::string txt;
        for (size_t i = 0; i < devs.size() && i < 24; ++i) {
            char line[112];
            std::snprintf(line, sizeof(line), "%s%4ddB %-13s %s\n",
                          devs[i].is_tracker ? "[!] " : "    ",
                          devs[i].rssi,
                          devs[i].fingerprint.c_str(),
                          devs[i].name.empty() ? devs[i].addrStr().c_str() : devs[i].name.c_str());
            txt += line;
        }
        if (txt.empty()) txt = "Tap [SCAN] to sweep 2.4GHz BLE devices & AirTags/Flippers.";
        lv_label_set_text(s_radar_list, txt.c_str());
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
    s_radar_hdr = s_radar_list = s_hid_status = s_pad_status = nullptr;
    s_pad_tracking = false;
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
    lv_obj_t *t0 = makeButton(root, "RADAR", 124, 38, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t0, 0, 0);
    lv_obj_add_event_cb(t0, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *t1 = makeButton(root, "CAM/MEDIA", 128, 38, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t1, 130, 0);
    lv_obj_add_event_cb(t1, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    lv_obj_t *t2 = makeButton(root, "TRACKPAD", 126, 38, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t2, 264, 0);
    lv_obj_add_event_cb(t2, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(2));

    // === PANEL 0: BLE RADAR ===
    s_pan_radar = lv_obj_create(root);
    lv_obj_set_size(s_pan_radar, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_radar, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_radar, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_radar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_radar, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_pan_radar, LV_OBJ_FLAG_SCROLLABLE);

    s_radar_hdr = makeLabel(s_pan_radar, "IDLE", &lv_font_montserrat_14, COL_AMBER);
    lv_obj_set_pos(s_radar_hdr, 2, 10);

    lv_obj_t *b_clr = makeButton(s_pan_radar, "CLR", 68, 36, COL_MUTED, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_align(b_clr, LV_ALIGN_TOP_RIGHT, -96, 0);
    lv_obj_add_event_cb(b_clr, onBleClear, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_scn = makeButton(s_pan_radar, "SCAN", 88, 36, COL_AMBER, 0x261B07, &lv_font_montserrat_14);
    lv_obj_align(b_scn, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_scn, onBleScanToggle, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *box = lv_obj_create(s_pan_radar);
    lv_obj_set_size(box, SCREEN_W - 20, BODY_H - 114);
    lv_obj_set_pos(box, 0, 44);
    lv_obj_set_style_bg_color(box, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(box, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(box, 8, LV_PART_MAIN);
    lv_obj_set_scroll_dir(box, LV_DIR_VER);

    s_radar_list = makeLabel(box, "", &lv_font_montserrat_14, COL_TEXT);
    lv_obj_set_width(s_radar_list, SCREEN_W - 42);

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
