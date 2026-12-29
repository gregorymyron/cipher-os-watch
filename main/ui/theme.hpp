#pragma once

#include <atomic>
#include <cstdint>
#include "lvgl.h"

namespace cipher::ui {

// True-black AMOLED Cyberdeck Palette (high-contrast for 315 PPI 2.06" display)
constexpr uint32_t COL_BG       = 0x000000; // True black (0mW AMOLED pixels)
constexpr uint32_t COL_CARD     = 0x0B1018;
constexpr uint32_t COL_CARD_ALT = 0x111A29;
constexpr uint32_t COL_BORDER   = 0x22344D;
constexpr uint32_t COL_CYAN     = 0x00F0FF;
constexpr uint32_t COL_GREEN    = 0x00FF88;
constexpr uint32_t COL_AMBER    = 0xFFB000;
constexpr uint32_t COL_RED      = 0xFF2A55;
constexpr uint32_t COL_PURPLE   = 0xB86BFF;
constexpr uint32_t COL_TEXT     = 0xF0F6FF;
constexpr uint32_t COL_MUTED    = 0x9BB0C8; // Boosted contrast for small AMOLED legibility

// Display Geometry & Curved-Bezel Safe Zones (410x502, ~315 PPI)
constexpr int SCREEN_W      = 410;
constexpr int SCREEN_H      = 502;
constexpr int SAFE_TOP      = 24;  // Clear top curved AMOLED bezel
constexpr int SAFE_BOT      = 28;  // Clear bottom curved AMOLED bezel
constexpr int SAFE_SIDE     = 14;  // Minimum side inset
constexpr int SAFE_CORNER   = 26;  // Bottom/top corner horizontal inset
constexpr int STATUS_BAR_H  = 48;  // Comfortable touch height for < Back & ? Help
constexpr int BODY_H        = SCREEN_H - SAFE_TOP - STATUS_BAR_H - SAFE_BOT; // 402px
constexpr int CONTENT_W     = SCREEN_W - 2 * SAFE_SIDE; // 382px

// Semantic 315-PPI Typography Scale (strictly >=16px everywhere)
inline const lv_font_t *fontCaption() { return &lv_font_montserrat_16; }
inline const lv_font_t *fontBody()    { return &lv_font_montserrat_18; }
inline const lv_font_t *fontBtn()     { return &lv_font_montserrat_20; }
inline const lv_font_t *fontTitle()   { return &lv_font_montserrat_22; }
inline const lv_font_t *fontMetric()  { return &lv_font_montserrat_28; }
inline const lv_font_t *fontHeroSm()  { return &lv_font_montserrat_36; }
inline const lv_font_t *fontHero()    { return &lv_font_montserrat_48; }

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
                           const lv_font_t *font = &lv_font_montserrat_18,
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
    lv_obj_set_style_pad_all(card, 12, LV_PART_MAIN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    return card;
}

inline lv_obj_t *makeButton(lv_obj_t *parent, const char *text, int w, int h,
                            uint32_t accent = COL_CYAN, uint32_t bg = COL_CARD_ALT,
                            const lv_font_t *font = &lv_font_montserrat_18)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(btn, lv_color_hex(accent), LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(btn, 12, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(btn, lv_color_hex(accent), static_cast<lv_style_selector_t>(LV_PART_MAIN) | LV_STATE_PRESSED);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, lv_color_hex(accent), LV_PART_MAIN);
    lv_obj_center(lbl);
    return btn;
}

inline void setTabActive(lv_obj_t *btn, bool active, uint32_t accent)
{
    if (!btn) return;
    lv_obj_set_style_bg_color(btn, lv_color_hex(active ? 0x162A3E : COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(btn, lv_color_hex(active ? accent : COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, active ? 2 : 1, LV_PART_MAIN);
    lv_obj_t *lbl = lv_obj_get_child(btn, 0);
    if (lbl) {
        lv_obj_set_style_text_color(lbl, lv_color_hex(active ? COL_TEXT : COL_MUTED), LV_PART_MAIN);
    }
}

inline void styleKeyboard(lv_obj_t *kb)
{
    if (!kb) return;
    lv_obj_set_style_bg_color(kb, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_border_width(kb, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(kb, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(kb, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(kb, lv_color_hex(0x131E2E), LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, lv_color_hex(COL_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_text_font(kb, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, 8, LV_PART_ITEMS);
}

inline bool isUserTouchingOrScrolling(lv_obj_t *scroll_box = nullptr)
{
    for (lv_indev_t *d = lv_indev_get_next(nullptr); d != nullptr; d = lv_indev_get_next(d)) {
        if (lv_indev_get_state(d) == LV_INDEV_STATE_PRESSED) return true;
    }
    if (scroll_box && lv_obj_is_scrolling(scroll_box)) return true;
    return false;
}

} // namespace cipher::ui
