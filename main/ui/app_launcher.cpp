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
    {AppId::AiGhost,   "GHOST AI",  "AI + Voice",       COL_PURPLE},
    {AppId::ReconFeed, "RECON",     "Pipe + Intel",     COL_CYAN},
    {AppId::WifiRecon, "WI-FI",     "Join + Guard",     COL_GREEN},
    {AppId::BleRadar,  "RADAR",     "Phones + BT",      COL_AMBER},
    {AppId::ImuLab,    "STEPS",     "Steps + Level",    COL_GREEN},
    {AppId::Arcade,    "ARCADE",    "3 Mini Games",     COL_RED},
    {AppId::AudioLab,  "AUDIO",     "Mic + Synth",      COL_CYAN},
    {AppId::Toolkit,   "TOOLS",     "2FA + Crypto",     COL_RED},
    {AppId::PwrSys,    "SYSTEM",    "Power + I2C",      COL_AMBER},
    {AppId::FileVault, "FILES",     "WAV + Logs",       COL_CYAN},
    {AppId::Settings,  "SETUP",     "Faces + Wi-Fi",    COL_CYAN},
};

void onTileClick(lv_event_t *e)
{
    if (UiManager::instance().isNavGuarded()) return;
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
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_top(root, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(root, 32, LV_PART_MAIN);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);

    // Brightness Quick Bar
    lv_obj_t *bcard = makeCard(root, CONTENT_W, 58, COL_BORDER);
    lv_obj_set_pos(bcard, 0, 0);
    lv_obj_t *blbl = makeLabel(bcard, "BRIGHT", fontCaption(), COL_MUTED);
    lv_obj_align(blbl, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *slider = lv_slider_create(bcard);
    lv_obj_set_size(slider, 246, 16);
    lv_obj_align(slider, LV_ALIGN_RIGHT_MID, -6, 0);
    lv_slider_set_range(slider, 10, 100);
    lv_slider_set_value(slider, BoardHal::instance().getBrightness(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x1B2738), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(accentPrimary()), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(COL_TEXT), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, onBrightnessChange, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(slider, onBrightnessRelease, LV_EVENT_RELEASED, nullptr);

    // 2-Column App Matrix (10 big readable tiles: 20px title + 16px plain-English subtitle)
    constexpr int CARD_W = 185;
    constexpr int CARD_H = 92;
    constexpr int GAP_X  = 12;
    constexpr int GAP_Y  = 12;
    int start_y = 70;

    for (size_t i = 0; i < sizeof(TILES) / sizeof(TILES[0]); ++i) {
        int col = static_cast<int>(i % 2);
        int row = static_cast<int>(i / 2);

        lv_obj_t *btn = lv_button_create(root);
        lv_obj_set_size(btn, CARD_W, CARD_H);
        lv_obj_set_pos(btn, col * (CARD_W + GAP_X), start_y + row * (CARD_H + GAP_Y));
        lv_obj_set_style_bg_color(btn, lv_color_hex(COL_CARD), LV_PART_MAIN);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x182538), static_cast<lv_style_selector_t>(LV_PART_MAIN) | LV_STATE_PRESSED);
        lv_obj_set_style_border_color(btn, lv_color_hex(TILES[i].color), LV_PART_MAIN);
        lv_obj_set_style_border_width(btn, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(btn, 14, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(btn, 12, LV_PART_MAIN);
        lv_obj_add_event_cb(btn, onTileClick, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<intptr_t>(TILES[i].id)));

        lv_obj_t *t = makeLabel(btn, TILES[i].title, fontBtn(), TILES[i].color);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 4);

        lv_obj_t *s = makeLabel(btn, TILES[i].sub, fontCaption(), COL_MUTED);
        lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 0, -4);
    }

    return {root, nullptr, nullptr};
}

} // namespace cipher::ui
