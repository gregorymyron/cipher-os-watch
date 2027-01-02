#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <atomic>
#include <cstdio>
#include <ctime>

#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/recon_pipe.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_root_screen = nullptr;
lv_obj_t *s_status_bar = nullptr;
lv_obj_t *s_back_btn = nullptr;
lv_obj_t *s_back_lbl = nullptr;
lv_obj_t *s_title_lbl = nullptr;
lv_obj_t *s_help_btn = nullptr;
lv_obj_t *s_net_dot = nullptr;
lv_obj_t *s_batt_lbl = nullptr;
lv_obj_t *s_body = nullptr;
lv_obj_t *s_toast = nullptr;
lv_obj_t *s_toast_lbl = nullptr;
lv_timer_t *s_toast_timer = nullptr;
lv_obj_t *s_flash_overlay = nullptr;
lv_obj_t *s_help_overlay = nullptr;
lv_obj_t *s_help_title = nullptr;
lv_obj_t *s_help_body = nullptr;
lv_obj_t *s_global_intel = nullptr;
lv_obj_t *s_global_intel_lbl = nullptr;
lv_obj_t *s_global_intel_btn = nullptr;
lv_obj_t *s_global_intel_btn_lbl = nullptr;
int64_t s_global_intel_ts = -1;
bool s_global_intel_exec = false;
int s_flash_mode = 0; // 0=off, 1=white, 2=red

bool s_initialized = false;
AppId s_current_app = AppId::Watchface;
AppId s_back_target = AppId::Watchface;
AppScreen s_active = {};
int64_t s_nav_guard_until_us = 0;

// Deduplicated async app switch state (prevents LVGL 9 synchronous self-delete UAFs)
std::atomic<int> s_pending_app{-1};
std::atomic<bool> s_nav_async_queued{false};

// Thread-safe FreeRTOS button event queue (avoids cross-thread lv_async_call without lvgl_port_lock!)
QueueHandle_t s_btn_ev_q = nullptr;

void waitAllIndevsRelease()
{
    for (lv_indev_t *d = lv_indev_get_next(nullptr); d != nullptr; d = lv_indev_get_next(d)) {
        lv_indev_wait_release(d);
    }
}

const char *appTitle(AppId id)
{
    switch (id) {
        case AppId::Watchface: return "CIPHER//OS";
        case AppId::Launcher:  return "APPS";
        case AppId::AiGhost:   return "GHOST AI";
        case AppId::WifiRecon: return "WI-FI";
        case AppId::BleRadar:  return "RADAR";
        case AppId::ReconFeed: return "RECON";
        case AppId::AudioLab:  return "AUDIO";
        case AppId::ImuLab:    return "STEPS";
        case AppId::PwrSys:    return "SYSTEM";
        case AppId::FileVault: return "FILES";
        case AppId::Toolkit:   return "TOOLS";
        case AppId::Settings:  return "SETUP";
        case AppId::Arcade:    return "ARCADE";
    }
    return "CIPHER//OS";
}

struct HelpGuide {
    const char *title;
    const char *body;
};

HelpGuide helpForApp(AppId id)
{
    switch (id) {
        case AppId::Watchface:
            return {"WATCHFACE GUIDE",
                    "- Tap [FACE >] to switch between 5 watchfaces.\n"
                    "- Tap the Steps card to open Steps & Level.\n"
                    "- Swipe LEFT or tap [APPS] for all 11 tools.\n"
                    "- Side BOOT tap = Home/Apps. Hold = GHOST AI.\n"
                    "- Side PWR double-tap = White/Red Flashlight."};
        case AppId::Launcher:
            return {"ALL APPS GUIDE",
                    "- Drag the top slider to adjust AMOLED brightness.\n"
                    "- Tap any tool tile to open it.\n"
                    "- Every app has a [?] Help button at top-right.\n"
                    "- Swipe RIGHT or tap [< Back] to return.\n"
                    "- Configure everything on your phone via BT Deck."};
        case AppId::AiGhost:
            return {"GHOST AI GUIDE",
                    "- Tap [Type] for FREE zero-key AI chat right now.\n"
                    "- Quick buttons (Brief Me / RF Intel / Joke) work in 1 tap.\n"
                    "- Voice [TAP TO TALK] records up to 14s until you tap STOP.\n"
                    "- Voice-to-Text needs a free Groq key in Web/BLE Deck.\n"
                    "- Tap [New] to clear chat history anytime."};
        case AppId::WifiRecon:
            return {"WI-FI RECON GUIDE",
                    "- JOIN tab: Scan nearby Wi-Fi & tap any network to join or monitor its channel.\n"
                    "- CHANNELS tab: Shows crowded channels & recommends the cleanest channel.\n"
                    "- GUARD tab: Passive 802.11 sniffer! Alerts on deauth kick attacks & lists Wi-Fi names nearby devices search for.\n"
                    "- PCAP saving requires a microSD card inserted."};
        case AppId::BleRadar:
            return {"PHONE & BT RECON GUIDE",
                    "- RADAR tab: Passively spots nearby iPhones, Galaxies, AirTags, Flock ALPR cams, Axon cams & Flippers.\n"
                    "- Tap ANY device to LOCK ON with live distance + Vibe Finder!\n"
                    "- REMOTE tab: Pair 'CIPHER-WATCH' in phone BT to snap photos, play/pause & run macros.\n"
                    "- MOUSE tab: Drag screen to move your PC/phone cursor."};
        case AppId::ReconFeed:
            return {"RECON PIPE GUIDE",
                    "- Streams hashed JSON events (Wi-Fi beacons/probes, Apple AirPods/AirDrop/FindMy) to your phone over BLE or TCP port 8787.\n"
                    "- Tap [TEST 5] to push 5 sample events and prove the watch <-> phone pipe end to end.\n"
                    "- Modes: OBSERVE (quiet), ACTIVE (live scan), ALERT (haptic buzz).\n"
                    "- When your phone pushes 1-line Intel, tap the orange button to send EXEC back!"};
        case AppId::ImuLab:
            return {"STEPS & LEVEL GUIDE",
                    "- STEPS tab: Counts daily walking steps automatically and saves them across reboots (resets at midnight).\n"
                    "- LEVEL tab: Lay watch flat and tap [SET ZERO] to calibrate the 2-axis bubble level.\n"
                    "- Green ring + buzz = dead level within 1.8 deg."};
        case AppId::AudioLab:
            return {"AUDIO & SYNTH GUIDE",
                    "- MIC + REC tab: Live 32-band room sound visualizer.\n"
                    "- Tap [RECORD] to save a WAV voice memo, then [PLAY] to hear it on the watch speaker.\n"
                    "- SYNTH tab: Play 8 neon synth pads, change octaves, or tap [DEMO] for an arpeggio."};
        case AppId::PwrSys:
            return {"HARDWARE & POWER GUIDE",
                    "- Shows live battery %, voltage, charge state & free memory.\n"
                    "- I2C bus auto-scans all onboard chips (PMU, RTC, IMU, Touch, Audio) and any plugged-in Qwiic/I2C sensors.\n"
                    "- Reboot & Power Off ask for a second confirmation tap."};
        case AppId::FileVault:
            return {"FILES & CAPTURES GUIDE",
                    "- Browse saved WAV memos, Intel logs, and PCAP captures.\n"
                    "- Tap a .wav file to play it without freezing the watch.\n"
                    "- Tap a log/text file to preview it on screen.\n"
                    "- Download full files or WiGLE CSVs from the Web Deck."};
        case AppId::Toolkit:
            return {"OPS & TOOLS GUIDE",
                    "- TOOLS tab: Live 2FA codes, Wake-on-LAN PC starter, 2 Smart Home webhooks, and Flashlight.\n"
                    "- CRYPTO tab: Live zero-key BTC, ETH & SOL prices.\n"
                    "- SPEED tab: Test Wi-Fi latency/speed + stopwatch.\n"
                    "- Configure 2FA/WoL/Smart buttons in Web or BT Deck."};
        case AppId::Settings:
            return {"SETUP & CONNECTION GUIDE",
                    "- Easiest setup: Open the Bluetooth Companion Deck on your phone (no Wi-Fi switching needed!).\n"
                    "- Or join watch Wi-Fi (CIPHER-WATCH / cipher1337) and open http://192.168.4.1.\n"
                    "- Once on home Wi-Fi, open the watch's LAN IP shown at top.\n"
                    "- Toggle wake, alerts, watchface & theme right here."};
        case AppId::Arcade:
            return {"NEON ARCADE GUIDE",
                    "- BREAKER: Tilt wrist or drag finger to bounce the ball.\n"
                    "- REFLEX: Tap to start, wait for GREEN, tap instantly!\n"
                    "- SIMON: Watch the flashing colors & repeat the pattern.\n"
                    "- High scores save automatically across reboots."};
    }
    return {"CIPHER//OS HELP", "Tap [< Back] or swipe right to return."};
}

void onTouchActivity(lv_event_t *)
{
    BoardHal::instance().notifyUserActivity();
}

void onScreenGesture(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    if (s_help_overlay && !lv_obj_has_flag(s_help_overlay, LV_OBJ_FLAG_HIDDEN)) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_RIGHT && s_current_app != AppId::Watchface) {
        waitAllIndevsRelease();
        s_nav_guard_until_us = esp_timer_get_time() + 420000LL;
        BoardHal::instance().haptic(HapticPattern::Click);
        UiManager::instance().goBack();
    } else if (dir == LV_DIR_LEFT && s_current_app == AppId::Watchface) {
        waitAllIndevsRelease();
        s_nav_guard_until_us = esp_timer_get_time() + 420000LL;
        BoardHal::instance().haptic(HapticPattern::Click);
        UiManager::instance().openApp(AppId::Launcher);
    }
}

void onBackClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    waitAllIndevsRelease();
    s_nav_guard_until_us = esp_timer_get_time() + 350000LL;
    BoardHal::instance().haptic(HapticPattern::Click);
    UiManager::instance().goBack();
}

void onHelpClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    auto g = helpForApp(s_current_app);
    UiManager::instance().showHelpModal(g.title, g.body);
}

void onHelpCloseClick(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    UiManager::instance().hideHelpModal();
}

void onFlashOverlayClick(lv_event_t *)
{
    UiManager::instance().toggleFlashlightOverlay();
}

void toastHideCb(lv_timer_t *)
{
    if (s_toast) lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    if (s_toast_timer) {
        lv_timer_delete(s_toast_timer);
        s_toast_timer = nullptr;
    }
}

void statusBarTimerCb(lv_timer_t *)
{
    if (!s_status_bar) return;
    auto p = BoardHal::instance().getPower();
    auto ws = WifiRecon::instance().getStatus();
    bool ble_hid = BleRadar::instance().isHidConnected();

    uint32_t dot_col = ws.sta_connected ? COL_GREEN : (ble_hid ? COL_CYAN : (ws.ap_active ? COL_AMBER : 0x334455));
    if (s_net_dot) {
        lv_obj_set_style_bg_color(s_net_dot, lv_color_hex(dot_col), LV_PART_MAIN);
    }

    uint32_t bcol = COL_GREEN;
    if (p.battery_percent <= 20) bcol = COL_RED;
    else if (p.battery_percent <= 45) bcol = COL_AMBER;
    if (p.charging) bcol = COL_CYAN;
    lv_obj_set_style_text_color(s_batt_lbl, lv_color_hex(bcol), LV_PART_MAIN);
    lv_label_set_text_fmt(s_batt_lbl, "%s%d%%", p.charging ? "+" : "", p.battery_percent);
}

void dispatchButtonEvent(ButtonEvent ev)
{
    auto &ui = UiManager::instance();
    auto &hal = BoardHal::instance();

    switch (ev) {
        case ButtonEvent::BootShort:
            if (s_help_overlay && !lv_obj_has_flag(s_help_overlay, LV_OBJ_FLAG_HIDDEN)) {
                ui.hideHelpModal();
            } else if (s_flash_overlay && !lv_obj_has_flag(s_flash_overlay, LV_OBJ_FLAG_HIDDEN)) {
                ui.toggleFlashlightOverlay();
            } else if (ui.currentApp() == AppId::Watchface) {
                ui.openApp(AppId::Launcher);
            } else {
                ui.openApp(AppId::Watchface);
            }
            break;
        case ButtonEvent::BootLong:
            if (ui.currentApp() != AppId::AiGhost) {
                ui.openApp(AppId::AiGhost);
                ui.showToast("GHOST AI READY", COL_PURPLE);
            }
            break;
        case ButtonEvent::PwrShort:
            hal.setScreenSleep(!hal.isScreenAsleep());
            break;
        case ButtonEvent::PwrDouble:
            ui.toggleFlashlightOverlay();
            break;
        case ButtonEvent::DoubleShake:
            if (ui.currentApp() != AppId::AiGhost &&
                ui.currentApp() != AppId::WifiRecon &&
                ui.currentApp() != AppId::Settings) {
                ui.openApp(AppId::AiGhost);
                ui.showToast("GHOST AI", COL_PURPLE);
            }
            break;
        case ButtonEvent::WristWake:
            break;
    }
}

void onGlobalIntelExec(lv_event_t *)
{
    if (ReconPipe::instance().triggerPhoneExecute()) {
        UiManager::instance().showToast("Sent EXEC to phone!", COL_GREEN);
    }
}

void onGlobalIntelDismiss(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    ReconPipe::instance().dismissPhoneIntel();
    if (s_global_intel) lv_obj_add_flag(s_global_intel, LV_OBJ_FLAG_HIDDEN);
}

void buttonPollTimerCb(lv_timer_t *)
{
    if (s_btn_ev_q) {
        ButtonEvent ev;
        while (xQueueReceive(s_btn_ev_q, &ev, 0) == pdTRUE) {
            dispatchButtonEvent(ev);
        }
    }

    // Sync global 1-line Phone Intel banner (shown on Watchface / any app except ReconFeed)
    static int s_tick = 0;
    if ((++s_tick % 10) == 0 && s_global_intel) {
        auto intel = ReconPipe::instance().getPhoneIntel();
        bool show = intel.active && (s_current_app != AppId::ReconFeed);
        if (show) {
            if (lv_obj_has_flag(s_global_intel, LV_OBJ_FLAG_HIDDEN) ||
                intel.received_ms != s_global_intel_ts ||
                intel.executed != s_global_intel_exec) {
                s_global_intel_ts = intel.received_ms;
                s_global_intel_exec = intel.executed;
                lv_label_set_text(s_global_intel_lbl, intel.line.c_str());
                lv_label_set_text(s_global_intel_btn_lbl,
                                  intel.executed ? "SENT OK" : intel.btn_label.c_str());
                lv_obj_set_style_border_color(
                    s_global_intel_btn,
                    lv_color_hex(intel.executed ? COL_GREEN : COL_AMBER),
                    LV_PART_MAIN);
                lv_obj_remove_flag(s_global_intel, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(s_global_intel);
            }
        } else if (!lv_obj_has_flag(s_global_intel, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(s_global_intel, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

} // namespace

void asyncOpenPendingApp(void *)
{
    s_nav_async_queued.store(false);
    int target = s_pending_app.exchange(-1);
    if (target >= 0) {
        UiManager::instance().openAppImmediate(static_cast<AppId>(target));
    }
}

UiManager &UiManager::instance()
{
    static UiManager inst;
    return inst;
}

void UiManager::init(lv_display_t *disp)
{
    if (!s_btn_ev_q) s_btn_ev_q = xQueueCreate(8, sizeof(ButtonEvent));
    setThemeIdx(ConfigStore::instance().get().theme_idx);

    lvgl_port_lock(0);
    s_root_screen = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(s_root_screen, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(s_root_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_root_screen, onTouchActivity, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_root_screen, onScreenGesture, LV_EVENT_GESTURE, nullptr);

    // Ensure EVERY touch anywhere resets auto-sleep
    for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev != nullptr; indev = lv_indev_get_next(indev)) {
        lv_indev_add_event_cb(indev, onTouchActivity, LV_EVENT_PRESSED, nullptr);
    }

    buildShell();
    refreshTheme();
    lv_timer_create(statusBarTimerCb, 1000, nullptr);
    lv_timer_create(buttonPollTimerCb, 40, nullptr);
    statusBarTimerCb(nullptr);
    openAppImmediate(AppId::Watchface);
    s_initialized = true;
    lvgl_port_unlock();

    // Thread-safe: hal_sensors pushes to FreeRTOS queue; LVGL drains on its own task (zero timer_ll races!)
    BoardHal::instance().setButtonCallback([](ButtonEvent ev) {
        if (s_btn_ev_q) {
            xQueueSend(s_btn_ev_q, &ev, 0);
        }
    });
}

void UiManager::buildShell()
{
    // Top Status Bar (48px tall, inset clear of top curved AMOLED corners)
    s_status_bar = lv_obj_create(s_root_screen);
    lv_obj_set_size(s_status_bar, SCREEN_W, STATUS_BAR_H);
    lv_obj_set_pos(s_status_bar, 0, SAFE_TOP);
    lv_obj_set_style_bg_color(s_status_bar, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_status_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_side(s_status_bar, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_status_bar, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_status_bar, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s_status_bar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_status_bar, 26, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_status_bar, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_status_bar, LV_OBJ_FLAG_SCROLLABLE);

    s_back_btn = lv_button_create(s_status_bar);
    lv_obj_set_size(s_back_btn, 86, 38);
    lv_obj_align(s_back_btn, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(s_back_btn, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_back_btn, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_back_btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_back_btn, 10, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(s_back_btn, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(s_back_btn, onBackClick, LV_EVENT_CLICKED, nullptr);
    s_back_lbl = makeLabel(s_back_btn, "< BACK", fontBody(), COL_CYAN);
    lv_obj_center(s_back_lbl);

    s_title_lbl = makeLabel(s_status_bar, "CIPHER//OS", fontBtn(), COL_CYAN);
    lv_label_set_long_mode(s_title_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_title_lbl, 150);
    lv_obj_align(s_title_lbl, LV_ALIGN_LEFT_MID, 94, 0);

    // Right cluster: [?] Help | status dot | Battery %
    s_batt_lbl = makeLabel(s_status_bar, "100%", fontBody(), COL_GREEN);
    lv_obj_align(s_batt_lbl, LV_ALIGN_RIGHT_MID, 0, 0);

    s_net_dot = lv_obj_create(s_status_bar);
    lv_obj_set_size(s_net_dot, 10, 10);
    lv_obj_align(s_net_dot, LV_ALIGN_RIGHT_MID, -58, 0);
    lv_obj_set_style_bg_color(s_net_dot, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_net_dot, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_net_dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    s_help_btn = lv_button_create(s_status_bar);
    lv_obj_set_size(s_help_btn, 38, 38);
    lv_obj_align(s_help_btn, LV_ALIGN_RIGHT_MID, -76, 0);
    lv_obj_set_style_bg_color(s_help_btn, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_help_btn, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_help_btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_help_btn, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(s_help_btn, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(s_help_btn, onHelpClick, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *qlbl = makeLabel(s_help_btn, "?", fontBtn(), COL_AMBER);
    lv_obj_center(qlbl);

    // Main app body container (bounded inside top & bottom safe bezel area: 410x402)
    s_body = lv_obj_create(s_root_screen);
    lv_obj_set_size(s_body, SCREEN_W, BODY_H);
    lv_obj_set_pos(s_body, 0, SAFE_TOP + STATUS_BAR_H);
    lv_obj_set_style_bg_color(s_body, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_body, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_body, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_body, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_body, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_body, LV_OBJ_FLAG_SCROLLABLE);

    // Floating Toast Banner (readable 18px)
    s_toast = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_toast, SCREEN_W - 44, 46);
    lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, SAFE_TOP + STATUS_BAR_H + 8);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x0D1726), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_90, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_toast, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_toast, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_toast, 12, LV_PART_MAIN);
    lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    s_toast_lbl = makeLabel(s_toast, "", fontBody(), COL_CYAN);
    lv_label_set_long_mode(s_toast_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_toast_lbl, SCREEN_W - 68);
    lv_obj_set_style_text_align(s_toast_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_center(s_toast_lbl);

    // Universal Help Modal Overlay (reused, never recreated/destroyed inside click events)
    s_help_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_help_overlay, SCREEN_W, SCREEN_H);
    lv_obj_set_pos(s_help_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_help_overlay, lv_color_hex(0x020408), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_help_overlay, LV_OPA_90, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_help_overlay, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_help_overlay, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_help_overlay, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_help_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_help_overlay, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *hcard = makeCard(s_help_overlay, SCREEN_W - 36, SCREEN_H - 76, COL_AMBER);
    lv_obj_center(hcard);
    lv_obj_set_style_bg_color(hcard, lv_color_hex(0x09101C), LV_PART_MAIN);
    lv_obj_set_style_border_width(hcard, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_all(hcard, 14, LV_PART_MAIN);

    s_help_title = makeLabel(hcard, "GUIDE", fontTitle(), COL_AMBER);
    lv_obj_align(s_help_title, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t *hscroll = lv_obj_create(hcard);
    lv_obj_set_size(hscroll, SCREEN_W - 68, SCREEN_H - 216);
    lv_obj_set_pos(hscroll, 0, 36);
    lv_obj_set_style_bg_opa(hscroll, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(hscroll, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(hscroll, 4, LV_PART_MAIN);
    lv_obj_set_scroll_dir(hscroll, LV_DIR_VER);

    s_help_body = makeLabel(hscroll, "", fontBody(), COL_TEXT);
    lv_obj_set_width(s_help_body, SCREEN_W - 84);
    lv_label_set_long_mode(s_help_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(s_help_body, 6, LV_PART_MAIN);

    lv_obj_t *hclose = makeButton(hcard, "GOT IT", SCREEN_W - 92, 54, COL_GREEN, 0x0A2418, fontBtn());
    lv_obj_align(hclose, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_add_event_cb(hclose, onHelpCloseClick, LV_EVENT_CLICKED, nullptr);

    // Tactical Flashlight Fullscreen Overlay
    s_flash_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_flash_overlay, SCREEN_W, SCREEN_H);
    lv_obj_set_pos(s_flash_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_flash_overlay, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_flash_overlay, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_flash_overlay, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_flash_overlay, 0, LV_PART_MAIN);
    lv_obj_add_flag(s_flash_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_flash_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_flash_overlay, onFlashOverlayClick, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *fl = makeLabel(s_flash_overlay, "TAP: WHITE -> RED -> OFF", fontBody(), 0x222222);
    lv_obj_align(fl, LV_ALIGN_BOTTOM_MID, 0, -56);

    // Global 1-Line Phone Intel Alert Overlay (works even over clean Watchface in OBSERVE mode!)
    s_global_intel = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_global_intel, CONTENT_W, 98);
    lv_obj_align(s_global_intel, LV_ALIGN_BOTTOM_MID, 0, -SAFE_BOT);
    lv_obj_set_style_bg_color(s_global_intel, lv_color_hex(0x1E1506), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_global_intel, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_global_intel, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_global_intel, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_global_intel, 14, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_global_intel, 10, LV_PART_MAIN);
    lv_obj_clear_flag(s_global_intel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_global_intel, LV_OBJ_FLAG_HIDDEN);

    s_global_intel_lbl = makeLabel(s_global_intel, "", fontCaption(), COL_TEXT);
    lv_obj_set_width(s_global_intel_lbl, CONTENT_W - 24);
    lv_label_set_long_mode(s_global_intel_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(s_global_intel_lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_global_intel_btn = makeButton(s_global_intel, "EXECUTE", CONTENT_W - 102, 44, COL_AMBER, 0x332208, fontCaption());
    lv_obj_align(s_global_intel_btn, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_add_event_cb(s_global_intel_btn, onGlobalIntelExec, LV_EVENT_CLICKED, nullptr);
    s_global_intel_btn_lbl = lv_obj_get_child(s_global_intel_btn, 0);

    lv_obj_t *gx = makeButton(s_global_intel, "X", 64, 44, COL_RED, 0x2A0E18, fontCaption());
    lv_obj_align(gx, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(gx, onGlobalIntelDismiss, LV_EVENT_CLICKED, nullptr);
}

void UiManager::clearActiveApp()
{
    if (s_active.timer) {
        lv_timer_delete(s_active.timer);
        s_active.timer = nullptr;
    }
    if (s_active.on_exit) {
        s_active.on_exit();
        s_active.on_exit = nullptr;
    }
    if (s_active.root) {
        lv_obj_delete(s_active.root);
        s_active.root = nullptr;
    }
}

void UiManager::goBack()
{
    if (s_current_app == AppId::Launcher) {
        openApp(AppId::Watchface);
    } else if (s_current_app != AppId::Watchface) {
        openApp(s_back_target);
    }
}

void UiManager::openApp(AppId app)
{
    if (!s_initialized) {
        openAppImmediate(app);
        return;
    }
    // Always defer screen destruction/rebuild out of LVGL 9 input event callbacks!
    waitAllIndevsRelease();
    s_nav_guard_until_us = esp_timer_get_time() + 380000LL;
    s_pending_app.store(static_cast<int>(app));
    if (!s_nav_async_queued.exchange(true)) {
        lv_async_call(asyncOpenPendingApp, nullptr);
    }
}

void UiManager::openAppImmediate(AppId app)
{
    hideHelpModal();
    if (app != AppId::Watchface && app != AppId::Launcher) {
        if (s_current_app == AppId::Watchface) {
            s_back_target = AppId::Watchface;
        } else if (s_current_app == AppId::Launcher) {
            s_back_target = AppId::Launcher;
        }
    }

    waitAllIndevsRelease();
    s_nav_guard_until_us = esp_timer_get_time() + 380000LL;

    clearActiveApp();
    s_current_app = app;

    lv_label_set_text(s_title_lbl, appTitle(app));
    if (app == AppId::Watchface) {
        lv_obj_add_flag(s_back_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(s_title_lbl, 210);
        lv_obj_align(s_title_lbl, LV_ALIGN_LEFT_MID, 4, 0);
    } else {
        const char *blbl = (app == AppId::Launcher || s_back_target == AppId::Watchface)
                               ? "< HOME"
                               : "< APPS";
        lv_label_set_text(s_back_lbl, blbl);
        lv_obj_remove_flag(s_back_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(s_title_lbl, 134);
        lv_obj_align(s_title_lbl, LV_ALIGN_LEFT_MID, 94, 0);
    }

    switch (app) {
        case AppId::Watchface: s_active = buildWatchfaceApp(s_body); break;
        case AppId::Launcher:  s_active = buildLauncherApp(s_body); break;
        case AppId::AiGhost:   s_active = buildAiGhostApp(s_body); break;
        case AppId::WifiRecon: s_active = buildWifiReconApp(s_body); break;
        case AppId::BleRadar:  s_active = buildBleRadarApp(s_body); break;
        case AppId::ReconFeed: s_active = buildReconFeedApp(s_body); break;
        case AppId::AudioLab:  s_active = buildAudioLabApp(s_body); break;
        case AppId::ImuLab:    s_active = buildImuLabApp(s_body); break;
        case AppId::PwrSys:    s_active = buildPwrSysApp(s_body); break;
        case AppId::FileVault: s_active = buildFileVaultApp(s_body); break;
        case AppId::Toolkit:   s_active = buildToolkitApp(s_body); break;
        case AppId::Settings:  s_active = buildSettingsApp(s_body); break;
        case AppId::Arcade:    s_active = buildArcadeApp(s_body); break;
    }
}

void UiManager::refreshTheme()
{
    uint32_t acc = accentPrimary();
    if (s_title_lbl) lv_obj_set_style_text_color(s_title_lbl, lv_color_hex(acc), LV_PART_MAIN);
    if (s_back_btn) lv_obj_set_style_border_color(s_back_btn, lv_color_hex(acc), LV_PART_MAIN);
    if (s_back_lbl) lv_obj_set_style_text_color(s_back_lbl, lv_color_hex(acc), LV_PART_MAIN);
}

AppId UiManager::currentApp() const { return s_current_app; }

bool UiManager::isNavGuarded() const
{
    return esp_timer_get_time() < s_nav_guard_until_us;
}

void UiManager::showToast(const std::string &msg, uint32_t color_hex)
{
    if (!s_toast || !s_toast_lbl) return;
    lv_label_set_text(s_toast_lbl, msg.c_str());
    lv_obj_set_style_text_color(s_toast_lbl, lv_color_hex(color_hex), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_toast, lv_color_hex(color_hex), LV_PART_MAIN);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    if (s_toast_timer) lv_timer_delete(s_toast_timer);
    s_toast_timer = lv_timer_create(toastHideCb, 2400, nullptr);
    lv_timer_set_repeat_count(s_toast_timer, 1);
}

void UiManager::showHelpModal(const std::string &title, const std::string &body)
{
    if (!s_help_overlay || !s_help_title || !s_help_body) return;
    lv_label_set_text(s_help_title, title.c_str());
    lv_label_set_text(s_help_body, body.c_str());
    lv_obj_remove_flag(s_help_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_help_overlay);
}

void UiManager::hideHelpModal()
{
    if (s_help_overlay) {
        lv_obj_add_flag(s_help_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

void UiManager::toggleFlashlightOverlay()
{
    s_flash_mode = (s_flash_mode + 1) % 3;
    if (s_flash_mode == 0) {
        lv_obj_add_flag(s_flash_overlay, LV_OBJ_FLAG_HIDDEN);
        BoardHal::instance().setBrightness(BoardHal::instance().getBrightness());
    } else if (s_flash_mode == 1) {
        lv_obj_set_style_bg_color(s_flash_overlay, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
        lv_obj_remove_flag(s_flash_overlay, LV_OBJ_FLAG_HIDDEN);
        BoardHal::instance().setBrightness(100);
    } else {
        lv_obj_set_style_bg_color(s_flash_overlay, lv_color_hex(0xFF0000), LV_PART_MAIN);
        lv_obj_remove_flag(s_flash_overlay, LV_OBJ_FLAG_HIDDEN);
        BoardHal::instance().setBrightness(100);
    }
}

} // namespace cipher::ui
