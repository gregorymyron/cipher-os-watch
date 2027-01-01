#pragma once

#include <string>
#include "lvgl.h"

namespace cipher::ui {

enum class AppId {
    Watchface,
    Launcher,
    AiGhost,
    WifiRecon,
    BleRadar,
    ReconFeed,
    AudioLab,
    ImuLab,
    PwrSys,
    FileVault,
    Toolkit,
    Settings,
    Arcade,
};

struct AppScreen {
    lv_obj_t *root = nullptr;
    lv_timer_t *timer = nullptr;
    void (*on_exit)() = nullptr;
};

class UiManager {
public:
    static UiManager &instance();

    void init(lv_display_t *disp);
    // Always safe to call from LVGL click/event callbacks (defers screen rebuild via lv_async_call)
    void openApp(AppId app);
    void goBack();
    AppId currentApp() const;
    bool isNavGuarded() const;
    void showToast(const std::string &msg, uint32_t color_hex = 0x00F0FF);
    void showHelpModal(const std::string &title, const std::string &body);
    void hideHelpModal();
    void toggleFlashlightOverlay();
    void refreshTheme();

private:
    UiManager() = default;
    void buildShell();
    void clearActiveApp();
    void openAppImmediate(AppId app);
    friend void asyncOpenPendingApp(void *);
};

AppScreen buildWatchfaceApp(lv_obj_t *parent);
AppScreen buildLauncherApp(lv_obj_t *parent);
AppScreen buildAiGhostApp(lv_obj_t *parent);
AppScreen buildWifiReconApp(lv_obj_t *parent);
AppScreen buildBleRadarApp(lv_obj_t *parent);
AppScreen buildReconFeedApp(lv_obj_t *parent);
AppScreen buildAudioLabApp(lv_obj_t *parent);
AppScreen buildImuLabApp(lv_obj_t *parent);
AppScreen buildPwrSysApp(lv_obj_t *parent);
AppScreen buildFileVaultApp(lv_obj_t *parent);
AppScreen buildToolkitApp(lv_obj_t *parent);
AppScreen buildSettingsApp(lv_obj_t *parent);
AppScreen buildArcadeApp(lv_obj_t *parent);

} // namespace cipher::ui
