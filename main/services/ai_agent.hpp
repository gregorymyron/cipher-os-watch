#pragma once

#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

struct ChatMessage {
    std::string role;    // "user" or "assistant"
    std::string content;
};

enum class AiState {
    Idle,
    Recording,
    Transcribing,
    Thinking,
    Speaking,
    Error,
};

struct AiStatus {
    AiState state = AiState::Idle;
    std::string status_text = "READY";
    std::string last_user;
    std::string last_reply;
    std::string last_error;
};

class AiAgent {
public:
    static AiAgent &instance();

    esp_err_t init();

    // Async text query (runs in PSRAM-backed worker task so UI stays buttery smooth)
    esp_err_t sendTextAsync(const std::string &prompt);

    // Push-to-Talk voice workflow: startRecording -> stopAndProcessVoiceAsync
    esp_err_t startVoiceRecord();
    esp_err_t stopVoiceAndQueryAsync();
    void cancelVoiceRecord();

    // Synchronous text query (used by USB CLI & Web API)
    std::string querySync(const std::string &prompt, std::string *err_out = nullptr);

    AiStatus getStatus() const;
    std::vector<ChatMessage> getHistory() const;
    void clearHistory();

private:
    AiAgent() = default;
    std::string buildSystemPrompt(const std::string &user_text) const;
    std::string transcribeWav(const std::vector<uint8_t> &wav, std::string &err_out);
    std::string chatCompletion(const std::string &user_text, std::string &err_out);
    std::string querySyncInternal(const std::string &prompt, std::string *err_out);
    void speakReplyIfEnabled(const std::string &reply_text);
    void appendHistory(const std::string &role, const std::string &content);
    void setState(AiState st, const std::string &msg);
};

} // namespace cipher
