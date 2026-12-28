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
lv_obj_t *s_cancel_btn = nullptr;
lv_obj_t *s_tts_lbl = nullptr;
lv_obj_t *s_kb_panel = nullptr;
lv_obj_t *s_ta = nullptr;

std::string s_last_rendered;

void openKeyboard()
{
    if (!s_kb_panel) return;
    if (AudioEngine::instance().isVoiceCapturing()) {
        AiAgent::instance().cancelVoiceRecord();
    }
    lv_obj_remove_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_kb_panel);
    if (s_ta) {
        lv_obj_add_state(s_ta, LV_STATE_FOCUSED);
    }
}

void closeKeyboard()
{
    if (s_kb_panel) {
        lv_obj_add_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

void sendTypedPrompt()
{
    if (!s_ta) return;
    const char *txt = lv_textarea_get_text(s_ta);
    if (txt && txt[0] != '\0') {
        BoardHal::instance().haptic(HapticPattern::Click);
        esp_err_t err = AiAgent::instance().sendTextAsync(txt);
        if (err == ESP_OK) {
            lv_textarea_set_text(s_ta, "");
            closeKeyboard();
        } else {
            UiManager::instance().showToast("GHOST busy — wait a moment", COL_AMBER);
        }
    } else {
        UiManager::instance().showToast("Type a message first", COL_AMBER);
    }
}

void refreshAiUi(lv_timer_t *)
{
    if (!s_status_lbl) return;
    auto st = AiAgent::instance().getStatus();
    auto ws = WifiRecon::instance().getStatus();
    auto cfg = ConfigStore::instance().get();
    bool capturing = AudioEngine::instance().isVoiceCapturing();

    // If audio capture ended cleanly (e.g. hit 14s max limit) while state was Recording, submit it!
    if (st.state == AiState::Recording && !capturing) {
        std::string aerr = AudioEngine::instance().getLastError();
        if (!aerr.empty()) {
            AiAgent::instance().cancelVoiceRecord();
            UiManager::instance().showToast(aerr, COL_RED);
        } else {
            // Reached 14s buffer cap -> process automatically
            AiAgent::instance().stopVoiceAndQueryAsync();
        }
        st = AiAgent::instance().getStatus();
    }

    uint32_t col = COL_GREEN;
    std::string header = st.status_text;
    if (st.state == AiState::Idle && !ws.sta_connected) {
        col = COL_AMBER;
        header = "JOIN WI-FI FIRST";
    } else if (st.state == AiState::Recording) {
        col = COL_RED;
        uint32_t ms = AudioEngine::instance().getVoiceElapsedMs();
        char hbuf[40];
        std::snprintf(hbuf, sizeof(hbuf), "MIC LIVE  %.1fs / 14s", ms / 1000.0f);
        header = hbuf;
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
        lv_label_set_text(s_tts_lbl, cfg.tts_enabled ? "VOICE ON" : "VOICE OFF");
    }

    if (st.state == AiState::Recording) {
        int lvl = static_cast<int>(AudioEngine::instance().getLiveMicLevel() * 100.0f);
        uint32_t ms = AudioEngine::instance().getVoiceElapsedMs();
        lv_bar_set_value(s_vu_bar, lvl, LV_ANIM_OFF);
        char bbuf[40];
        std::snprintf(bbuf, sizeof(bbuf), "STOP & SEND (%.1fs)", ms / 1000.0f);
        lv_label_set_text(s_talk_lbl, bbuf);
        lv_obj_set_size(s_talk_btn, SCREEN_W - 134, 68);
        lv_obj_align(s_talk_btn, LV_ALIGN_BOTTOM_LEFT, 12, -4);
        lv_obj_set_style_bg_color(s_talk_btn, lv_color_hex(0x3B0A17), LV_PART_MAIN);
        lv_obj_set_style_border_color(s_talk_btn, lv_color_hex(COL_RED), LV_PART_MAIN);
        if (s_cancel_btn) lv_obj_remove_flag(s_cancel_btn, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_bar_set_value(s_vu_bar, 0, LV_ANIM_OFF);
        if (s_cancel_btn) lv_obj_add_flag(s_cancel_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(s_talk_btn, SCREEN_W - 44, 68);
        lv_obj_align(s_talk_btn, LV_ALIGN_BOTTOM_MID, 0, -4);
        if (st.state == AiState::Thinking || st.state == AiState::Transcribing) {
            lv_label_set_text(s_talk_lbl, st.status_text.c_str());
            lv_obj_set_style_bg_color(s_talk_btn, lv_color_hex(0x241B08), LV_PART_MAIN);
            lv_obj_set_style_border_color(s_talk_btn, lv_color_hex(COL_AMBER), LV_PART_MAIN);
        } else {
            lv_label_set_text(s_talk_lbl, ws.sta_connected ? "TAP TO TALK" : "SETUP WI-FI");
            lv_obj_set_style_bg_color(s_talk_btn, lv_color_hex(ws.sta_connected ? 0x170E28 : 0x241B08), LV_PART_MAIN);
            lv_obj_set_style_border_color(s_talk_btn, lv_color_hex(ws.sta_connected ? COL_PURPLE : COL_AMBER), LV_PART_MAIN);
        }
    }

    auto hist = AiAgent::instance().getHistory();
    std::string transcript;
    if (hist.empty() && st.last_error.empty()) {
        if (!ws.sta_connected) {
            transcript =
                "WI-FI NOT CONNECTED\n\n"
                "Tap [SETUP WI-FI] below, or connect over Bluetooth via the Companion Deck.\n\n"
                "Once online, FREE AI chat works immediately with ZERO API key!";
        } else {
            transcript =
                "GHOST//AI ONLINE (" + cfg.llm_model + ")\n\n"
                "- Tap [Type] for FREE zero-key AI chat + 1-tap quick prompts.\n"
                "- Tap [TAP TO TALK] to record voice (stays open until you tap STOP).";
        }
    } else {
        for (const auto &m : hist) {
            transcript += (m.role == "user") ? "YOU:\n" : "GHOST:\n";
            transcript += m.content + "\n\n";
        }
        if (!st.last_error.empty()) {
            transcript += "NOTE: " + st.last_error + "\n";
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
    if (UiManager::instance().isNavGuarded()) return;
    if (!WifiRecon::instance().getStatus().sta_connected) {
        BoardHal::instance().haptic(HapticPattern::Click);
        UiManager::instance().openApp(AppId::WifiRecon);
        return;
    }
    if (AudioEngine::instance().isVoiceCapturing() || AiAgent::instance().getStatus().state == AiState::Recording) {
        esp_err_t err = AiAgent::instance().stopVoiceAndQueryAsync();
        if (err == ESP_ERR_INVALID_ARG) {
            // Debounce ignored (tapped < 650ms after start)
            return;
        }
        BoardHal::instance().haptic(HapticPattern::DoubleClick);
    } else {
        esp_err_t err = AiAgent::instance().startVoiceRecord();
        if (err != ESP_OK) {
            std::string aerr = AudioEngine::instance().getLastError();
            UiManager::instance().showToast(aerr.empty() ? "GHOST busy — wait" : aerr, COL_RED);
        }
    }
}

void onCancelRecClick(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    AiAgent::instance().cancelVoiceRecord();
    UiManager::instance().showToast("Recording cancelled", COL_MUTED);
}

void onToggleTts(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    auto cfg = ConfigStore::instance().get();
    cfg.tts_enabled = !cfg.tts_enabled;
    ConfigStore::instance().update(cfg);
    UiManager::instance().showToast(cfg.tts_enabled ? "Speaker replies ON" : "Speaker replies OFF", COL_CYAN);
}

void onClearClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    AiAgent::instance().clearHistory();
    s_last_rendered.clear();
    refreshAiUi(nullptr);
    UiManager::instance().showToast("New chat ready", COL_GREEN);
}

void onTypeClick(lv_event_t *)
{
    if (UiManager::instance().isNavGuarded()) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    openKeyboard();
}

void onQuickPromptClick(lv_event_t *e)
{
    if (UiManager::instance().isNavGuarded()) return;
    const char *prompt = static_cast<const char *>(lv_event_get_user_data(e));
    if (!prompt) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    if (!WifiRecon::instance().getStatus().sta_connected) {
        UiManager::instance().showToast("Join Wi-Fi first", COL_AMBER);
        return;
    }
    if (AiAgent::instance().sendTextAsync(prompt) == ESP_OK) {
        closeKeyboard();
        UiManager::instance().showToast("Sent to GHOST...", COL_PURPLE);
    } else {
        UiManager::instance().showToast("GHOST busy — wait", COL_AMBER);
    }
}

void onKbSendBtn(lv_event_t *)
{
    sendTypedPrompt();
}

void onKbCloseBtn(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    closeKeyboard();
}

void onKbEvent(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        sendTypedPrompt();
    } else if (code == LV_EVENT_CANCEL) {
        closeKeyboard();
    }
}

void onExitAi()
{
    AiAgent::instance().cancelVoiceRecord();
    s_status_lbl = s_model_lbl = s_chat_lbl = s_chat_box = s_vu_bar = nullptr;
    s_talk_btn = s_talk_lbl = s_cancel_btn = s_tts_lbl = s_kb_panel = s_ta = nullptr;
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

    // Chat / Transcript Box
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

    // Live Mic VU Meter
    s_vu_bar = lv_bar_create(root);
    lv_obj_set_size(s_vu_bar, SCREEN_W - 20, 7);
    lv_obj_set_pos(s_vu_bar, 0, 240);
    lv_bar_set_range(s_vu_bar, 0, 100);
    lv_obj_set_style_bg_color(s_vu_bar, lv_color_hex(0x162030), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_vu_bar, lv_color_hex(COL_PURPLE), LV_PART_INDICATOR);

    // 3 Large, High-Contrast Control Buttons
    lv_obj_t *b_type = makeButton(root, "Type", 122, 46, COL_CYAN, 0x0A1B26, &lv_font_montserrat_16);
    lv_obj_set_pos(b_type, 0, 254);
    lv_obj_add_event_cb(b_type, onTypeClick, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *b_tts = lv_button_create(root);
    lv_obj_set_size(b_tts, 126, 46);
    lv_obj_set_pos(b_tts, 132, 254);
    lv_obj_set_style_bg_color(b_tts, lv_color_hex(COL_CARD_ALT), LV_PART_MAIN);
    lv_obj_set_style_border_color(b_tts, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(b_tts, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b_tts, 10, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(b_tts, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(b_tts, onToggleTts, LV_EVENT_CLICKED, nullptr);
    s_tts_lbl = makeLabel(b_tts, cfg.tts_enabled ? "VOICE ON" : "VOICE OFF", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_center(s_tts_lbl);

    lv_obj_t *b_clr = makeButton(root, "New Chat", 122, 46, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_14);
    lv_obj_set_pos(b_clr, 268, 254);
    lv_obj_add_event_cb(b_clr, onClearClick, LV_EVENT_CLICKED, nullptr);

    // Primary Voice Button (inset clear of curved bottom corners)
    s_talk_btn = lv_button_create(root);
    lv_obj_set_size(s_talk_btn, SCREEN_W - 44, 68);
    lv_obj_align(s_talk_btn, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_color(s_talk_btn, lv_color_hex(0x170E28), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_talk_btn, lv_color_hex(COL_PURPLE), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_talk_btn, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_talk_btn, 14, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(s_talk_btn, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(s_talk_btn, onTalkClick, LV_EVENT_CLICKED, nullptr);

    s_talk_lbl = makeLabel(s_talk_btn, "TAP TO TALK", &lv_font_montserrat_20, COL_TEXT);
    lv_obj_center(s_talk_lbl);

    // Cancel Recording Button (shown beside STOP & SEND while mic is active)
    s_cancel_btn = makeButton(root, "CANCEL", 96, 68, COL_MUTED, 0x1A1116, &lv_font_montserrat_14);
    lv_obj_align(s_cancel_btn, LV_ALIGN_BOTTOM_RIGHT, -12, -4);
    lv_obj_add_event_cb(s_cancel_btn, onCancelRecClick, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(s_cancel_btn, LV_OBJ_FLAG_HIDDEN);

    // On-Screen Keyboard + Quick Prompts Overlay (fits cleanly inside root content area 390x396)
    s_kb_panel = lv_obj_create(root);
    lv_obj_set_size(s_kb_panel, SCREEN_W - 20, BODY_H - 20);
    lv_obj_align(s_kb_panel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_kb_panel, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_kb_panel, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_kb_panel, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_kb_panel, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_kb_panel, 6, LV_PART_MAIN);
    lv_obj_clear_flag(s_kb_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_kb_panel, LV_OBJ_FLAG_HIDDEN);

    // Top Action Row inside Keyboard Overlay: [CLOSE]  [Quick Prompts]  [SEND]
    lv_obj_t *kb_close = makeButton(s_kb_panel, "X CLOSE", 90, 34, COL_RED, 0x240C12, &lv_font_montserrat_12);
    lv_obj_set_pos(kb_close, 0, 0);
    lv_obj_add_event_cb(kb_close, onKbCloseBtn, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *kb_title = makeLabel(s_kb_panel, "ASK GHOST//AI", &lv_font_montserrat_14, COL_CYAN);
    lv_obj_align(kb_title, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t *kb_send = makeButton(s_kb_panel, "SEND >", 96, 34, COL_GREEN, 0x0A2418, &lv_font_montserrat_14);
    lv_obj_align(kb_send, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(kb_send, onKbSendBtn, LV_EVENT_CLICKED, nullptr);

    // 3 One-Tap Quick Prompts
    static constexpr const char *QP1 = "Give me a quick 2-sentence status brief on my watch telemetry, weather, and BTC price.";
    static constexpr const char *QP2 = "Tell me one clever, slightly edgy hacker joke in 2 lines.";
    static constexpr const char *QP3 = "Summarize my nearby Wi-Fi & Bluetooth radar findings in 2 bullets.";

    lv_obj_t *q1 = makeButton(s_kb_panel, "Brief Me", 118, 30, COL_PURPLE, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(q1, 0, 40);
    lv_obj_add_event_cb(q1, onQuickPromptClick, LV_EVENT_CLICKED, const_cast<char *>(QP1));

    lv_obj_t *q2 = makeButton(s_kb_panel, "Tell Joke", 118, 30, COL_AMBER, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(q2, 126, 40);
    lv_obj_add_event_cb(q2, onQuickPromptClick, LV_EVENT_CLICKED, const_cast<char *>(QP2));

    lv_obj_t *q3 = makeButton(s_kb_panel, "RF Intel", 118, 30, COL_GREEN, COL_CARD_ALT, &lv_font_montserrat_12);
    lv_obj_set_pos(q3, 252, 40);
    lv_obj_add_event_cb(q3, onQuickPromptClick, LV_EVENT_CLICKED, const_cast<char *>(QP3));

    s_ta = lv_textarea_create(s_kb_panel);
    lv_obj_set_size(s_ta, SCREEN_W - 36, 56);
    lv_obj_set_pos(s_ta, 0, 76);
    lv_textarea_set_placeholder_text(s_ta, "Type message or tap quick prompt...");
    lv_obj_set_style_bg_color(s_ta, lv_color_hex(0x0E1624), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_ta, lv_color_hex(COL_CYAN), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_ta, &lv_font_montserrat_14, LV_PART_MAIN);

    lv_obj_t *kb = lv_keyboard_create(s_kb_panel);
    lv_obj_set_size(kb, SCREEN_W - 36, 232);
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
