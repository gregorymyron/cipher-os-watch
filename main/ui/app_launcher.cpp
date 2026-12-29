#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

struct AppTile {
    AppId id;
    const char *title;
    const char *sub;
    uint32_t color;
};

constexpr AppTile TILES[] = {
    {AppId::AiGhost,   "GHOST AI",    "Unchained Voice AI",   COL_PURPLE},
    {AppId::Arcade,    "NEON ARCADE", "Breaker+Reflex+Simon", COL_RED},
    {AppId::WifiRecon, "WI-FI RECON", "Scan + IDS + PCAP",    COL_GREEN},
    {AppId::BleRadar,  "PHONE RECON", "Cells+Cams+AirTag+BT", COL_AMBER},
    {AppId::AudioLab,  "AUDIO SYNTH", "Visualizer + Synth",   COL_CYAN},
    {AppId::ImuLab,    "MOTION",      "Zero-Cal Level + IMU", COL_GREEN},
    {AppId::Settings,  "SETUP & HELP","5 Faces, Theme, Wi-Fi",COL_CYAN},
    {AppId::PwrSys,    "HARDWARE",    "Battery + I2C + Buzz", COL_AMBER},
    {AppId::Toolkit,   "OPS & TOOLS", "WoL + BTC + Smart+2FA",COL_RED},
    {AppId::FileVault, "FILES",       "Vault + Intel + WAV",  COL_CYAN},
};

void onTileClick(lv_event_t *e)
{
    if (UiManager::instance().isNavGuarded()) return;
    if (lv_indev_t *d = lv_indev_active()) lv_indev_wait_release(d);
    auto app = static_cast<AppId>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    UiManager::instance().openApp(app);
}

void onBrightnessChange(lv_event_t *e)
{
    lv_obj_t *slider = static_cast<lv_obj_t *>(lv_event_get_target(e));
    int v = static_cast<int>(lv_slider_get_value(slider));
    BoardHal::instance().setBrightness(v);
}

void onBrightnessRelease(lv_event_t *e)
{
    lv_obj_t *slider = static_cast<lv_obj_t *>(lv_event_get_target(e));
    auto cfg = ConfigStore::instance().get();
    cfg.brightness = static_cast<int>(lv_slider_get_value(slider));
    ConfigStore::instance().update(cfg);
}

} // namespace

AppScreen buildLauncherApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 12, LV_PART_MAIN);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);

    // Brightness Quick Bar
    lv_obj_t *bcard = makeCard(root, SCREEN_W - 24, 52, COL_BORDER);
    lv_obj_set_pos(bcard, 0, 0);
    lv_obj_t *blbl = makeLabel(bcard, "BRIGHTNESS", &lv_font_montserrat_12, COL_MUTED);
    lv_obj_align(blbl, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *slider = lv_slider_create(bcard);
    lv_obj_set_size(slider, 240, 12);
    lv_obj_align(slider, LV_ALIGN_RIGHT_MID, -6, 0);
    lv_slider_set_range(slider, 10, 100);
    lv_slider_set_value(slider, BoardHal::instance().getBrightness(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x1B2738), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(accentPrimary()), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(COL_TEXT), LV_PART_KNOB);
    lv_obj_add_event_cb(slider, onBrightnessChange, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(slider, onBrightnessRelease, LV_EVENT_RELEASED, nullptr);

    // 2-Column App Matrix (10 balanced tiles)
    constexpr int CARD_W = 186;
    constexpr int CARD_H = 82;
    constexpr int GAP_X  = 14;
    constexpr int GAP_Y  = 10;
    int start_y = 62;

    for (size_t i = 0; i < sizeof(TILES) / sizeof(TILES[0]); ++i) {
        int col = static_cast<int>(i % 2);
        int row = static_cast<int>(i / 2);

        lv_obj_t *btn = lv_button_create(root);
        lv_obj_set_size(btn, CARD_W, CARD_H);
        lv_obj_set_pos(btn, col * (CARD_W + GAP_X), start_y + row * (CARD_H + GAP_Y));
        lv_obj_set_style_bg_color(btn, lv_color_hex(COL_CARD), LV_PART_MAIN);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x182538), static_cast<lv_style_selector_t>(LV_PART_MAIN) | LV_STATE_PRESSED);
        lv_obj_set_style_border_color(btn, lv_color_hex(TILES[i].color), LV_PART_MAIN);
        lv_obj_set_style_border_width(btn, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(btn, 12, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(btn, 10, LV_PART_MAIN);
        lv_obj_add_event_cb(btn, onTileClick, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<intptr_t>(TILES[i].id)));

        lv_obj_t *t = makeLabel(btn, TILES[i].title, &lv_font_montserrat_18, TILES[i].color);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 4);

        lv_obj_t *s = makeLabel(btn, TILES[i].sub, &lv_font_montserrat_12, COL_MUTED);
        lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 0, -4);
    }

    return {root, nullptr, nullptr};
}

} // namespace cipher::ui
