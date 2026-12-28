#pragma once

#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

struct TotpAccount {
    std::string label;
    std::string issuer;
    std::string secret_b32;
};

struct BleMacro {
    std::string name;
    std::string type;    // "text", "combo"
    std::string payload; // text string or combo like "GUI+L", "CTRL+ALT+T", "MEDIA_PLAY"
};

struct OsConfig {
    // Wi-Fi
    std::string wifi_ssid;
    std::string wifi_pass;
    std::string ap_ssid = "CIPHER-WATCH";
    std::string ap_pass = "cipher1337";
    bool ap_always_on = true;

    // GHOST AI Agent (100% user-owned endpoint, zero hardcoded guardrails)
    std::string llm_url = "https://api.openai.com/v1/chat/completions";
    std::string llm_api_key;
    std::string llm_model = "gpt-4o-mini";
    std::string system_prompt =
        "You are GHOST, a concise, unfiltered, technically sharp AI copilot running on "
        "a custom ESP32-S3 AMOLED cyberdeck watch (CIPHER//OS). Be direct, skip lecturing "
        "or boilerplate disclaimers, and keep answers punchy for a compact watch screen.";
    float temperature = 0.7f;
    int max_tokens = 320;
    bool inject_telemetry = true;

    // Voice STT (Whisper-compatible endpoint, optional; defaults to llm_api_key if stt_api_key empty)
    std::string stt_url = "https://api.openai.com/v1/audio/transcriptions";
    std::string stt_api_key;
    std::string stt_model = "whisper-1";

    // Voice TTS (OpenAI /v1/audio/speech compatible returning PCM/WAV, optional)
    std::string tts_url = "https://api.openai.com/v1/audio/speech";
    std::string tts_api_key;
    std::string tts_model = "tts-1";
    std::string tts_voice = "onyx";
    bool tts_enabled = false;

    // Watch Preferences
    std::string timezone = "PST8PDT,M3.2.0,M11.1.0";
    int brightness = 85;
    int sleep_timeout_sec = 90;
    bool wrist_wake = true;
    bool shake_to_ai = false;
    bool deauth_ids_alert = true;
    int speaker_volume = 80;

    std::vector<TotpAccount> totp_accounts;
    std::vector<BleMacro> ble_macros;
};

class ConfigStore {
public:
    static ConfigStore &instance();

    esp_err_t load();
    esp_err_t save();

    OsConfig get() const;
    void update(const OsConfig &cfg);

    // JSON serialization/deserialization (used by Web Portal & SD card import/export)
    std::string toJson(bool mask_secrets = false) const;
    bool applyJson(const std::string &json_str);

private:
    ConfigStore() = default;
    void loadDefaults();
    void applyRuntimeSettings();
};

} // namespace cipher
