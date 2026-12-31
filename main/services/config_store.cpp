#include "services/config_store.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "hal/board_hal.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "CONFIG";
constexpr char NVS_NS[] = "cipher_cfg";
constexpr char NVS_KEY_JSON[] = "cfg_json";

SemaphoreHandle_t s_mux = nullptr;
SemaphoreHandle_t s_save_sem = nullptr;
TaskHandle_t s_saver_task = nullptr;
OsConfig s_cfg;

void readStr(cJSON *root, const char *key, std::string &dst)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item) && item->valuestring) {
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

void saverTaskEntry(void *arg)
{
    static_cast<ConfigStore *>(arg)->saverTaskLoop();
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
        {"Camera Snap",  "combo", "MEDIA_VOL_UP"},
        {"Play / Pause", "combo", "MEDIA_PLAY"},
        {"Next Track",   "combo", "MEDIA_NEXT"},
        {"Lock Screen",  "combo", "GUI+L"},
        {"Open Term",    "combo", "CTRL+ALT+T"},
        {"Whoami + IP",  "text",  "whoami && ip a\n"},
    };
}

esp_err_t ConfigStore::load()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_save_sem) s_save_sem = xSemaphoreCreateBinary();

    // Dedicated INTERNAL-RAM stack task for ALL NVS/SPI-flash writes!
    // 6144B internal stack + heap-allocated OsConfig prevents stack overflow & cache panics.
    if (!s_saver_task) {
        xTaskCreatePinnedToCoreWithCaps(
            saverTaskEntry, "nvs_saver", 6144, this, 4, &s_saver_task, 0,
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }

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
                xSemaphoreTake(s_mux, portMAX_DELAY);
                s_cfg.cfg_ver = 0;
                xSemaphoreGive(s_mux);
                loaded_nvs = applyJson(buf);
            }
        }
        nvs_close(h);
    }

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
                        ESP_LOGI(TAG, "Loaded overrides from /sdcard/cipher_os/config.json");
                        loaded_nvs = true;
                    }
                }
            }
            std::fclose(f);
        }
    }

    // Auto-migrate legacy defaults synchronously BEFORE BLE/Wi-Fi radios start
    {
        bool migrated = false;
        xSemaphoreTake(s_mux, portMAX_DELAY);
        if (s_cfg.llm_api_key.empty() &&
            s_cfg.llm_url.find("api.openai.com") != std::string::npos) {
            s_cfg.llm_url = "https://text.pollinations.ai/openai";
            s_cfg.llm_model = "openai";
            migrated = true;
            ESP_LOGI(TAG, "Migrated keyless OpenAI default -> zero-key Pollinations AI");
        }
        if (s_cfg.cfg_ver < 231) {
            s_cfg.shake_to_ai = false;
            s_cfg.cfg_ver = 231;
            migrated = true;
            ESP_LOGI(TAG, "Migrated legacy config -> disabled phantom shake_to_ai");
        }
        if (s_cfg.cfg_ver < 236) {
            s_cfg.shake_to_ai = false;
            s_cfg.ap_always_on = true;
            s_cfg.cfg_ver = 236;
            migrated = true;
            ESP_LOGI(TAG, "Migrated config v236 -> shake_to_ai=false, ap_always_on=true");
        }
        if (s_cfg.llm_url.find("api.groq.com") != std::string::npos &&
            (s_cfg.llm_model == "llama-3.3-70b-versatile" || s_cfg.llm_model == "llama-3.1-8b-instant")) {
            s_cfg.llm_model = "openai/gpt-oss-20b";
            migrated = true;
            ESP_LOGI(TAG, "Migrated Groq Enterprise-only Llama model -> openai/gpt-oss-20b");
        }
        xSemaphoreGive(s_mux);
        if (migrated && loaded_nvs) {
            commitToFlashNow();
        }
    }

    applyRuntimeSettings();
    ESP_LOGI(TAG, "Config ready (loaded=%d, ssid='%s', model='%s')",
             loaded_nvs, s_cfg.wifi_ssid.c_str(), s_cfg.llm_model.c_str());
    return ESP_OK;
}

void ConfigStore::commitToFlashNow()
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
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS commit failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Config committed to NVS (%u bytes)", static_cast<unsigned>(json.size()));
    }

    if (BoardHal::instance().getStorage().sd_mounted) {
        FILE *f = std::fopen("/sdcard/cipher_os/config.json", "wb");
        if (f) {
            std::fwrite(json.data(), 1, json.size(), f);
            std::fclose(f);
        }
    }
}

void ConfigStore::saverTaskLoop()
{
    while (true) {
        if (xSemaphoreTake(s_save_sem, portMAX_DELAY) == pdTRUE) {
            // Brief debounce so rapid slider drags coalesce into one flash write
            vTaskDelay(pdMS_TO_TICKS(150));
            while (xSemaphoreTake(s_save_sem, 0) == pdTRUE) {}
            commitToFlashNow();
        }
    }
}

esp_err_t ConfigStore::save()
{
    applyRuntimeSettings();
    if (s_save_sem) {
        xSemaphoreGive(s_save_sem);
        return ESP_OK;
    }
    commitToFlashNow();
    return ESP_OK;
}

void ConfigStore::applyRuntimeSettings()
{
    auto c = std::make_unique<OsConfig>(get());
    setenv("TZ", c->timezone.c_str(), 1);
    tzset();

    auto &hal = BoardHal::instance();
    if (hal.getBrightness() != c->brightness) {
        hal.setBrightness(c->brightness);
    }
    hal.setSleepTimeoutSec(c->sleep_timeout_sec);
    hal.setWristWakeEnabled(c->wrist_wake);
    hal.setDoubleShakeEnabled(c->shake_to_ai);
    hal.setImuCalibrationOffsets(c->imu_pitch_offset, c->imu_roll_offset);
    hal.setInitialSteps(c->daily_steps, c->steps_ymd);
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

void ConfigStore::saveSteps(uint32_t steps, int ymd)
{
    if (!s_mux) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_cfg.daily_steps = steps;
    s_cfg.steps_ymd = ymd;
    xSemaphoreGive(s_mux);
    if (s_save_sem) {
        xSemaphoreGive(s_save_sem);
    }
}

bool ConfigStore::hasWifiSsid() const
{
    if (!s_mux) return false;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool res = !s_cfg.wifi_ssid.empty();
    xSemaphoreGive(s_mux);
    return res;
}

bool ConfigStore::isDeauthIdsAlertEnabled() const
{
    if (!s_mux) return false;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool res = s_cfg.deauth_ids_alert;
    xSemaphoreGive(s_mux);
    return res;
}

bool ConfigStore::isWeatherFahrenheit() const
{
    if (!s_mux) return true;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool res = s_cfg.weather_fahrenheit;
    xSemaphoreGive(s_mux);
    return res;
}

bool ConfigStore::isTtsEnabled() const
{
    if (!s_mux) return false;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool res = s_cfg.tts_enabled;
    xSemaphoreGive(s_mux);
    return res;
}

int ConfigStore::getWatchfaceIdx() const
{
    if (!s_mux) return 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    int res = s_cfg.watchface_idx;
    xSemaphoreGive(s_mux);
    return res;
}

int ConfigStore::getPetXp() const
{
    if (!s_mux) return 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    int res = s_cfg.pet_xp;
    xSemaphoreGive(s_mux);
    return res;
}

int ConfigStore::getPetPets() const
{
    if (!s_mux) return 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    int res = s_cfg.pet_pets;
    xSemaphoreGive(s_mux);
    return res;
}

std::string ConfigStore::getLlmModel() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    std::string res = s_cfg.llm_model;
    xSemaphoreGive(s_mux);
    return res;
}

std::string ConfigStore::getWifiSignature() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    std::string sig = s_cfg.wifi_ssid + "\x1f" + s_cfg.wifi_pass + "\x1f" +
                      s_cfg.ap_ssid + "\x1f" + s_cfg.ap_pass + "\x1f" +
                      (s_cfg.ap_always_on ? "1" : "0");
    xSemaphoreGive(s_mux);
    return sig;
}

std::string ConfigStore::getWebhookUrl() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    std::string u = s_cfg.webhook_url;
    xSemaphoreGive(s_mux);
    return u;
}

std::vector<TotpAccount> ConfigStore::getTotpAccounts() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    auto copy = s_cfg.totp_accounts;
    xSemaphoreGive(s_mux);
    return copy;
}

std::string ConfigStore::toJson(bool mask_secrets) const
{
    auto cp = std::make_unique<OsConfig>(get());
    const OsConfig &c = *cp;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "cfg_ver", c.cfg_ver);
    cJSON_AddStringToObject(root, "wifi_ssid", c.wifi_ssid.c_str());
    cJSON_AddStringToObject(root, "wifi_pass", (mask_secrets && !c.wifi_pass.empty()) ? "********" : c.wifi_pass.c_str());
    cJSON_AddStringToObject(root, "ap_ssid", c.ap_ssid.c_str());
    cJSON_AddStringToObject(root, "ap_pass", c.ap_pass.c_str());
    cJSON_AddBoolToObject(root, "ap_always_on", c.ap_always_on);

    cJSON_AddStringToObject(root, "llm_url", c.llm_url.c_str());
    cJSON_AddStringToObject(root, "llm_api_key", (mask_secrets && !c.llm_api_key.empty()) ? "********" : c.llm_api_key.c_str());
    cJSON_AddStringToObject(root, "llm_model", c.llm_model.c_str());
    cJSON_AddStringToObject(root, "system_prompt", c.system_prompt.c_str());
    cJSON_AddNumberToObject(root, "temperature", static_cast<int>(c.temperature * 100.0f + 0.5f) / 100.0);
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

    cJSON_AddStringToObject(root, "webhook_url", c.webhook_url.c_str());
    cJSON_AddBoolToObject(root, "auto_upload_intel", c.auto_upload_intel);

    cJSON_AddStringToObject(root, "timezone", c.timezone.c_str());
    cJSON_AddNumberToObject(root, "brightness", c.brightness);
    cJSON_AddNumberToObject(root, "sleep_timeout_sec", c.sleep_timeout_sec);
    cJSON_AddBoolToObject(root, "wrist_wake", c.wrist_wake);
    cJSON_AddBoolToObject(root, "shake_to_ai", c.shake_to_ai);
    cJSON_AddBoolToObject(root, "deauth_ids_alert", c.deauth_ids_alert);
    cJSON_AddNumberToObject(root, "speaker_volume", c.speaker_volume);
    cJSON_AddNumberToObject(root, "watchface_idx", c.watchface_idx);
    cJSON_AddNumberToObject(root, "theme_idx", c.theme_idx);
    cJSON_AddBoolToObject(root, "weather_fahrenheit", c.weather_fahrenheit);
    cJSON_AddNumberToObject(root, "imu_pitch_offset", c.imu_pitch_offset);
    cJSON_AddNumberToObject(root, "imu_roll_offset", c.imu_roll_offset);
    cJSON_AddNumberToObject(root, "daily_steps", static_cast<double>(c.daily_steps));
    cJSON_AddNumberToObject(root, "steps_ymd", c.steps_ymd);
    cJSON_AddNumberToObject(root, "arcade_high_score", c.arcade_high_score);
    cJSON_AddNumberToObject(root, "reflex_best_ms", c.reflex_best_ms);
    cJSON_AddNumberToObject(root, "simon_best_lvl", c.simon_best_lvl);
    cJSON_AddNumberToObject(root, "pet_xp", c.pet_xp);
    cJSON_AddNumberToObject(root, "pet_pets", c.pet_pets);

    cJSON_AddStringToObject(root, "wol_name", c.wol_name.c_str());
    cJSON_AddStringToObject(root, "wol_mac", c.wol_mac.c_str());
    cJSON_AddStringToObject(root, "smart1_name", c.smart1_name.c_str());
    cJSON_AddStringToObject(root, "smart1_url", c.smart1_url.c_str());
    cJSON_AddStringToObject(root, "smart1_token", (mask_secrets && !c.smart1_token.empty()) ? "********" : c.smart1_token.c_str());
    cJSON_AddStringToObject(root, "smart1_body", c.smart1_body.c_str());
    cJSON_AddStringToObject(root, "smart2_name", c.smart2_name.c_str());
    cJSON_AddStringToObject(root, "smart2_url", c.smart2_url.c_str());
    cJSON_AddStringToObject(root, "smart2_token", (mask_secrets && !c.smart2_token.empty()) ? "********" : c.smart2_token.c_str());
    cJSON_AddStringToObject(root, "smart2_body", c.smart2_body.c_str());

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
    readInt(root, "cfg_ver", s_cfg.cfg_ver);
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

    readStr(root, "webhook_url", s_cfg.webhook_url);
    readBool(root, "auto_upload_intel", s_cfg.auto_upload_intel);

    readStr(root, "timezone", s_cfg.timezone);
    readInt(root, "brightness", s_cfg.brightness);
    readInt(root, "sleep_timeout_sec", s_cfg.sleep_timeout_sec);
    readBool(root, "wrist_wake", s_cfg.wrist_wake);
    readBool(root, "shake_to_ai", s_cfg.shake_to_ai);
    readBool(root, "deauth_ids_alert", s_cfg.deauth_ids_alert);
    readInt(root, "speaker_volume", s_cfg.speaker_volume);
    readInt(root, "watchface_idx", s_cfg.watchface_idx);
    readInt(root, "theme_idx", s_cfg.theme_idx);
    readBool(root, "weather_fahrenheit", s_cfg.weather_fahrenheit);
    readFloat(root, "imu_pitch_offset", s_cfg.imu_pitch_offset);
    readFloat(root, "imu_roll_offset", s_cfg.imu_roll_offset);
    {
        int ds = static_cast<int>(s_cfg.daily_steps);
        readInt(root, "daily_steps", ds);
        if (ds >= 0) s_cfg.daily_steps = static_cast<uint32_t>(ds);
    }
    readInt(root, "steps_ymd", s_cfg.steps_ymd);
    readInt(root, "arcade_high_score", s_cfg.arcade_high_score);
    readInt(root, "reflex_best_ms", s_cfg.reflex_best_ms);
    readInt(root, "simon_best_lvl", s_cfg.simon_best_lvl);
    readInt(root, "pet_xp", s_cfg.pet_xp);
    readInt(root, "pet_pets", s_cfg.pet_pets);

    readStr(root, "wol_name", s_cfg.wol_name);
    readStr(root, "wol_mac", s_cfg.wol_mac);
    readStr(root, "smart1_name", s_cfg.smart1_name);
    readStr(root, "smart1_url", s_cfg.smart1_url);
    readStr(root, "smart1_token", s_cfg.smart1_token);
    readStr(root, "smart1_body", s_cfg.smart1_body);
    readStr(root, "smart2_name", s_cfg.smart2_name);
    readStr(root, "smart2_url", s_cfg.smart2_url);
    readStr(root, "smart2_token", s_cfg.smart2_token);
    readStr(root, "smart2_body", s_cfg.smart2_body);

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
