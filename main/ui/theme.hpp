#pragma once

#include <atomic>
#include <cstdint>
#include "lvgl.h"

namespace cipher::ui {

// True-black AMOLED Cyberdeck Palette
constexpr uint32_t COL_BG       = 0x000000; // True black (0mW AMOLED pixels)
constexpr uint32_t COL_CARD     = 0x0B1018;
constexpr uint32_t COL_CARD_ALT = 0x111927;
constexpr uint32_t COL_BORDER   = 0x1E2D42;
constexpr uint32_t COL_CYAN     = 0x00F0FF;
constexpr uint32_t COL_GREEN    = 0x00FF88;
constexpr uint32_t COL_AMBER    = 0xFFB000;
constexpr uint32_t COL_RED      = 0xFF2A55;
constexpr uint32_t COL_PURPLE   = 0xB86BFF;
constexpr uint32_t COL_TEXT     = 0xEAF4FF;
constexpr uint32_t COL_MUTED    = 0x7A8FA8;

constexpr int SCREEN_W      = 410;
constexpr int SCREEN_H      = 502;
constexpr int SAFE_TOP      = 20;  // Clear top curved AMOLED bezel
constexpr int SAFE_BOT      = 24;  // Clear bottom curved AMOLED bezel
constexpr int STATUS_BAR_H  = 38;
constexpr int BODY_H        = SCREEN_H - SAFE_TOP - STATUS_BAR_H - SAFE_BOT; // 420px

inline std::atomic<int> &activeThemeStorage()
{
    static std::atomic<int> idx{0};
    return idx;
}

inline void setThemeIdx(int idx)
{
    if (idx < 0 || idx > 3) idx = 0;
    activeThemeStorage().store(idx);
}

inline int getThemeIdx()
{
    return activeThemeStorage().load();
}

inline const char *themeName(int idx)
{
    switch (idx) {
        case 1: return "MATRIX EMERALD";
        case 2: return "CRIMSON GHOST";
        case 3: return "ULTRAVIOLET";
        default: return "CYBER CYAN";
    }
}

inline uint32_t accentPrimary()
{
    switch (activeThemeStorage().load()) {
        case 1: return 0x00FF77;
        case 2: return 0xFF2A55;
        case 3: return 0xC46BFF;
        default: return COL_CYAN;
    }
}

inline uint32_t accentSecondary()
{
    switch (activeThemeStorage().load()) {
        case 1: return 0x88FFBB;
        case 2: return 0xFFB000;
        case 3: return 0x00F0FF;
        default: return COL_GREEN;
    }
}

inline lv_obj_t *makeLabel(lv_obj_t *parent, const char *text,
                           const lv_font_t *font = &lv_font_montserrat_16,
                           uint32_t color = COL_TEXT)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), LV_PART_MAIN);
    return lbl;
}

inline lv_obj_t *makeCard(lv_obj_t *parent, int w, int h, uint32_t border_col = COL_BORDER)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_size(card, w, h);
    lv_obj_set_style_bg_color(card, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(card, lv_color_hex(border_col), LV_PART_MAIN);
    lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(card, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(card, 10, LV_PART_MAIN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    return card;
}

inline lv_obj_t *makeButton(lv_obj_t *parent, const char *text, int w, int h,
                            uint32_t accent = COL_CYAN, uint32_t bg = COL_CARD_ALT,
                            const lv_font_t *font = &lv_font_montserrat_16)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(btn, lv_color_hex(accent), LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(btn, 10, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(btn, lv_color_hex(accent), static_cast<lv_style_selector_t>(LV_PART_MAIN) | LV_STATE_PRESSED);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, lv_color_hex(accent), LV_PART_MAIN);
    lv_obj_center(lbl);
    return btn;
}

} // namespace cipher::ui
