#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"
#include "services/ble_radar.hpp"
#include "services/recon_pipe.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_btn_obs = nullptr;
lv_obj_t *s_btn_act = nullptr;
lv_obj_t *s_btn_alrt = nullptr;
lv_obj_t *s_pipe_lbl = nullptr;

lv_obj_t *s_btn_gest = nullptr;
lv_obj_t *s_btn_mic = nullptr;
lv_obj_t *s_btn_lpwr = nullptr;

lv_obj_t *s_intel_card = nullptr;
lv_obj_t *s_intel_lbl = nullptr;
lv_obj_t *s_exec_btn = nullptr;
lv_obj_t *s_exec_lbl = nullptr;

lv_obj_t *s_feed_box = nullptr;

uint32_t s_last_evt_count = UINT32_MAX;
int64_t s_last_intel_ms = -1;
bool s_last_intel_exec = false;
bool s_last_intel_active = false;

uint32_t colorForType(ReconEventType t)
{
    switch (t) {
        case ReconEventType::WifiBeacon: return COL_GREEN;
        case ReconEventType::WifiProbe:  return COL_AMBER;
        case ReconEventType::BleApple:   return COL_PURPLE;
        case ReconEventType::BleFindMy:  return COL_RED;
        case ReconEventType::CellLte:    return COL_CYAN;
        case ReconEventType::Cell5g:     return COL_CYAN;
        case ReconEventType::Gesture:    return COL_AMBER;
        case ReconEventType::Keyword:    return COL_PURPLE;
    }
    return COL_CYAN;
}

const char *shortTag(ReconEventType t)
{
    switch (t) {
        case ReconEventType::WifiBeacon: return "WIFI";
        case ReconEventType::WifiProbe:  return "PROBE";
        case ReconEventType::BleApple:   return "APPLE";
        case ReconEventType::BleFindMy:  return "FINDMY";
        case ReconEventType::CellLte:    return "LTE";
        case ReconEventType::Cell5g:     return "5G";
        case ReconEventType::Gesture:    return "GEST";
        case ReconEventType::Keyword:    return "VOICE";
    }
    return "EVT";
}

void updateModeButtons(ReconMode m)
{
    if (s_btn_obs)  setTabActive(s_btn_obs,  m == ReconMode::Observe, COL_CYAN);
    if (s_btn_act)  setTabActive(s_btn_act,  m == ReconMode::Active,  COL_GREEN);
    if (s_btn_alrt) setTabActive(s_btn_alrt, m == ReconMode::Alert,   COL_RED);
}

void updateFeatureToggles()
{
    if (s_btn_gest) setTabActive(s_btn_gest, BoardHal::instance().isReconGesturesEnabled(), COL_AMBER);
    if (s_btn_mic)  setTabActive(s_btn_mic,  AudioEngine::instance().isKeywordSpotterEnabled(), COL_PURPLE);
    if (s_btn_lpwr) setTabActive(s_btn_lpwr, BoardHal::instance().isLowPowerRecon(), COL_GREEN);
}

void onModeClick(lv_event_t *e)
{
    if (UiManager::instance().isNavGuarded()) return;
    auto m = static_cast<ReconMode>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    ReconPipe::instance().setMode(m);
    updateModeButtons(m);

    if (m == ReconMode::Active || m == ReconMode::Alert) {
        if (!BleRadar::instance().isScanning()) {
            BleRadar::instance().startScan();
        }
        UiManager::instance().showToast(
            m == ReconMode::Alert ? "ALERT: buzz + intel" : "ACTIVE: live scanning",
            m == ReconMode::Alert ? COL_RED : COL_GREEN);
    } else {
        UiManager::instance().showToast("OBSERVE: quiet mode", COL_CYAN);
    }
}

void onGestToggle(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    bool next = !BoardHal::instance().isReconGesturesEnabled();
    BoardHal::instance().setReconGesturesEnabled(next);
    updateFeatureToggles();
    UiManager::instance().showToast(
        next ? "Gestures ON: Fist/Circle/Shake" : "Recon gestures OFF",
        next ? COL_AMBER : COL_MUTED);
}

void onMicWakeToggle(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    bool next = !AudioEngine::instance().isKeywordSpotterEnabled();
    AudioEngine::instance().setKeywordSpotterEnabled(next);
    updateFeatureToggles();
    UiManager::instance().showToast(
        next ? "Mic Wake ON (zero rec)" : "Mic Wake OFF",
        next ? COL_PURPLE : COL_MUTED);
}

void onLowPwrToggle(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    bool next = !BoardHal::instance().isLowPowerRecon();
    BoardHal::instance().setLowPowerRecon(next);
    updateFeatureToggles();
    UiManager::instance().showToast(
        next ? "Low-Power Duty Cycle ON" : "Full-Power Continuous",
        next ? COL_GREEN : COL_MUTED);
}

void onTest5Click(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::DoubleClick);
    ReconPipe::instance().emitDemoBurst();
    UiManager::instance().showToast("Queued 5 test events!", COL_GREEN);
}

void onClearClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    ReconPipe::instance().clearRecentEvents();
    s_last_evt_count = UINT32_MAX;
    UiManager::instance().showToast("Feed cleared", COL_MUTED);
}

void onExecIntelClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    if (ReconPipe::instance().triggerPhoneExecute()) {
        UiManager::instance().showToast("Sent EXEC to phone!", COL_GREEN);
    }
}

void onDismissIntelClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    ReconPipe::instance().dismissPhoneIntel();
}

void rebuildFeedList()
{
    if (!s_feed_box) return;
    lv_obj_clean(s_feed_box);

    auto evs = ReconPipe::instance().getRecentEvents();
    if (evs.empty()) {
        lv_obj_t *empty = makeLabel(
            s_feed_box,
            "PIPE READY (BLE + TCP :8787)\n\n"
            "- [TEST 5] proves the full watch <-> phone pipe.\n"
            "- [GEST] Fist=Observe, Circle=Active, Shake=Alert.\n"
            "- [MIC] Wake-word trigger (zero recording).\n"
            "- [LPWR] Modem-sleep + 30s duty scan.",
            fontCaption(), COL_MUTED);
        lv_obj_set_width(empty, CONTENT_W - 20);
        lv_label_set_long_mode(empty, LV_LABEL_LONG_WRAP);
        return;
    }

    int y = 0;
    for (size_t i = 0; i < evs.size() && i < 16; ++i) {
        const auto &ev = evs[i];
        uint32_t col = colorForType(ev.type);

        lv_obj_t *row = lv_obj_create(s_feed_box);
        lv_obj_set_size(row, CONTENT_W - 8, 66);
        lv_obj_set_pos(row, 0, y);
        lv_obj_set_style_bg_color(row, lv_color_hex(COL_CARD), LV_PART_MAIN);
        lv_obj_set_style_border_color(row, lv_color_hex(col), LV_PART_MAIN);
        lv_obj_set_style_border_width(row, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(row, 10, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(row, 10, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(row, 6, LV_PART_MAIN);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        char top_line[64];
        std::snprintf(top_line, sizeof(top_line), "[%s] %ddBm  %d%%  #%.6s",
                      shortTag(ev.type), ev.rssi,
                      static_cast<int>(ev.confidence * 100.0f + 0.5f),
                      ev.hash.c_str());
        lv_obj_t *l1 = makeLabel(row, top_line, fontCaption(), col);
        lv_obj_align(l1, LV_ALIGN_TOP_LEFT, 0, 0);

        lv_obj_t *l2 = makeLabel(row, ev.summary.c_str(), fontCaption(), COL_TEXT);
        lv_obj_set_width(l2, CONTENT_W - 30);
        lv_label_set_long_mode(l2, LV_LABEL_LONG_DOT);
        lv_obj_align(l2, LV_ALIGN_BOTTOM_LEFT, 0, 0);

        y += 72;
    }
}

void refreshReconUi(lv_timer_t *)
{
    if (!s_pipe_lbl || !s_feed_box) return;

    auto st = ReconPipe::instance().getStats();
    updateModeButtons(st.mode);
    updateFeatureToggles();

    char pbuf[64];
    std::snprintf(pbuf, sizeof(pbuf), "%s · TCP:%d · %lu",
                  st.ble_subscribed ? "BLE ON" : "BLE --",
                  st.tcp_clients,
                  static_cast<unsigned long>(st.total_events));
    lv_label_set_text(s_pipe_lbl, pbuf);
    lv_obj_set_style_text_color(s_pipe_lbl,
                                lv_color_hex((st.ble_subscribed || st.tcp_clients > 0) ? COL_GREEN : COL_MUTED),
                                LV_PART_MAIN);

    auto intel = ReconPipe::instance().getPhoneIntel();
    if (intel.active != s_last_intel_active ||
        intel.received_ms != s_last_intel_ms ||
        intel.executed != s_last_intel_exec) {
        s_last_intel_active = intel.active;
        s_last_intel_ms = intel.received_ms;
        s_last_intel_exec = intel.executed;

        if (intel.active && s_intel_card) {
            lv_obj_remove_flag(s_intel_card, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_intel_lbl, intel.line.c_str());
            if (intel.executed) {
                lv_label_set_text(s_exec_lbl, "SENT OK");
                lv_obj_set_style_border_color(s_exec_btn, lv_color_hex(COL_GREEN), LV_PART_MAIN);
            } else {
                lv_label_set_text(s_exec_lbl, intel.btn_label.c_str());
                lv_obj_set_style_border_color(s_exec_btn, lv_color_hex(COL_AMBER), LV_PART_MAIN);
            }
            lv_obj_set_pos(s_feed_box, 0, 266);
            lv_obj_set_size(s_feed_box, CONTENT_W, BODY_H - 274);
        } else if (s_intel_card) {
            lv_obj_add_flag(s_intel_card, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_feed_box, 0, 160);
            lv_obj_set_size(s_feed_box, CONTENT_W, BODY_H - 168);
        }
    }

    if (st.total_events != s_last_evt_count && !isUserTouchingOrScrolling(s_feed_box)) {
        s_last_evt_count = st.total_events;
        rebuildFeedList();
    }
}

void onReconExit()
{
    s_btn_obs = s_btn_act = s_btn_alrt = nullptr;
    s_btn_gest = s_btn_mic = s_btn_lpwr = nullptr;
    s_pipe_lbl = nullptr;
    s_intel_card = s_intel_lbl = s_exec_btn = s_exec_lbl = nullptr;
    s_feed_box = nullptr;
}

} // namespace

AppScreen buildReconFeedApp(lv_obj_t *parent)
{
    s_last_evt_count = UINT32_MAX;
    s_last_intel_ms = -1;
    s_last_intel_active = false;
    s_last_intel_exec = false;

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_top(root, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(root, 4, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // Row 1: 3-Mode Bar (OBSERVE | ACTIVE | ALERT)
    constexpr int MW = 122;
    s_btn_obs = makeButton(root, "OBSERVE", MW, 44, COL_CYAN, 0x0B1E28, fontCaption());
    lv_obj_set_pos(s_btn_obs, 0, 0);
    lv_obj_add_event_cb(s_btn_obs, onModeClick, LV_EVENT_CLICKED,
                        reinterpret_cast<void *>(static_cast<intptr_t>(ReconMode::Observe)));

    s_btn_act = makeButton(root, "ACTIVE", MW, 44, COL_GREEN, 0x0A2218, fontCaption());
    lv_obj_set_pos(s_btn_act, MW + 8, 0);
    lv_obj_add_event_cb(s_btn_act, onModeClick, LV_EVENT_CLICKED,
                        reinterpret_cast<void *>(static_cast<intptr_t>(ReconMode::Active)));

    s_btn_alrt = makeButton(root, "ALERT", MW, 44, COL_RED, 0x2A0E18, fontCaption());
    lv_obj_set_pos(s_btn_alrt, (MW + 8) * 2, 0);
    lv_obj_add_event_cb(s_btn_alrt, onModeClick, LV_EVENT_CLICKED,
                        reinterpret_cast<void *>(static_cast<intptr_t>(ReconMode::Alert)));

    // Row 2: Sensor / Power Toggles (GEST | MIC WAKE | LOW PWR)
    s_btn_gest = makeButton(root, "GEST", MW, 44, COL_AMBER, 0x221908, fontCaption());
    lv_obj_set_pos(s_btn_gest, 0, 52);
    lv_obj_add_event_cb(s_btn_gest, onGestToggle, LV_EVENT_CLICKED, nullptr);

    s_btn_mic = makeButton(root, "MIC WAKE", MW, 44, COL_PURPLE, 0x190E28, fontCaption());
    lv_obj_set_pos(s_btn_mic, MW + 8, 52);
    lv_obj_add_event_cb(s_btn_mic, onMicWakeToggle, LV_EVENT_CLICKED, nullptr);

    s_btn_lpwr = makeButton(root, "LOW PWR", MW, 44, COL_GREEN, 0x0A2218, fontCaption());
    lv_obj_set_pos(s_btn_lpwr, (MW + 8) * 2, 52);
    lv_obj_add_event_cb(s_btn_lpwr, onLowPwrToggle, LV_EVENT_CLICKED, nullptr);

    // Row 3: TEST 5 + CLR + Live Pipe Status
    lv_obj_t *btn_test = makeButton(root, "TEST 5", 104, 44, COL_GREEN, 0x0A261A, fontCaption());
    lv_obj_set_pos(btn_test, 0, 104);
    lv_obj_add_event_cb(btn_test, onTest5Click, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_clr = makeButton(root, "CLR", 66, 44, COL_MUTED, COL_CARD_ALT, fontCaption());
    lv_obj_set_pos(btn_clr, 112, 104);
    lv_obj_add_event_cb(btn_clr, onClearClick, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *stat_pill = makeCard(root, CONTENT_W - 186, 44, COL_BORDER);
    lv_obj_set_pos(stat_pill, 186, 104);
    lv_obj_set_style_pad_hor(stat_pill, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(stat_pill, 4, LV_PART_MAIN);
    s_pipe_lbl = makeLabel(stat_pill, "BLE -- · TCP:0 · 0", fontCaption(), COL_MUTED);
    lv_obj_align(s_pipe_lbl, LV_ALIGN_CENTER, 0, 0);

    // Row 4: Phone Intel Action Card (shown dynamically when phone pushes INTEL:{...})
    s_intel_card = makeCard(root, CONTENT_W, 98, COL_AMBER);
    lv_obj_set_pos(s_intel_card, 0, 158);
    lv_obj_set_style_bg_color(s_intel_card, lv_color_hex(0x201707), LV_PART_MAIN);
    lv_obj_add_flag(s_intel_card, LV_OBJ_FLAG_HIDDEN);

    s_intel_lbl = makeLabel(s_intel_card, "", fontCaption(), COL_TEXT);
    lv_obj_set_width(s_intel_lbl, CONTENT_W - 24);
    lv_label_set_long_mode(s_intel_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(s_intel_lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_exec_btn = makeButton(s_intel_card, "EXECUTE", CONTENT_W - 102, 44, COL_AMBER, 0x332208, fontCaption());
    lv_obj_align(s_exec_btn, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_add_event_cb(s_exec_btn, onExecIntelClick, LV_EVENT_CLICKED, nullptr);
    s_exec_lbl = lv_obj_get_child(s_exec_btn, 0);

    lv_obj_t *btn_x = makeButton(s_intel_card, "X", 64, 44, COL_RED, 0x2A0E18, fontCaption());
    lv_obj_align(btn_x, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(btn_x, onDismissIntelClick, LV_EVENT_CLICKED, nullptr);

    // Row 5: Scrollable Live Recon Event Feed
    s_feed_box = lv_obj_create(root);
    lv_obj_set_pos(s_feed_box, 0, 160);
    lv_obj_set_size(s_feed_box, CONTENT_W, BODY_H - 168);
    lv_obj_set_style_bg_opa(s_feed_box, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_feed_box, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_feed_box, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_feed_box, 20, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_feed_box, LV_DIR_VER);

    refreshReconUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshReconUi, 450, nullptr);
    return {root, tmr, onReconExit};
}

} // namespace cipher::ui
