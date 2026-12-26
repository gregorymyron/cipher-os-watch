#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "hal/board_hal.hpp"
#include "services/ai_agent.hpp"
#include "services/audio_engine.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_status_lbl = nullptr;
lv_obj_t *s_model_lbl = nullptr;
lv_obj_t *s_chat_lbl = nullptr;
lv_obj_t *s_chat_box = nullptr;
lv_obj_t *s_vu_bar = nullptr;
lv_obj_t *s_ptt_btn = nullptr;
lv_obj_t *s_ptt_lbl = nullptr;
lv_obj_t *s_kb_panel = nullptr;
lv_obj_t *s_ta = nullptr;

std::string s_last_rendered;

void refreshAiUi(lv_timer_t *)
{
    if (!s_status_lbl) return;
    auto st = AiAgent::instance().getStatus();

    uint32_t col = COL_GREEN;
    if (st.state == AiState::Recording) col = COL_RED;
    else if (st.state == AiState::Thinking || st.state == AiState::Transcribing) col = COL_AMBER;
    else if (st.state == AiState::Speaking) col = COL_CYAN;
    else if (st.state == AiState::Error) col = COL_RED;

    lv_label_set_text(s_status_lbl, st.status_text.c_str());
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(col), LV_PART_MAIN);

    if (st.state == AiState::Recording) {
        int lvl = static_cast<int>(AudioEngine::instance().getLiveMicLevel() * 100.0f);
        lv_bar_set_value(s_vu_bar, lvl, LV_ANIM_OFF);
        lv_label_set_text(s_ptt_lbl, "STOP & SEND");
        lv_obj_set_style_border_color(s_ptt_btn, lv_color_hex(COL_RED), LV_PART_MAIN);
    } else {
        lv_bar_set_value(s_vu_bar, 0, LV_ANIM_OFF);
        lv_label_set_text(s_ptt_lbl, "TAP TO SPEAK (PTT)");
        lv_obj_set_style_border_color(s_ptt_btn, lv_color_hex(COL_PURPLE), LV_PART_MAIN);
    }

    // Build chat transcript string
    auto hist = AiAgent::instance().getHistory();
    std::string transcript;
    if (hist.empty() && st.last_error.empty()) {
        transcript = "GHOST//AI ready.\nZero hardcoded guardrails — point to your own Ollama, OpenRouter, Groq, or OpenAI endpoint via Web Deck (192.168.4.1).\n\nTap PTT to talk or use quick prompts below.";
    } else {
        for (const auto &m : hist) {
            transcript += (m.role == "user") ? "> YOU: " : "GHOST: ";
            transcript += m.content + "\n\n";
        }
        if (!st.last_error.empty()) {
            transcript += "[ERR] " + st.last_error + "\n";
        }
    }

    if (transcript != s_last_rendered) {
        s_last_rendered = transcript;
        lv_label_set_text(s_chat_lbl, transcript.c_str());
        lv_obj_scroll_to_y(s_chat_box, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

void onPttClick(lv_event_t *)
{
    if (AudioEngine::instance().isVoiceCapturing()) {
        BoardHal::instance().haptic(HapticPattern::DoubleClick);
        AiAgent::instance().stopVoiceAndQueryAsync();
    } else {
        esp_err_t err = AiAgent::instance().startVoiceRecord();
        if (err != ESP_OK) {
            UiManager::instance().showToast("Mic busy or unavailable", COL_RED);
        }
    }
}

void onPresetClick(lv_event_t *e)
{
    const char *prompt = static_cast<const char *>(lv_event_get_user_data(e));
    BoardHal::instance().haptic(HapticPattern::Click);
    AiAgent::instance().sendTextAsync(prompt);
}

void onClearClick(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    AiAgent::instance().clearHistory();
    s_last_rendered.clear();
}

void onToggleKb(lv_event_t *)
{
    if (!s_kb_panel) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    if (lv_obj_has_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

void onKbEvent(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        const char *txt = lv_textarea_get_text(s_ta);
        if (txt && txt[0] != '\0') {
            AiAgent::instance().sendTextAsync(txt);
            lv_textarea_set_text(s_ta, "");
        }
        lv_obj_add_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);
    } else if (code == LV_EVENT_CANCEL) {
        lv_obj_add_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

void onExitAi()
{
    AiAgent::instance().cancelVoiceRecord();
    s_status_lbl = s_model_lbl = s_chat_lbl = s_chat_box = s_vu_bar = nullptr;
    s_ptt_btn = s_ptt_lbl = s_kb_panel = s_ta = nullptr;
    s_last_rendered.clear();
}

} // namespace

AppScreen buildAiGhostApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 10, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    auto cfg = ConfigStore::instance().get();

    // Header status row
    s_status_lbl = makeLabel(root, "READY", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_set_pos(s_status_lbl, 2, 0);

    s_model_lbl = makeLabel(root, cfg.llm_model.c_str(), &lv_font_montserrat_12, COL_MUTED);
    lv_obj_align(s_model_lbl, LV_ALIGN_TOP_RIGHT, -2, 2);

    // Scrollable terminal transcript
    s_chat_box = lv_obj_create(root);
    lv_obj_set_size(s_chat_box, SCREEN_W - 20, 254);
    lv_obj_set_pos(s_chat_box, 0, 22);
    lv_obj_set_style_bg_color(s_chat_box, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_chat_box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_chat_box, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s_chat_box, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_chat_box, 10, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_chat_box, LV_DIR_VER);

    s_chat_lbl = makeLabel(s_chat_box, "", &lv_font_montserrat_14, COL_TEXT);
    lv_obj_set_width(s_chat_lbl, SCREEN_W - 44);
    lv_label_set_long_mode(s_chat_lbl, LV_LABEL_LONG_WRAP);

    // Live Mic VU Bar
    s_vu_bar = lv_bar_create(root);
    lv_obj_set_size(s_vu_bar, SCREEN_W - 20, 8);
    lv_obj_set_pos(s_vu_bar, 0, 282);
    lv_bar_set_range(s_vu_bar, 0, 100);
    lv_obj_set_style_bg_color(s_vu_bar, lv_color_hex(0x162030), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_vu_bar, lv_color_hex(COL_PURPLE), LV_PART_INDICATOR);

    // Quick preset chips row
    lv_obj_t *p1 = makeButton(root, "BRIEF", 88, 36, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(p1, 0, 298);
    lv_obj_add_event_cb(p1, onPresetClick, LV_EVENT_CLICKED,
                        const_cast<char *>("Give me a 3-bullet status brief using my live watch telemetry."));

    lv_obj_t *p2 = makeButton(root, "RF TIPS", 92, 36, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(p2, 96, 298);
    lv_obj_add_event_cb(p2, onPresetClick, LV_EVENT_CLICKED,
                        const_cast<char *>("Analyze my Wi-Fi and BLE telemetry and suggest quick RF recon checks."));

    lv_obj_t *p3 = makeButton(root, "TYPE", 92, 36, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(p3, 196, 298);
    lv_obj_add_event_cb(p3, onToggleKb, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *p4 = makeButton(root, "CLEAR", 92, 36, COL_RED, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(p4, 296, 298);
    lv_obj_add_event_cb(p4, onClearClick, LV_EVENT_CLICKED, nullptr);

    // Big PTT Voice Button
    s_ptt_btn = lv_button_create(root);
    lv_obj_set_size(s_ptt_btn, SCREEN_W - 20, 92);
    lv_obj_set_pos(s_ptt_btn, 0, 344);
    lv_obj_set_style_bg_color(s_ptt_btn, lv_color_hex(0x170E28), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_ptt_btn, lv_color_hex(COL_PURPLE), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_ptt_btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ptt_btn, 14, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(s_ptt_btn, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(s_ptt_btn, onPttClick, LV_EVENT_CLICKED, nullptr);

    s_ptt_lbl = makeLabel(s_ptt_btn, "TAP TO SPEAK (PTT)", &lv_font_montserrat_20, COL_TEXT);
    lv_obj_center(s_ptt_lbl);

    // Hidden On-Screen Keyboard Overlay for silent typing
    s_kb_panel = lv_obj_create(root);
    lv_obj_set_size(s_kb_panel, SCREEN_W - 8, BODY_H - 8);
    lv_obj_align(s_kb_panel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_kb_panel, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_kb_panel, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_kb_panel, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_kb_panel, 6, LV_PART_MAIN);
    lv_obj_add_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);

    s_ta = lv_textarea_create(s_kb_panel);
    lv_obj_set_size(s_ta, SCREEN_W - 28, 120);
    lv_obj_align(s_ta, LV_ALIGN_TOP_MID, 0, 4);
    lv_textarea_set_placeholder_text(s_ta, "Type prompt for GHOST...");
    lv_obj_set_style_bg_color(s_ta, lv_color_hex(0x0E1624), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_ta, &lv_font_montserrat_16, LV_PART_MAIN);

    lv_obj_t *kb = lv_keyboard_create(s_kb_panel);
    lv_obj_set_size(kb, SCREEN_W - 22, 290);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, s_ta);
    lv_obj_add_event_cb(kb, onKbEvent, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(kb, onKbEvent, LV_EVENT_CANCEL, nullptr);

    s_last_rendered.clear();
    refreshAiUi(nullptr);
    lv_timer_t *tmr = lv_timer_create(refreshAiUi, 180, nullptr);
    return {root, tmr, onExitAi};
}

} // namespace cipher::ui
