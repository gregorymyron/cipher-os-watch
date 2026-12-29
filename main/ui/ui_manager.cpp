#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <ctime>

#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_root_screen = nullptr;
lv_obj_t *s_status_bar = nullptr;
lv_obj_t *s_back_btn = nullptr;
lv_obj_t *s_back_lbl = nullptr;
lv_obj_t *s_title_lbl = nullptr;
lv_obj_t *s_net_lbl = nullptr;
lv_obj_t *s_time_lbl = nullptr;
lv_obj_t *s_batt_lbl = nullptr;
lv_obj_t *s_body = nullptr;
lv_obj_t *s_toast = nullptr;
lv_obj_t *s_toast_lbl = nullptr;
lv_timer_t *s_toast_timer = nullptr;
lv_obj_t *s_flash_overlay = nullptr;
int s_flash_mode = 0; // 0=off, 1=white, 2=red

AppId s_current_app = AppId::Watchface;
AppId s_back_target = AppId::Watchface;
AppScreen s_active = {};
int64_t s_nav_guard_until_us = 0;

void waitAllIndevsRelease()
{
    for (lv_indev_t *d = lv_indev_get_next(nullptr); d != nullptr; d = lv_indev_get_next(d)) {
        lv_indev_wait_release(d);
    }
}

void asyncGoBack(void *)
{
    UiManager::instance().goBack();
}

void asyncOpenLauncher(void *)
{
    UiManager::instance().openApp(AppId::Launcher);
}

const char *appTitle(AppId id)
{
    switch (id) {
        case AppId::Watchface: return "CIPHER//OS";
        case AppId::Launcher:  return "ALL APPS";
        case AppId::AiGhost:   return "GHOST AI";
        case AppId::WifiRecon: return "WI-FI RECON";
        case AppId::BleRadar:  return "BLUETOOTH";
        case AppId::AudioLab:  return "AUDIO + SYNTH";
        case AppId::ImuLab:    return "MOTION / LEVEL";
        case AppId::PwrSys:    return "HARDWARE";
        case AppId::FileVault: return "FILES";
        case AppId::Toolkit:   return "TOOLS";
        case AppId::Settings:  return "SETUP & HELP";
        case AppId::Arcade:    return "NEON ARCADE";
    }
    return "CIPHER//OS";
}

void onTouchActivity(lv_event_t *)
{
    BoardHal::instance().notifyUserActivity();
}

void onScreenGesture(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_RIGHT && s_current_app != AppId::Watchface) {
        // Consume the rest of this swipe so lifting the finger cannot tap a button on the new screen
        waitAllIndevsRelease();
        s_nav_guard_until_us = esp_timer_get_time() + 450000LL;
        BoardHal::instance().haptic(HapticPattern::Click);
        lv_async_call(asyncGoBack, nullptr);
    } else if (dir == LV_DIR_LEFT && s_current_app == AppId::Watchface) {
        waitAllIndevsRelease();
        s_nav_guard_until_us = esp_timer_get_time() + 450000LL;
        BoardHal::instance().haptic(HapticPattern::Click);
        lv_async_call(asyncOpenLauncher, nullptr);
    }
}

void onBackClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    waitAllIndevsRelease();
    s_nav_guard_until_us = esp_timer_get_time() + 350000LL;
    BoardHal::instance().haptic(HapticPattern::Click);
    lv_async_call(asyncGoBack, nullptr);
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
    auto st = BoardHal::instance().getStorage();
    auto ws = WifiRecon::instance().getStatus();
    auto ble_hid = BleRadar::instance().isHidConnected();

    time_t now = time(nullptr);
    struct tm t = {};
    localtime_r(&now, &t);
    int h12 = t.tm_hour % 12;
    if (h12 == 0) h12 = 12;
    const char *ampm = (t.tm_hour >= 12) ? "PM" : "AM";
    lv_label_set_text_fmt(s_time_lbl, "%d:%02d%s", h12, t.tm_min, ampm);

    char net_buf[32];
    std::snprintf(net_buf, sizeof(net_buf), "%s%s%s",
                  ws.sta_connected ? "W " : (ws.ap_active ? "AP " : ""),
                  ble_hid ? "BT " : "",
                  st.sd_mounted ? "SD" : "");
    lv_label_set_text(s_net_lbl, net_buf);

    uint32_t bcol = COL_GREEN;
    if (p.battery_percent <= 20) bcol = COL_RED;
    else if (p.battery_percent <= 45) bcol = COL_AMBER;
    if (p.charging) bcol = COL_CYAN;
    lv_obj_set_style_text_color(s_batt_lbl, lv_color_hex(bcol), LV_PART_MAIN);
    lv_label_set_text_fmt(s_batt_lbl, "%s%d%%", p.charging ? "+" : "", p.battery_percent);
}

void asyncButtonDispatch(void *arg)
{
    auto ev = static_cast<ButtonEvent>(reinterpret_cast<intptr_t>(arg));
    auto &ui = UiManager::instance();
    auto &hal = BoardHal::instance();

    switch (ev) {
        case ButtonEvent::BootShort:
            if (s_flash_overlay && !lv_obj_has_flag(s_flash_overlay, LV_OBJ_FLAG_HIDDEN)) {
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

} // namespace

UiManager &UiManager::instance()
{
    static UiManager inst;
    return inst;
}

void UiManager::init(lv_display_t *disp)
{
    setThemeIdx(ConfigStore::instance().get().theme_idx);
    lvgl_port_lock(0);
    s_root_screen = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(s_root_screen, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(s_root_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_root_screen, onTouchActivity, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_root_screen, onScreenGesture, LV_EVENT_GESTURE, nullptr);

    // Ensure EVERY touch anywhere (including child buttons/sliders) resets auto-sleep
    for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev != nullptr; indev = lv_indev_get_next(indev)) {
        lv_indev_add_event_cb(indev, onTouchActivity, LV_EVENT_PRESSED, nullptr);
    }

    buildShell();
    refreshTheme();
    lv_timer_create(statusBarTimerCb, 1000, nullptr);
    statusBarTimerCb(nullptr);
    openApp(AppId::Watchface);
    lvgl_port_unlock();

    BoardHal::instance().setButtonCallback([](ButtonEvent ev) {
        lv_async_call(asyncButtonDispatch, reinterpret_cast<void *>(static_cast<intptr_t>(ev)));
    });
}

void UiManager::buildShell()
{
    // Top Status Bar (inset clear of top curved AMOLED corners)
    s_status_bar = lv_obj_create(s_root_screen);
    lv_obj_set_size(s_status_bar, SCREEN_W, STATUS_BAR_H);
    lv_obj_set_pos(s_status_bar, 0, SAFE_TOP);
    lv_obj_set_style_bg_color(s_status_bar, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_status_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_side(s_status_bar, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_status_bar, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_status_bar, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s_status_bar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_status_bar, 34, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_status_bar, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_status_bar, LV_OBJ_FLAG_SCROLLABLE);

    s_back_btn = lv_button_create(s_status_bar);
    lv_obj_set_size(s_back_btn, 66, 28);
    lv_obj_align(s_back_btn, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(s_back_btn, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_back_btn, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_back_btn, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s_back_btn, 7, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(s_back_btn, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(s_back_btn, onBackClick, LV_EVENT_CLICKED, nullptr);
    s_back_lbl = makeLabel(s_back_btn, "< BACK", &lv_font_montserrat_12, COL_CYAN);
    lv_obj_center(s_back_lbl);

    s_title_lbl = makeLabel(s_status_bar, "CIPHER//OS", &lv_font_montserrat_16, COL_CYAN);
    lv_obj_align(s_title_lbl, LV_ALIGN_LEFT_MID, 72, 0);

    s_batt_lbl = makeLabel(s_status_bar, "100%", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_align(s_batt_lbl, LV_ALIGN_RIGHT_MID, 0, 0);

    s_time_lbl = makeLabel(s_status_bar, "12:00PM", &lv_font_montserrat_14, COL_TEXT);
    lv_obj_align(s_time_lbl, LV_ALIGN_RIGHT_MID, -48, 0);

    s_net_lbl = makeLabel(s_status_bar, "", &lv_font_montserrat_12, COL_AMBER);
    lv_obj_align(s_net_lbl, LV_ALIGN_RIGHT_MID, -118, 0);

    // Main app body container (bounded inside top & bottom safe bezel area)
    s_body = lv_obj_create(s_root_screen);
    lv_obj_set_size(s_body, SCREEN_W, BODY_H);
    lv_obj_set_pos(s_body, 0, SAFE_TOP + STATUS_BAR_H);
    lv_obj_set_style_bg_color(s_body, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_body, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_body, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_body, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_body, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_body, LV_OBJ_FLAG_SCROLLABLE);

    // Floating Toast Banner
    s_toast = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_toast, SCREEN_W - 60, 38);
    lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, SAFE_TOP + STATUS_BAR_H + 8);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x0D1726), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_90, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_toast, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_toast, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_toast, 10, LV_PART_MAIN);
    lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    s_toast_lbl = makeLabel(s_toast, "", &lv_font_montserrat_14, COL_CYAN);
    lv_obj_center(s_toast_lbl);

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
    lv_obj_t *fl = makeLabel(s_flash_overlay, "TAP TO CYCLE (WHITE -> RED -> OFF)",
                             &lv_font_montserrat_14, 0x222222);
    lv_obj_align(fl, LV_ALIGN_BOTTOM_MID, 0, -48);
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
    if (app != AppId::Watchface && app != AppId::Launcher) {
        if (s_current_app == AppId::Watchface) {
            s_back_target = AppId::Watchface;
        } else if (s_current_app == AppId::Launcher) {
            s_back_target = AppId::Launcher;
        }
    }

    waitAllIndevsRelease();
    s_nav_guard_until_us = esp_timer_get_time() + 420000LL;

    clearActiveApp();
    s_current_app = app;

    lv_label_set_text(s_title_lbl, appTitle(app));
    if (app == AppId::Watchface) {
        lv_obj_add_flag(s_back_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(s_title_lbl, LV_ALIGN_LEFT_MID, 2, 0);
    } else {
        const char *blbl = (app == AppId::Launcher || s_back_target == AppId::Watchface)
                               ? "< HOME"
                               : "< APPS";
        lv_label_set_text(s_back_lbl, blbl);
        lv_obj_remove_flag(s_back_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(s_title_lbl, LV_ALIGN_LEFT_MID, 80, 0);
    }

    switch (app) {
        case AppId::Watchface: s_active = buildWatchfaceApp(s_body); break;
        case AppId::Launcher:  s_active = buildLauncherApp(s_body); break;
        case AppId::AiGhost:   s_active = buildAiGhostApp(s_body); break;
        case AppId::WifiRecon: s_active = buildWifiReconApp(s_body); break;
        case AppId::BleRadar:  s_active = buildBleRadarApp(s_body); break;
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
    s_toast_timer = lv_timer_create(toastHideCb, 2200, nullptr);
    lv_timer_set_repeat_count(s_toast_timer, 1);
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
