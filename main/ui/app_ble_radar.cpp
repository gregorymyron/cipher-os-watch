#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

int s_ble_tab = 0; // 0=RADAR, 1=HID DECK
lv_obj_t *s_pan_radar = nullptr;
lv_obj_t *s_pan_hid = nullptr;
lv_obj_t *s_radar_hdr = nullptr;
lv_obj_t *s_radar_list = nullptr;
lv_obj_t *s_hid_status = nullptr;

void setBleTab(int t)
{
    s_ble_tab = t;
    if (!s_pan_radar) return;
    if (t == 0) {
        lv_obj_remove_flag(s_pan_radar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_pan_hid, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_pan_radar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_pan_hid, LV_OBJ_FLAG_HIDDEN);
    }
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

void refreshBleUi(lv_timer_t *)
{
    if (!s_pan_radar) return;
    auto devs = BleRadar::instance().getDevices();
    int trk = BleRadar::instance().getTrackerCount();
    bool scanning = BleRadar::instance().isScanning();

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
    } else if (s_ble_tab == 1 && s_hid_status) {
        bool conn = BleRadar::instance().isHidConnected();
        bool adv = BleRadar::instance().isHidAdvertising();
        lv_label_set_text(s_hid_status,
                          conn ? "HID: PAIRED & READY" : (adv ? "HID: ADVERTISING 'CIPHER-WATCH'..." : "HID: IDLE (TAP PAIR)"));
        lv_obj_set_style_text_color(s_hid_status,
                                    lv_color_hex(conn ? COL_GREEN : (adv ? COL_CYAN : COL_MUTED)), LV_PART_MAIN);
    }
}

void onExitBle()
{
    s_pan_radar = s_pan_hid = s_radar_hdr = s_radar_list = s_hid_status = nullptr;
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

    lv_obj_t *t0 = makeButton(root, "BLE RADAR", 188, 38, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t0, 0, 0);
    lv_obj_add_event_cb(t0, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(0));

    lv_obj_t *t1 = makeButton(root, "HID MACRO DECK", 188, 38, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(t1, 202, 0);
    lv_obj_add_event_cb(t1, onBleTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(1));

    // Panel 0: Radar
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

    // Panel 1: BLE HID Wireless Keyboard Macro Deck
    s_pan_hid = lv_obj_create(root);
    lv_obj_set_size(s_pan_hid, SCREEN_W - 20, BODY_H - 64);
    lv_obj_set_pos(s_pan_hid, 0, 46);
    lv_obj_set_style_bg_opa(s_pan_hid, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pan_hid, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pan_hid, 0, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_pan_hid, LV_DIR_VER);

    s_hid_status = makeLabel(s_pan_hid, "HID: IDLE", &lv_font_montserrat_14, COL_MUTED);
    lv_obj_set_pos(s_hid_status, 2, 10);

    lv_obj_t *b_pair = makeButton(s_pan_hid, "PAIR / ADV", 122, 38, COL_CYAN, 0x0A2230, &lv_font_montserrat_14);
    lv_obj_align(b_pair, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_pair, onHidAdvToggle, LV_EVENT_CLICKED, nullptr);

    auto cfg = ConfigStore::instance().get();
    for (size_t i = 0; i < cfg.ble_macros.size(); ++i) {
        int col = static_cast<int>(i % 2);
        int row = static_cast<int>(i / 2);
        lv_obj_t *mb = makeButton(s_pan_hid, cfg.ble_macros[i].name.c_str(), 188, 66,
                                  (col == 0) ? COL_CYAN : COL_GREEN, COL_CARD, &lv_font_montserrat_16);
        lv_obj_set_pos(mb, col * 202, 52 + row * 78);
        lv_obj_add_event_cb(mb, onMacroFire, LV_EVENT_CLICKED, reinterpret_cast<void *>(i));
    }

    setBleTab(0);
    BleRadar::instance().startScan();
    refreshBleUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshBleUi, 500, nullptr);
    return {root, tmr, onExitBle};
}

} // namespace cipher::ui
