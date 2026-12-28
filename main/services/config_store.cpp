#include "services/config_store.hpp"

#include <cstdlib>
#include <cstdio>
#include <cstring>

#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "hal/board_hal.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "CONFIG";
constexpr char NVS_NS[] = "cipher_cfg";
constexpr char NVS_KEY_JSON[] = "cfg_json";

SemaphoreHandle_t s_mux = nullptr;
OsConfig s_cfg;

void readStr(cJSON *root, const char *key, std::string &dst)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item) && item->valuestring) {
        // Ignore masked placeholder so saving partial forms never wipes keys
        if (std::strcmp(item->valuestring, "********") != 0) {
            dst = item->valuestring;
        }
    }
}

void readBool(cJSON *root, const char *key, bool &dst)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsBool(item)) {
        dst = cJSON_IsTrue(item);
    }
}

void readInt(cJSON *root, const char *key, int &dst)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsNumber(item)) {
        dst = item->valueint;
    }
}

void readFloat(cJSON *root, const char *key, float &dst)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsNumber(item)) {
        dst = static_cast<float>(item->valuedouble);
    }
}

} // namespace

ConfigStore &ConfigStore::instance()
{
    static ConfigStore inst;
    return inst;
}

void ConfigStore::loadDefaults()
{
    s_cfg = OsConfig{};
    s_cfg.totp_accounts = {
        {"Demo Vault", "CIPHER", "JBSWY3DPEHPK3PXP"},
    };
    s_cfg.ble_macros = {
        {"Lock Screen",  "combo", "GUI+L"},
        {"Open Term",    "combo", "CTRL+ALT+T"},
        {"Play/Pause",   "combo", "MEDIA_PLAY"},
        {"Vol Up",       "combo", "MEDIA_VOL_UP"},
        {"Vol Down",     "combo", "MEDIA_VOL_DN"},
        {"Whoami + IP",  "text",  "whoami && ip a\n"},
    };
}

esp_err_t ConfigStore::load()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    xSemaphoreTake(s_mux, portMAX_DELAY);
    loadDefaults();
    xSemaphoreGive(s_mux);

    bool loaded_nvs = false;
    nvs_handle_t h = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t required = 0;
        if (nvs_get_str(h, NVS_KEY_JSON, nullptr, &required) == ESP_OK && required > 2) {
            std::string buf(required, '\0');
            if (nvs_get_str(h, NVS_KEY_JSON, buf.data(), &required) == ESP_OK) {
                loaded_nvs = applyJson(buf);
            }
        }
        nvs_close(h);
    }

    // Also check SD card override file: /sdcard/cipher_os/config.json
    if (BoardHal::instance().getStorage().sd_mounted) {
        FILE *f = std::fopen("/sdcard/cipher_os/config.json", "rb");
        if (f) {
            std::fseek(f, 0, SEEK_END);
            long sz = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (sz > 2 && sz < 32768) {
                std::string sd_json(static_cast<size_t>(sz), '\0');
                if (std::fread(sd_json.data(), 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz)) {
                    if (applyJson(sd_json)) {
                        ESP_LOGI(TAG, "Loaded config overrides from /sdcard/cipher_os/config.json");
                        loaded_nvs = true;
                    }
                }
            }
            std::fclose(f);
        }
    }

    applyRuntimeSettings();
    ESP_LOGI(TAG, "Config ready (loaded=%d, ssid='%s', llm_model='%s')",
             loaded_nvs, s_cfg.wifi_ssid.c_str(), s_cfg.llm_model.c_str());
    return ESP_OK;
}

esp_err_t ConfigStore::save()
{
    std::string json = toJson(false);

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, NVS_KEY_JSON, json.c_str());
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }

    // Mirror to SD card if mounted for easy offline editing
    if (BoardHal::instance().getStorage().sd_mounted) {
        FILE *f = std::fopen("/sdcard/cipher_os/config.json", "wb");
        if (f) {
            std::fwrite(json.data(), 1, json.size(), f);
            std::fclose(f);
        }
    }

    applyRuntimeSettings();
    return err;
}

void ConfigStore::applyRuntimeSettings()
{
    OsConfig c = get();
    setenv("TZ", c.timezone.c_str(), 1);
    tzset();

    auto &hal = BoardHal::instance();
    hal.setBrightness(c.brightness);
    hal.setSleepTimeoutSec(c.sleep_timeout_sec);
    hal.setWristWakeEnabled(c.wrist_wake);
    hal.setDoubleShakeEnabled(c.shake_to_ai);
}

OsConfig ConfigStore::get() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    OsConfig copy = s_cfg;
    xSemaphoreGive(s_mux);
    return copy;
}

void ConfigStore::update(const OsConfig &cfg)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_cfg = cfg;
    xSemaphoreGive(s_mux);
    save();
}

std::string ConfigStore::toJson(bool mask_secrets) const
{
    OsConfig c = get();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "wifi_ssid", c.wifi_ssid.c_str());
    cJSON_AddStringToObject(root, "wifi_pass", (mask_secrets && !c.wifi_pass.empty()) ? "********" : c.wifi_pass.c_str());
    cJSON_AddStringToObject(root, "ap_ssid", c.ap_ssid.c_str());
    cJSON_AddStringToObject(root, "ap_pass", c.ap_pass.c_str());
    cJSON_AddBoolToObject(root, "ap_always_on", c.ap_always_on);

    cJSON_AddStringToObject(root, "llm_url", c.llm_url.c_str());
    cJSON_AddStringToObject(root, "llm_api_key", (mask_secrets && !c.llm_api_key.empty()) ? "********" : c.llm_api_key.c_str());
    cJSON_AddStringToObject(root, "llm_model", c.llm_model.c_str());
    cJSON_AddStringToObject(root, "system_prompt", c.system_prompt.c_str());
    cJSON_AddNumberToObject(root, "temperature", c.temperature);
    cJSON_AddNumberToObject(root, "max_tokens", c.max_tokens);
    cJSON_AddBoolToObject(root, "inject_telemetry", c.inject_telemetry);

    cJSON_AddStringToObject(root, "stt_url", c.stt_url.c_str());
    cJSON_AddStringToObject(root, "stt_api_key", (mask_secrets && !c.stt_api_key.empty()) ? "********" : c.stt_api_key.c_str());
    cJSON_AddStringToObject(root, "stt_model", c.stt_model.c_str());

    cJSON_AddStringToObject(root, "tts_url", c.tts_url.c_str());
    cJSON_AddStringToObject(root, "tts_api_key", (mask_secrets && !c.tts_api_key.empty()) ? "********" : c.tts_api_key.c_str());
    cJSON_AddStringToObject(root, "tts_model", c.tts_model.c_str());
    cJSON_AddStringToObject(root, "tts_voice", c.tts_voice.c_str());
    cJSON_AddBoolToObject(root, "tts_enabled", c.tts_enabled);

    cJSON_AddStringToObject(root, "timezone", c.timezone.c_str());
    cJSON_AddNumberToObject(root, "brightness", c.brightness);
    cJSON_AddNumberToObject(root, "sleep_timeout_sec", c.sleep_timeout_sec);
    cJSON_AddBoolToObject(root, "wrist_wake", c.wrist_wake);
    cJSON_AddBoolToObject(root, "shake_to_ai", c.shake_to_ai);
    cJSON_AddBoolToObject(root, "deauth_ids_alert", c.deauth_ids_alert);
    cJSON_AddNumberToObject(root, "speaker_volume", c.speaker_volume);

    cJSON *totp_arr = cJSON_AddArrayToObject(root, "totp_accounts");
    for (const auto &acc : c.totp_accounts) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "label", acc.label.c_str());
        cJSON_AddStringToObject(o, "issuer", acc.issuer.c_str());
        cJSON_AddStringToObject(o, "secret_b32", mask_secrets ? "********" : acc.secret_b32.c_str());
        cJSON_AddItemToArray(totp_arr, o);
    }

    cJSON *mac_arr = cJSON_AddArrayToObject(root, "ble_macros");
    for (const auto &m : c.ble_macros) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", m.name.c_str());
        cJSON_AddStringToObject(o, "type", m.type.c_str());
        cJSON_AddStringToObject(o, "payload", m.payload.c_str());
        cJSON_AddItemToArray(mac_arr, o);
    }

    char *raw = cJSON_PrintUnformatted(root);
    std::string out = raw ? raw : "{}";
    if (raw) cJSON_free(raw);
    cJSON_Delete(root);
    return out;
}

bool ConfigStore::applyJson(const std::string &json_str)
{
    cJSON *root = cJSON_Parse(json_str.c_str());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return false;
    }

    xSemaphoreTake(s_mux, portMAX_DELAY);
    readStr(root, "wifi_ssid", s_cfg.wifi_ssid);
    readStr(root, "wifi_pass", s_cfg.wifi_pass);
    readStr(root, "ap_ssid", s_cfg.ap_ssid);
    readStr(root, "ap_pass", s_cfg.ap_pass);
    readBool(root, "ap_always_on", s_cfg.ap_always_on);

    readStr(root, "llm_url", s_cfg.llm_url);
    readStr(root, "llm_api_key", s_cfg.llm_api_key);
    readStr(root, "llm_model", s_cfg.llm_model);
    readStr(root, "system_prompt", s_cfg.system_prompt);
    readFloat(root, "temperature", s_cfg.temperature);
    readInt(root, "max_tokens", s_cfg.max_tokens);
    readBool(root, "inject_telemetry", s_cfg.inject_telemetry);

    readStr(root, "stt_url", s_cfg.stt_url);
    readStr(root, "stt_api_key", s_cfg.stt_api_key);
    readStr(root, "stt_model", s_cfg.stt_model);

    readStr(root, "tts_url", s_cfg.tts_url);
    readStr(root, "tts_api_key", s_cfg.tts_api_key);
    readStr(root, "tts_model", s_cfg.tts_model);
    readStr(root, "tts_voice", s_cfg.tts_voice);
    readBool(root, "tts_enabled", s_cfg.tts_enabled);

    readStr(root, "timezone", s_cfg.timezone);
    readInt(root, "brightness", s_cfg.brightness);
    readInt(root, "sleep_timeout_sec", s_cfg.sleep_timeout_sec);
    readBool(root, "wrist_wake", s_cfg.wrist_wake);
    readBool(root, "shake_to_ai", s_cfg.shake_to_ai);
    readBool(root, "deauth_ids_alert", s_cfg.deauth_ids_alert);
    readInt(root, "speaker_volume", s_cfg.speaker_volume);

    cJSON *totp_arr = cJSON_GetObjectItemCaseSensitive(root, "totp_accounts");
    if (cJSON_IsArray(totp_arr)) {
        std::vector<TotpAccount> next;
        cJSON *el = nullptr;
        cJSON_ArrayForEach(el, totp_arr) {
            if (!cJSON_IsObject(el)) continue;
            TotpAccount acc;
            readStr(el, "label", acc.label);
            readStr(el, "issuer", acc.issuer);
            readStr(el, "secret_b32", acc.secret_b32);
            if (!acc.label.empty() && !acc.secret_b32.empty()) {
                next.push_back(std::move(acc));
            }
        }
        if (!next.empty()) {
            s_cfg.totp_accounts = std::move(next);
        }
    }

    cJSON *mac_arr = cJSON_GetObjectItemCaseSensitive(root, "ble_macros");
    if (cJSON_IsArray(mac_arr)) {
        std::vector<BleMacro> next;
        cJSON *el = nullptr;
        cJSON_ArrayForEach(el, mac_arr) {
            if (!cJSON_IsObject(el)) continue;
            BleMacro m;
            readStr(el, "name", m.name);
            readStr(el, "type", m.type);
            readStr(el, "payload", m.payload);
            if (!m.name.empty() && !m.payload.empty()) {
                next.push_back(std::move(m));
            }
        }
        if (!next.empty()) {
            s_cfg.ble_macros = std::move(next);
        }
    }

    xSemaphoreGive(s_mux);
    cJSON_Delete(root);
    return true;
}

} // namespace cipher
