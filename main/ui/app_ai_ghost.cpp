#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <string>

#include "hal/board_hal.hpp"
#include "services/ai_agent.hpp"
#include "services/audio_engine.hpp"
#include "services/config_store.hpp"
#include "services/wifi_recon.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_status_lbl = nullptr;
lv_obj_t *s_model_lbl = nullptr;
lv_obj_t *s_chat_lbl = nullptr;
lv_obj_t *s_chat_box = nullptr;
lv_obj_t *s_vu_bar = nullptr;
lv_obj_t *s_talk_btn = nullptr;
lv_obj_t *s_talk_lbl = nullptr;
lv_obj_t *s_tts_lbl = nullptr;
lv_obj_t *s_kb_panel = nullptr;
lv_obj_t *s_ta = nullptr;

std::string s_last_rendered;

void refreshAiUi(lv_timer_t *)
{
    if (!s_status_lbl) return;
    auto st = AiAgent::instance().getStatus();
    auto ws = WifiRecon::instance().getStatus();
    auto cfg = ConfigStore::instance().get();

    uint32_t col = COL_GREEN;
    std::string header = st.status_text;
    if (st.state == AiState::Idle && !ws.sta_connected) {
        col = COL_AMBER;
        header = "SETUP WI-FI FIRST";
    } else if (st.state == AiState::Recording) {
        col = COL_RED;
        header = "LISTENING...";
    } else if (st.state == AiState::Thinking || st.state == AiState::Transcribing) {
        col = COL_AMBER;
    } else if (st.state == AiState::Speaking) {
        col = COL_CYAN;
    } else if (st.state == AiState::Error) {
        col = COL_RED;
    }

    lv_label_set_text(s_status_lbl, header.c_str());
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(col), LV_PART_MAIN);
    if (s_tts_lbl) {
        lv_label_set_text(s_tts_lbl, cfg.tts_enabled ? "VOICE: ON" : "VOICE: OFF");
    }

    if (st.state == AiState::Recording) {
        int lvl = static_cast<int>(AudioEngine::instance().getLiveMicLevel() * 100.0f);
        lv_bar_set_value(s_vu_bar, lvl, LV_ANIM_OFF);
        lv_label_set_text(s_talk_lbl, "LISTENING... TAP TO SEND");
        lv_obj_set_style_bg_color(s_talk_btn, lv_color_hex(0x3B0A17), LV_PART_MAIN);
        lv_obj_set_style_border_color(s_talk_btn, lv_color_hex(COL_RED), LV_PART_MAIN);
    } else {
        lv_bar_set_value(s_vu_bar, 0, LV_ANIM_OFF);
        lv_label_set_text(s_talk_lbl, ws.sta_connected ? "TAP TO TALK" : "OPEN SETUP GUIDE");
        lv_obj_set_style_bg_color(s_talk_btn, lv_color_hex(ws.sta_connected ? 0x170E28 : 0x241B08), LV_PART_MAIN);
        lv_obj_set_style_border_color(s_talk_btn, lv_color_hex(ws.sta_connected ? COL_PURPLE : COL_AMBER), LV_PART_MAIN);
    }

    auto hist = AiAgent::instance().getHistory();
    std::string transcript;
    if (hist.empty() && st.last_error.empty()) {
        if (!ws.sta_connected) {
            transcript =
                "CONNECT YOUR OWN AI BRAIN:\n\n"
                "1. Join Wi-Fi: CIPHER-WATCH\n"
                "   Password:   cipher1337\n\n"
                "2. Open browser: http://192.168.4.1\n\n"
                "3. Save your Wi-Fi + pick any AI\n"
                "   (Ollama on PC, OpenRouter, Groq,\n"
                "   or OpenAI) + your own prompt!";
        } else {
            transcript =
                "GHOST AI is online (" + cfg.llm_model + ").\n\n"
                "Tap [TAP TO TALK] to speak with the watch mic, or tap [Type] to send a text prompt.";
        }
    } else {
        for (const auto &m : hist) {
            transcript += (m.role == "user") ? "YOU:\n" : "GHOST:\n";
            transcript += m.content + "\n\n";
        }
        if (!st.last_error.empty()) {
            transcript += "ERROR: " + st.last_error + "\n";
        }
    }

    if (transcript != s_last_rendered) {
        s_last_rendered = transcript;
        lv_label_set_text(s_chat_lbl, transcript.c_str());
        lv_obj_scroll_to_y(s_chat_box, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

void onTalkClick(lv_event_t *)
{
    if (!WifiRecon::instance().getStatus().sta_connected) {
        BoardHal::instance().haptic(HapticPattern::Click);
        UiManager::instance().openApp(AppId::Settings);
        return;
    }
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

void onToggleTts(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    auto cfg = ConfigStore::instance().get();
    cfg.tts_enabled = !cfg.tts_enabled;
    ConfigStore::instance().update(cfg);
    UiManager::instance().showToast(cfg.tts_enabled ? "Speaker replies ON" : "Speaker replies OFF", COL_CYAN);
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
    s_talk_btn = s_talk_lbl = s_tts_lbl = s_kb_panel = s_ta = nullptr;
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

    // Header row
    s_status_lbl = makeLabel(root, "READY", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_set_pos(s_status_lbl, 2, 0);

    s_model_lbl = makeLabel(root, cfg.llm_model.c_str(), &lv_font_montserrat_12, COL_MUTED);
    lv_obj_align(s_model_lbl, LV_ALIGN_TOP_RIGHT, -2, 2);

    // Chat / Setup Box
    s_chat_box = lv_obj_create(root);
    lv_obj_set_size(s_chat_box, SCREEN_W - 20, 212);
    lv_obj_set_pos(s_chat_box, 0, 22);
    lv_obj_set_style_bg_color(s_chat_box, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_chat_box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_chat_box, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s_chat_box, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_chat_box, 12, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_chat_box, LV_DIR_VER);

    s_chat_lbl = makeLabel(s_chat_box, "", &lv_font_montserrat_16, COL_TEXT);
    lv_obj_set_width(s_chat_lbl, SCREEN_W - 48);
    lv_label_set_long_mode(s_chat_lbl, LV_LABEL_LONG_WRAP);

    // Live Mic Meter
    s_vu_bar = lv_bar_create(root);
    lv_obj_set_size(s_vu_bar, SCREEN_W - 20, 7);
    lv_obj_set_pos(s_vu_bar, 0, 240);
    lv_bar_set_range(s_vu_bar, 0, 100);
    lv_obj_set_style_bg_color(s_vu_bar, lv_color_hex(0x162030), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_vu_bar, lv_color_hex(COL_PURPLE), LV_PART_INDICATOR);

    // 3 Clear, Self-Explanatory Buttons
    lv_obj_t *b_type = makeButton(root, "Type", 122, 42, COL_CYAN, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_type, 0, 254);
    lv_obj_add_event_cb(b_type, onToggleKb, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_tts = lv_button_create(root);
    lv_obj_set_size(b_tts, 126, 42);
    lv_obj_set_pos(b_tts, 132, 254);
    lv_obj_set_style_bg_color(b_tts, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_tts, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_tts, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b_tts, 10, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(b_tts, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(b_tts, onToggleTts, LV_EVENT_CLICKED, nullptr);
    s_tts_lbl = makeLabel(b_tts, cfg.tts_enabled ? "VOICE: ON" : "VOICE: OFF", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_center(s_tts_lbl);

    lv_obj_t *b_clr = makeButton(root, "New Chat", 122, 42, COL_MUTED, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_clr, 268, 254);
    lv_obj_add_event_cb(b_clr, onClearClick, LV_EVENT_CLICKED, nullptr);

    // Primary Voice Button (inset clear of curved bottom corners)
    s_talk_btn = lv_button_create(root);
    lv_obj_set_size(s_talk_btn, SCREEN_W - 44, 78);
    lv_obj_align(s_talk_btn, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_color(s_talk_btn, lv_color_hex(0x170E28), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_talk_btn, lv_color_hex(COL_PURPLE), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_talk_btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_talk_btn, 14, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(s_talk_btn, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(s_talk_btn, onTalkClick, LV_EVENT_CLICKED, nullptr);

    s_talk_lbl = makeLabel(s_talk_btn, "TAP TO TALK", &lv_font_montserrat_20, COL_TEXT);
    lv_obj_center(s_talk_lbl);

    // On-Screen Keyboard Overlay
    s_kb_panel = lv_obj_create(root);
    lv_obj_set_size(s_kb_panel, SCREEN_W - 8, BODY_H - 8);
    lv_obj_align(s_kb_panel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_kb_panel, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_kb_panel, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_kb_panel, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_kb_panel, 6, LV_PART_MAIN);
    lv_obj_add_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);

    s_ta = lv_textarea_create(s_kb_panel);
    lv_obj_set_size(s_ta, SCREEN_W - 28, 96);
    lv_obj_align(s_ta, LV_ALIGN_TOP_MID, 0, 2);
    lv_textarea_set_placeholder_text(s_ta, "Ask GHOST anything...");
    lv_obj_set_style_bg_color(s_ta, lv_color_hex(0x0E1624), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_ta, &lv_font_montserrat_16, LV_PART_MAIN);

    lv_obj_t *kb = lv_keyboard_create(s_kb_panel);
    lv_obj_set_size(kb, SCREEN_W - 22, 260);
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
