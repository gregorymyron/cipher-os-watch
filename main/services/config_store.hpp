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
    int cfg_ver = 236;

    // Wi-Fi
    std::string wifi_ssid;
    std::string wifi_pass;
    std::string ap_ssid = "CIPHER-WATCH";
    std::string ap_pass = "cipher1337";
    bool ap_always_on = true;

    // GHOST AI Agent (100% user-owned endpoint, defaults to zero-key Pollinations OpenAI-compatible!)
    std::string llm_url = "https://text.pollinations.ai/openai";
    std::string llm_api_key;
    std::string llm_model = "openai";
    std::string system_prompt =
        "You are GHOST, a concise, unfiltered, technically sharp AI copilot running on "
        "a custom ESP32-S3 AMOLED cyberdeck watch (CIPHER//OS). Be direct, skip lecturing "
        "or boilerplate disclaimers, and keep answers punchy for a compact watch screen.";
    float temperature = 0.7f;
    int max_tokens = 320;
    bool inject_telemetry = true;

    // Voice STT (Whisper-compatible)
    std::string stt_url = "https://api.openai.com/v1/audio/transcriptions";
    std::string stt_api_key;
    std::string stt_model = "whisper-1";

    // Voice TTS (OpenAI /v1/audio/speech compatible returning PCM/WAV)
    std::string tts_url = "https://api.openai.com/v1/audio/speech";
    std::string tts_api_key;
    std::string tts_model = "tts-1";
    std::string tts_voice = "onyx";
    bool tts_enabled = false;

    // Auto-Upload Intel Pipeline (Discord Webhook, ntfy.sh, or Custom JSON HTTP POST)
    std::string webhook_url;
    bool auto_upload_intel = true;

    // Watch Preferences & Appearance
    std::string timezone = "PST8PDT,M3.2.0,M11.1.0";
    int brightness = 85;
    int sleep_timeout_sec = 90;
    bool wrist_wake = true;
    bool shake_to_ai = false;
    bool deauth_ids_alert = true;
    int speaker_volume = 80;
    int watchface_idx = 0;   // 0=CyberHUD, 1=Analog, 2=MatrixRain, 3=MoonOrrery, 4=Ghostgotchi
    int theme_idx = 0;       // 0=Cyan, 1=Emerald, 2=Crimson, 3=Ultraviolet
    bool weather_fahrenheit = true;

    // Persistent IMU Level Calibration, Daily Steps, Arcade High Scores & Ghostgotchi Pet
    float imu_pitch_offset = 0.0f;
    float imu_roll_offset = 0.0f;
    uint32_t daily_steps = 0;
    int steps_ymd = 0;
    int arcade_high_score = 0;
    int reflex_best_ms = 0;
    int simon_best_lvl = 0;
    int pet_xp = 0;
    int pet_pets = 0;

    // Wake-on-LAN + Smart Home / Webhook Quick Triggers
    std::string wol_name = "Home PC";
    std::string wol_mac;
    std::string smart1_name = "Lights Toggle";
    std::string smart1_url;
    std::string smart1_token;
    std::string smart1_body;
    std::string smart2_name = "Scene 2";
    std::string smart2_url;
    std::string smart2_token;
    std::string smart2_body;

    std::vector<TotpAccount> totp_accounts;
    std::vector<BleMacro> ble_macros;
};

class ConfigStore {
public:
    static ConfigStore &instance();

    esp_err_t load();
    // Thread-safe & PSRAM-stack-safe: dispatches NVS write to a dedicated internal-RAM saver task
    esp_err_t save();

    OsConfig get() const;
    void update(const OsConfig &cfg);
    void saveSteps(uint32_t steps, int ymd);

    // Zero-stack-overhead helpers for event handlers & LVGL refresh timers
    bool hasWifiSsid() const;
    bool isDeauthIdsAlertEnabled() const;
    bool isWeatherFahrenheit() const;
    bool isTtsEnabled() const;
    int getWatchfaceIdx() const;
    int getPetXp() const;
    int getPetPets() const;
    std::string getLlmModel() const;
    std::string getWifiSignature() const;
    std::string getWebhookUrl() const;
    std::vector<TotpAccount> getTotpAccounts() const;

    std::string toJson(bool mask_secrets = false) const;
    bool applyJson(const std::string &json_str);

    // Internal-RAM saver task loop (never call directly)
    void saverTaskLoop();

private:
    ConfigStore() = default;
    void loadDefaults();
    void applyRuntimeSettings();
    void commitToFlashNow();
};

} // namespace cipher
