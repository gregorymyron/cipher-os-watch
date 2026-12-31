#include "services/ai_agent.hpp"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/wifi_recon.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "GHOST_AI";
constexpr size_t MAX_HISTORY_TURNS = 10;

SemaphoreHandle_t s_mux = nullptr;
QueueHandle_t s_job_q = nullptr;
TaskHandle_t s_ai_task = nullptr;
AiStatus s_status = {};
std::vector<ChatMessage> s_history;
std::atomic<bool> s_busy{false};
std::vector<uint8_t> s_pending_wav;
std::atomic<int64_t> s_rec_start_us{0};

struct HttpAccum {
    std::vector<uint8_t> body;
    size_t max_bytes = 512 * 1024;
};

esp_err_t httpEventCb(esp_http_client_event_t *evt)
{
    auto *acc = static_cast<HttpAccum *>(evt->user_data);
    if (evt->event_id == HTTP_EVENT_ON_DATA && acc && evt->data && evt->data_len > 0) {
        if (acc->body.size() + evt->data_len <= acc->max_bytes) {
            const auto *p = static_cast<const uint8_t *>(evt->data);
            acc->body.insert(acc->body.end(), p, p + evt->data_len);
        }
    }
    return ESP_OK;
}

bool isHttpsUrl(const std::string &url)
{
    return url.rfind("https://", 0) == 0;
}

constexpr char HTTP_USER_AGENT[] = "curl/8.7.1";

std::string trimStr(const std::string &s)
{
    size_t b = 0;
    while (b < s.size() && (std::isspace(static_cast<unsigned char>(s[b])) || s[b] == '"' || s[b] == '\'')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (std::isspace(static_cast<unsigned char>(s[e - 1])) || s[e - 1] == '"' || s[e - 1] == '\'')) {
        --e;
    }
    return s.substr(b, e - b);
}

std::string stripThinkTags(std::string s)
{
    while (true) {
        size_t a = s.find("<think>");
        if (a == std::string::npos) break;
        size_t b = s.find("</think>", a);
        if (b == std::string::npos) {
            s.erase(a);
            break;
        }
        s.erase(a, (b + 8) - a);
    }
    size_t p = 0;
    while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
    if (p > 0) s.erase(0, p);
    return s;
}

struct SyncResult {
    SemaphoreHandle_t done_sem = nullptr;
    std::string reply;
    std::string err;
    SyncResult() { done_sem = xSemaphoreCreateBinary(); }
    ~SyncResult() { if (done_sem) vSemaphoreDelete(done_sem); }
};

struct AsyncJob {
    bool is_voice = false;
    std::string text;
    std::shared_ptr<SyncResult> sync_res;
};

void aiWorkerLoop(void *)
{
    auto &ai = AiAgent::instance();
    AsyncJob *job = nullptr;
    while (true) {
        if (xQueueReceive(s_job_q, &job, portMAX_DELAY) != pdTRUE || !job) {
            continue;
        }

        std::string err;
        std::string reply;
        std::string prompt = job->text;

        if (job->is_voice) {
            auto wav = AudioEngine::instance().stopVoiceCaptureAsWav();
            if (wav.empty()) {
                std::string aerr = AudioEngine::instance().getLastError();
                xSemaphoreTake(s_mux, portMAX_DELAY);
                s_status.state = AiState::Error;
                s_status.status_text = aerr.empty() ? "AUDIO TOO SHORT" : "MIC ERROR";
                s_status.last_error = aerr.empty()
                    ? "Speak for at least 1 second before tapping STOP."
                    : aerr;
                xSemaphoreGive(s_mux);
            } else {
                auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
                std::string stt_key = cfgp->stt_api_key.empty() ? cfgp->llm_api_key : cfgp->stt_api_key;
                bool needs_key = (cfgp->stt_url.find("openai.com") != std::string::npos ||
                                  cfgp->stt_url.find("groq.com") != std::string::npos);
                if (needs_key && stt_key.empty()) {
                    float secs = static_cast<float>(wav.size() > 44 ? (wav.size() - 44) : 0) / 32000.0f;
                    char msg[220];
                    std::snprintf(msg, sizeof(msg),
                                  "Mic captured %.1fs OK! Voice-to-Text needs a FREE Groq key (console.groq.com) in Web/BLE Deck — or tap [Type] to chat FREE right now!",
                                  secs);
                    xSemaphoreTake(s_mux, portMAX_DELAY);
                    s_status.state = AiState::Error;
                    s_status.status_text = "MIC OK - NEED STT KEY";
                    s_status.last_error = msg;
                    xSemaphoreGive(s_mux);
                } else {
                    s_pending_wav = std::move(wav);
                    xSemaphoreTake(s_mux, portMAX_DELAY);
                    s_status.state = AiState::Transcribing;
                    s_status.status_text = "TRANSCRIBING...";
                    xSemaphoreGive(s_mux);
                    reply = ai.querySync("__VOICE_WAV_INTERNAL__", &err);
                }
            }
        } else {
            reply = ai.querySync(prompt, &err);
        }

        auto res = job->sync_res;
        delete job;
        job = nullptr;
        if (res) {
            res->reply = std::move(reply);
            res->err = std::move(err);
            if (res->done_sem) xSemaphoreGive(res->done_sem);
        }
        s_busy.store(false);
    }
}

} // namespace

AiAgent &AiAgent::instance()
{
    static AiAgent inst;
    return inst;
}

esp_err_t AiAgent::init()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_job_q) s_job_q = xQueueCreate(3, sizeof(AsyncJob *));
    if (!s_ai_task) {
        // Persistent 16KB PSRAM stack worker (never exits -> zero vTaskDeleteWithCaps abort!)
        xTaskCreatePinnedToCoreWithCaps(
            aiWorkerLoop, "ghost_ai", 16384, nullptr, 3, &s_ai_task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    return ESP_OK;
}

void AiAgent::setState(AiState st, const std::string &msg)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_status.state = st;
    s_status.status_text = msg;
    xSemaphoreGive(s_mux);
}

AiStatus AiAgent::getStatus() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    AiStatus copy = s_status;
    xSemaphoreGive(s_mux);
    return copy;
}

std::vector<ChatMessage> AiAgent::getHistory() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    auto copy = s_history;
    xSemaphoreGive(s_mux);
    return copy;
}

void AiAgent::clearHistory()
{
    if (AudioEngine::instance().isVoiceCapturing()) {
        AudioEngine::instance().stopVoiceCaptureAsWav();
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_history.clear();
    s_status.last_user.clear();
    s_status.last_reply.clear();
    s_status.last_error.clear();
    s_status.state = AiState::Idle;
    s_status.status_text = "READY";
    xSemaphoreGive(s_mux);
}

void AiAgent::appendHistory(const std::string &role, const std::string &content)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_history.push_back({role, content});
    while (s_history.size() > MAX_HISTORY_TURNS * 2) {
        s_history.erase(s_history.begin());
    }
    xSemaphoreGive(s_mux);

    // Offload SPIFFS JSONL write to DataSync's internal-DRAM worker (safe from PSRAM stack!)
    DataSync::instance().logAiTurn(role, content);
}

std::string AiAgent::buildSystemPrompt(const std::string &user_text) const
{
    auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
    std::string sp = cfgp->system_prompt;
    sp += " Reply directly to what the user asks in 1-3 short plain sentences. "
          "NEVER invent fitness, running, heart-rate, calorie, or GPS numbers (this hardware has no heart-rate or GPS sensor).";
    if (!cfgp->inject_telemetry) return sp;

    // Only attach live hardware telemetry if the user actually asks about the watch/sensors/RF/status
    std::string low = user_text;
    for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    bool wants_tele =
        low.find("status") != std::string::npos || low.find("brief") != std::string::npos ||
        low.find("watch") != std::string::npos  || low.find("batt") != std::string::npos ||
        low.find("temp") != std::string::npos   || low.find("wifi") != std::string::npos ||
        low.find("wi-fi") != std::string::npos  || low.find("ble") != std::string::npos ||
        low.find("blue") != std::string::npos   || low.find("radar") != std::string::npos ||
        low.find("phone") != std::string::npos  || low.find("rf") != std::string::npos ||
        low.find("intel") != std::string::npos  || low.find("weather") != std::string::npos ||
        low.find("btc") != std::string::npos    || low.find("crypto") != std::string::npos ||
        low.find("step") != std::string::npos   || low.find("time") != std::string::npos;
    if (!wants_tele) return sp;

    PowerTelemetry p = BoardHal::instance().getPower();
    ImuTelemetry im = BoardHal::instance().getImu();
    time_t now = time(nullptr);
    struct tm t = {};
    localtime_r(&now, &t);

    char tele[512];
    std::snprintf(tele, sizeof(tele),
                  "\n[REAL WATCH TELEMETRY] Time=%04d-%02d-%02d %02d:%02d:%02d | "
                  "Batt=%d%%(%umV,%s,%.1fC) | Steps=%lu | %s | %s | %s",
                  t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec,
                  p.battery_percent, p.battery_mv, p.charge_state, p.die_temp_c,
                  static_cast<unsigned long>(im.steps),
                  WifiRecon::instance().getTelemetrySummary().c_str(),
                  BleRadar::instance().getTelemetrySummary().c_str(),
                  DataSync::instance().getIntelSummaryForAi().c_str());
    sp += tele;
    return sp;
}

std::string AiAgent::transcribeWav(const std::vector<uint8_t> &wav, std::string &err_out)
{
    auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
    const OsConfig &cfg = *cfgp;
    std::string stt_url = trimStr(cfg.stt_url);
    std::string stt_model = trimStr(cfg.stt_model);
    if (stt_url.empty()) {
        err_out = "STT URL not configured";
        return {};
    }
    std::string api_key = trimStr(cfg.stt_api_key.empty() ? cfg.llm_api_key : cfg.stt_api_key);

    const std::string boundary = "----CipherWatchBoundary7MA4YWxk";
    std::string head =
        "--" + boundary + "\r\n"
        "Content-Disposition: form-data; name=\"model\"\r\n\r\n" +
        stt_model + "\r\n"
        "--" + boundary + "\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"voice.wav\"\r\n"
        "Content-Type: audio/wav\r\n\r\n";
    std::string tail = "\r\n--" + boundary + "--\r\n";

    size_t total_len = head.size() + wav.size() + tail.size();
    uint8_t *payload = static_cast<uint8_t *>(heap_caps_malloc(total_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!payload) {
        err_out = "PSRAM alloc failed for STT";
        return {};
    }
    std::memcpy(payload, head.data(), head.size());
    std::memcpy(payload + head.size(), wav.data(), wav.size());
    std::memcpy(payload + head.size() + wav.size(), tail.data(), tail.size());

    HttpAccum acc;
    acc.max_bytes = 64 * 1024;
    esp_http_client_config_t hcfg = {};
    hcfg.url = stt_url.c_str();
    hcfg.method = HTTP_METHOD_POST;
    hcfg.timeout_ms = 25000;
    hcfg.user_agent = HTTP_USER_AGENT;
    hcfg.event_handler = httpEventCb;
    hcfg.user_data = &acc;
    if (isHttpsUrl(stt_url)) {
        hcfg.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t client = esp_http_client_init(&hcfg);
    if (!client) {
        free(payload);
        err_out = "HTTP client init failed";
        return {};
    }

    std::string ctype = "multipart/form-data; boundary=" + boundary;
    esp_http_client_set_header(client, "Content-Type", ctype.c_str());
    esp_http_client_set_header(client, "Accept", "application/json");
    if (!api_key.empty()) {
        std::string auth = "Bearer " + api_key;
        esp_http_client_set_header(client, "Authorization", auth.c_str());
    }
    esp_http_client_set_post_field(client, reinterpret_cast<const char *>(payload), static_cast<int>(total_len));

    esp_err_t err = esp_http_client_perform(client);
    int code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    free(payload);

    std::string body(acc.body.begin(), acc.body.end());
    if (err != ESP_OK || code < 200 || code >= 300) {
        char buf[180];
        if (!body.empty()) {
            std::snprintf(buf, sizeof(buf), "STT HTTP %d: %.120s", code, body.c_str());
        } else {
            std::snprintf(buf, sizeof(buf), "STT HTTP %d (%s)", code, esp_err_to_name(err));
        }
        err_out = buf;
        return {};
    }

    cJSON *root = cJSON_Parse(body.c_str());
    std::string text;
    if (root) {
        cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "text");
        if (cJSON_IsString(t) && t->valuestring) {
            text = t->valuestring;
        }
        cJSON_Delete(root);
    }
    if (text.empty()) {
        err_out = "Empty STT transcript";
    }
    return text;
}

std::string AiAgent::chatCompletion(const std::string &user_text, std::string &err_out)
{
    auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
    const OsConfig &cfg = *cfgp;
    std::string llm_url = trimStr(cfg.llm_url);
    std::string llm_model = trimStr(cfg.llm_model);
    std::string llm_key = trimStr(cfg.llm_api_key);
    if (llm_url.empty()) {
        err_out = "Set LLM URL in Web Deck";
        return {};
    }

    bool is_reasoning_model =
        (llm_model.find("gpt-oss") != std::string::npos ||
         llm_model.find("qwen3") != std::string::npos);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", llm_model.c_str());
    cJSON_AddNumberToObject(root, "temperature", cfg.temperature);
    int out_tokens = cfg.max_tokens > 0 ? cfg.max_tokens : 320;
    if (is_reasoning_model && out_tokens < 640) out_tokens = 640;
    cJSON_AddNumberToObject(root, "max_tokens", out_tokens);
    if (is_reasoning_model) {
        cJSON_AddStringToObject(root, "reasoning_effort", "low");
    }

    cJSON *msgs = cJSON_AddArrayToObject(root, "messages");
    {
        std::string sp = buildSystemPrompt(user_text);
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", "system");
        cJSON_AddStringToObject(m, "content", sp.c_str());
        cJSON_AddItemToArray(msgs, m);
    }

    auto hist = getHistory();
    for (const auto &hm : hist) {
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", hm.role.c_str());
        cJSON_AddStringToObject(m, "content", hm.content.c_str());
        cJSON_AddItemToArray(msgs, m);
    }
    {
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", "user");
        cJSON_AddStringToObject(m, "content", user_text.c_str());
        cJSON_AddItemToArray(msgs, m);
    }

    char *body_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body_str) {
        err_out = "JSON build failed";
        return {};
    }

    HttpAccum acc;
    acc.max_bytes = 128 * 1024;
    esp_http_client_config_t hcfg = {};
    hcfg.url = llm_url.c_str();
    hcfg.method = HTTP_METHOD_POST;
    hcfg.timeout_ms = 35000;
    hcfg.user_agent = HTTP_USER_AGENT;
    hcfg.event_handler = httpEventCb;
    hcfg.user_data = &acc;
    if (isHttpsUrl(llm_url)) {
        hcfg.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t client = esp_http_client_init(&hcfg);
    if (!client) {
        cJSON_free(body_str);
        err_out = "HTTP init failed";
        return {};
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept", "application/json");
    if (!llm_key.empty()) {
        std::string auth = "Bearer " + llm_key;
        esp_http_client_set_header(client, "Authorization", auth.c_str());
    }
    esp_http_client_set_post_field(client, body_str, static_cast<int>(std::strlen(body_str)));

    esp_err_t err = esp_http_client_perform(client);
    int code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    cJSON_free(body_str);

    std::string resp_str(acc.body.begin(), acc.body.end());
    if (err != ESP_OK || code < 200 || code >= 300) {
        if (code == 0) {
            err_out = "Cannot reach " + llm_url + " (" + esp_err_to_name(err) +
                      "). Check Wi-Fi or server IP.";
        } else {
            // Try to extract concise provider error message if JSON
            std::string detail;
            cJSON *ej = cJSON_Parse(resp_str.c_str());
            if (ej) {
                cJSON *eo = cJSON_GetObjectItemCaseSensitive(ej, "error");
                cJSON *em = eo ? cJSON_GetObjectItemCaseSensitive(eo, "message") : nullptr;
                if (cJSON_IsString(em) && em->valuestring) detail = em->valuestring;
                cJSON_Delete(ej);
            }
            if (detail.empty()) detail = resp_str;
            char buf[200];
            std::snprintf(buf, sizeof(buf), "HTTP %d: %.140s", code, detail.c_str());
            err_out = buf;
        }
        return {};
    }

    cJSON *j = cJSON_Parse(resp_str.c_str());
    std::string reply;
    if (j) {
        cJSON *choices = cJSON_GetObjectItemCaseSensitive(j, "choices");
        if (cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
            cJSON *first = cJSON_GetArrayItem(choices, 0);
            cJSON *msg = cJSON_GetObjectItemCaseSensitive(first, "message");
            cJSON *content = msg ? cJSON_GetObjectItemCaseSensitive(msg, "content") : nullptr;
            if (cJSON_IsString(content) && content->valuestring) {
                reply = content->valuestring;
            }
            if (reply.empty() && msg) {
                cJSON *reas = cJSON_GetObjectItemCaseSensitive(msg, "reasoning");
                if (cJSON_IsString(reas) && reas->valuestring) {
                    reply = reas->valuestring;
                }
            }
        }
        // Fallback for Ollama native /api/chat shape
        if (reply.empty()) {
            cJSON *msg = cJSON_GetObjectItemCaseSensitive(j, "message");
            cJSON *content = msg ? cJSON_GetObjectItemCaseSensitive(msg, "content") : nullptr;
            if (cJSON_IsString(content) && content->valuestring) {
                reply = content->valuestring;
            }
        }
        cJSON_Delete(j);
    }

    reply = stripThinkTags(std::move(reply));
    if (reply.empty()) {
        err_out = "Empty LLM response";
    }
    return reply;
}

void AiAgent::speakReplyIfEnabled(const std::string &reply_text)
{
    auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
    const OsConfig &cfg = *cfgp;
    std::string tts_url = trimStr(cfg.tts_url);
    if (!cfg.tts_enabled || tts_url.empty() || reply_text.empty()) return;

    setState(AiState::Speaking, "SPEAKING...");
    std::string api_key = trimStr(cfg.tts_api_key.empty() ? cfg.llm_api_key : cfg.tts_api_key);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", cfg.tts_model.c_str());
    cJSON_AddStringToObject(root, "voice", cfg.tts_voice.c_str());
    cJSON_AddStringToObject(root, "input", reply_text.substr(0, 600).c_str());
    cJSON_AddStringToObject(root, "response_format", "pcm");
    char *body_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body_str) return;

    HttpAccum acc;
    acc.max_bytes = 1024 * 1024; // up to 1 MB audio in PSRAM (~20s @ 24kHz mono)
    esp_http_client_config_t hcfg = {};
    hcfg.url = tts_url.c_str();
    hcfg.method = HTTP_METHOD_POST;
    hcfg.timeout_ms = 25000;
    hcfg.user_agent = HTTP_USER_AGENT;
    hcfg.event_handler = httpEventCb;
    hcfg.user_data = &acc;
    if (isHttpsUrl(tts_url)) {
        hcfg.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t client = esp_http_client_init(&hcfg);
    if (client) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        if (!api_key.empty()) {
            std::string auth = "Bearer " + api_key;
            esp_http_client_set_header(client, "Authorization", auth.c_str());
        }
        esp_http_client_set_post_field(client, body_str, static_cast<int>(std::strlen(body_str)));
        if (esp_http_client_perform(client) == ESP_OK && esp_http_client_get_status_code(client) == 200) {
            if (!acc.body.empty()) {
                AudioEngine::instance().playWavBuffer(acc.body.data(), acc.body.size());
            }
        }
        esp_http_client_cleanup(client);
    }
    cJSON_free(body_str);
}

std::string AiAgent::querySync(const std::string &prompt, std::string *err_out)
{
    // If already executing on the 16KB PSRAM ghost_ai worker, run directly; otherwise proxy safely!
    if (xTaskGetCurrentTaskHandle() == s_ai_task || !s_ai_task || !s_job_q) {
        return querySyncInternal(prompt, err_out);
    }
    if (s_busy.exchange(true)) {
        if (err_out) *err_out = "GHOST AI is busy — try again in a moment.";
        return {};
    }
    auto res = std::make_shared<SyncResult>();
    auto *job = new AsyncJob{false, prompt, res};
    if (xQueueSend(s_job_q, &job, pdMS_TO_TICKS(100)) != pdTRUE) {
        delete job;
        s_busy.store(false);
        if (err_out) *err_out = "GHOST queue full";
        return {};
    }
    if (!res->done_sem || xSemaphoreTake(res->done_sem, pdMS_TO_TICKS(45000)) != pdTRUE) {
        if (err_out) *err_out = "GHOST timed out";
        return {};
    }
    if (err_out) *err_out = res->err;
    return res->reply;
}

std::string AiAgent::querySyncInternal(const std::string &prompt, std::string *err_out)
{
    std::string actual_prompt = prompt;
    std::string err;

    if (!WifiRecon::instance().getStatus().sta_connected) {
        err = "Connect Wi-Fi first via Web Portal (192.168.4.1) or USB CLI.";
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_status.state = AiState::Error;
        s_status.status_text = "NO WI-FI";
        s_status.last_error = err;
        xSemaphoreGive(s_mux);
        if (err_out) *err_out = err;
        return {};
    }

    if (actual_prompt.rfind("__VOICE_WAV_INTERNAL__", 0) == 0) {
        setState(AiState::Transcribing, "WHISPER STT...");
        actual_prompt = transcribeWav(s_pending_wav, err);
        s_pending_wav.clear();
        if (actual_prompt.empty()) {
            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_status.state = AiState::Error;
            s_status.status_text = "STT FAILED";
            s_status.last_error = err;
            xSemaphoreGive(s_mux);
            if (err_out) *err_out = err;
            BoardHal::instance().haptic(HapticPattern::Error);
            return {};
        }
    }

    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_status.last_user = actual_prompt;
    s_status.last_error.clear();
    s_status.state = AiState::Thinking;
    s_status.status_text = "GHOST THINKING...";
    xSemaphoreGive(s_mux);

    std::string reply = chatCompletion(actual_prompt, err);
    if (reply.empty()) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_status.state = AiState::Error;
        s_status.status_text = "AI ERROR";
        s_status.last_error = err;
        xSemaphoreGive(s_mux);
        if (err_out) *err_out = err;
        BoardHal::instance().haptic(HapticPattern::Error);
        return {};
    }

    appendHistory("user", actual_prompt);
    appendHistory("assistant", reply);

    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_status.last_reply = reply;
    s_status.state = AiState::Idle;
    s_status.status_text = "READY";
    xSemaphoreGive(s_mux);

    BoardHal::instance().haptic(HapticPattern::Success);
    speakReplyIfEnabled(reply);
    setState(AiState::Idle, "READY");
    return reply;
}

esp_err_t AiAgent::sendTextAsync(const std::string &prompt)
{
    if (prompt.empty() || !s_job_q || s_busy.exchange(true)) return ESP_ERR_INVALID_STATE;
    setState(AiState::Thinking, "GHOST THINKING...");
    auto *job = new AsyncJob{false, prompt, nullptr};
    if (xQueueSend(s_job_q, &job, 0) != pdTRUE) {
        delete job;
        s_busy.store(false);
        setState(AiState::Error, "GHOST QUEUE FULL");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t AiAgent::startVoiceRecord()
{
    if (s_busy.load()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = AudioEngine::instance().startVoiceCapture();
    if (err == ESP_OK) {
        s_rec_start_us.store(esp_timer_get_time());
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_status.last_error.clear();
        s_status.state = AiState::Recording;
        s_status.status_text = "LISTENING...";
        xSemaphoreGive(s_mux);
        BoardHal::instance().haptic(HapticPattern::Click);
    }
    return err;
}

esp_err_t AiAgent::stopVoiceAndQueryAsync()
{
    int64_t elapsed_us = esp_timer_get_time() - s_rec_start_us.load();
    if (AudioEngine::instance().isVoiceCapturing() && elapsed_us < 650000LL) {
        // Ignore accidental capacitive touch bounce right after starting recording
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_job_q || s_busy.exchange(true)) return ESP_ERR_INVALID_STATE;
    setState(AiState::Transcribing, "PROCESSING AUDIO...");
    auto *job = new AsyncJob{true, "", nullptr};
    if (xQueueSend(s_job_q, &job, 0) != pdTRUE) {
        delete job;
        (void)AudioEngine::instance().stopVoiceCaptureAsWav();
        s_busy.store(false);
        setState(AiState::Error, "GHOST QUEUE FULL");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void AiAgent::cancelVoiceRecord()
{
    if (AudioEngine::instance().isVoiceCapturing()) {
        (void)AudioEngine::instance().stopVoiceCaptureAsWav();
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (s_status.state == AiState::Recording) {
        s_status.state = AiState::Idle;
        s_status.status_text = "READY";
    }
    xSemaphoreGive(s_mux);
}

} // namespace cipher
