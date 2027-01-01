#include <cstdio>

#include "amoled_display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs_flash.h"

#include "hal/board_hal.hpp"
#include "services/ai_agent.hpp"
#include "services/audio_engine.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/recon_pipe.hpp"
#include "services/usb_shell.hpp"
#include "services/web_portal.hpp"
#include "services/wifi_recon.hpp"
#include "ui/theme.hpp"
#include "ui/ui_manager.hpp"

namespace {

constexpr char TAG[] = "CIPHER_OS";

lv_display_t *s_disp = nullptr;
lv_obj_t *s_splash = nullptr;
lv_obj_t *s_stage_lbl = nullptr;
lv_obj_t *s_bar = nullptr;

void showSplash(lv_display_t *disp)
{
    s_disp = disp;
    lvgl_port_lock(0);
    s_splash = lv_obj_create(lv_display_get_layer_top(disp));
    lv_obj_set_size(s_splash, AMOLED_WIDTH, AMOLED_HEIGHT);
    lv_obj_set_pos(s_splash, 0, 0);
    lv_obj_set_style_bg_color(s_splash, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_splash, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_splash, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_splash, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_splash, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *brand = cipher::ui::makeLabel(s_splash, "CIPHER//OS", &lv_font_montserrat_36, cipher::ui::COL_CYAN);
    lv_obj_align(brand, LV_ALIGN_CENTER, 0, -90);

    lv_obj_t *sub = cipher::ui::makeLabel(s_splash, "ESP32-S3 CYBERDECK  v3.1.0",
                                          &lv_font_montserrat_16, cipher::ui::COL_GREEN);
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, -42);

    s_bar = lv_bar_create(s_splash);
    lv_obj_set_size(s_bar, AMOLED_WIDTH - 100, 12);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, 24);
    lv_bar_set_range(s_bar, 0, 100);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x162233), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(cipher::ui::COL_CYAN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar, 6, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 6, LV_PART_INDICATOR);

    s_stage_lbl = cipher::ui::makeLabel(s_splash, "BOOTING KERNEL...", &lv_font_montserrat_16, cipher::ui::COL_MUTED);
    lv_obj_align(s_stage_lbl, LV_ALIGN_CENTER, 0, 58);

    lv_refr_now(disp);
    lvgl_port_unlock();
    amoled_set_brightness(85);
}

void setSplashProgress(const char *stage, int pct)
{
    if (!s_splash) return;
    lvgl_port_lock(0);
    lv_label_set_text(s_stage_lbl, stage);
    lv_bar_set_value(s_bar, pct, LV_ANIM_OFF);
    lv_refr_now(s_disp);
    lvgl_port_unlock();
}

void hideSplash()
{
    if (!s_splash) return;
    lvgl_port_lock(0);
    lv_obj_delete(s_splash);
    s_splash = nullptr;
    s_stage_lbl = nullptr;
    s_bar = nullptr;
    lvgl_port_unlock();
}

void initNvs()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

} // namespace

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "Booting CIPHER//OS on Waveshare ESP32-S3-Touch-AMOLED-2.06");

    const lvgl_port_cfg_t lvgl_cfg = {
        .task_priority = 4,
        .task_stack = 10 * 1024,
        .task_affinity = 1,
        .task_max_sleep_ms = 50,
        .task_stack_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
        .timer_period_ms = 5,
    };

    lv_display_t *disp = amoled_start(&lvgl_cfg, true);
    if (!disp) {
        ESP_LOGE(TAG, "amoled_start failed!");
        return;
    }

    showSplash(disp);

    setSplashProgress("INITIALIZING NVS...", 15);
    initNvs();

    setSplashProgress("INIT PMU / RTC / IMU / SD / HAPTICS...", 30);
    cipher::BoardHal::instance().init();

    setSplashProgress("LOADING CONFIGURATION...", 45);
    cipher::ConfigStore::instance().load();

    setSplashProgress("INIT ES8311 + ES7210 AUDIO...", 55);
    if (cipher::AudioEngine::instance().init() == ESP_OK) {
        auto cfg = cipher::ConfigStore::instance().get();
        cipher::AudioEngine::instance().setVolume(cfg.speaker_volume);
    }

    ESP_LOGI(TAG, "Heap before radios: int=%u KB psram=%u KB",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    // Initialize BLE & Wi-Fi BEFORE background workers so radios get contiguous internal DRAM
    setSplashProgress("STARTING BLE RADAR + HID DECK...", 66);
    cipher::BleRadar::instance().init();

    setSplashProgress("STARTING WI-FI RECON + AP...", 74);
    cipher::WifiRecon::instance().init();

    setSplashProgress("LAUNCHING WEB COMMAND DECK...", 80);
    cipher::WebPortal::instance().start();

    setSplashProgress("STARTING INTEL + RECON PIPE...", 86);
    cipher::DataSync::instance().init();
    cipher::ReconPipe::instance().init();

    setSplashProgress("INIT GHOST//AI + USB SHELL...", 94);
    cipher::AiAgent::instance().init();
    cipher::UsbShell::instance().start();

    setSplashProgress("LAUNCHING CYBERDECK UI...", 100);
    cipher::ui::UiManager::instance().init(disp);
    hideSplash();

    ESP_LOGI(TAG, "Heap after boot: int=%u KB psram=%u KB",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    cipher::BoardHal::instance().haptic(cipher::HapticPattern::Success);
    ESP_LOGI(TAG, "CIPHER//OS boot complete! Connect to AP 'CIPHER-WATCH' -> http://192.168.4.1");
}
