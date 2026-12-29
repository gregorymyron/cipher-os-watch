#include "services/data_sync.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <sys/stat.h>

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
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/wifi_recon.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "DATA_SYNC";
constexpr size_t MAX_RECENT_EVENTS = 32;
constexpr size_t MAX_SPIFFS_LOG_BYTES = 48 * 1024;
constexpr size_t MAX_SD_LOG_BYTES = 512 * 1024;

struct QueuedEvent {
    uint32_t ts;
    char type[20];
    char title[64];
    char summary[180];
};

struct QueuedAiLog {
    char role[16];
    char content[320];
};

SemaphoreHandle_t s_mux = nullptr;
QueueHandle_t s_ev_q = nullptr;
QueueHandle_t s_file_q = nullptr;
QueueHandle_t s_ai_q = nullptr;
TaskHandle_t s_file_task = nullptr;
TaskHandle_t s_net_task = nullptr;

// Safe proxy so httpd (6KB stack) never runs mbedTLS directly during testWebhook()
SemaphoreHandle_t s_test_wh_done = nullptr;
std::atomic<bool> s_test_wh_req{false};
bool s_test_wh_ok = false;
std::string s_test_wh_status;

double s_geo_lat = 0.0;
double s_geo_lon = 0.0;

std::vector<IntelEvent> s_recent;
WeatherInfo s_weather = {};
CryptoTicker s_crypto = {};
SpeedTestResult s_speed = {};
SyncStats s_stats = {};
std::string s_smart_status = "READY";
std::atomic<bool> s_weather_req{false};
std::atomic<bool> s_crypto_req{false};
std::atomic<int> s_smart_req{0};
std::atomic<bool> s_speed_req{false};
std::atomic<int64_t> s_last_weather_us{0};
std::atomic<int64_t> s_last_crypto_us{0};
std::atomic<int64_t> s_last_deauth_log_us{0};

const char *wmoToText(int code)
{
    if (code == 0) return "CLEAR";
    if (code <= 2) return "PARTLY CLOUDY";
    if (code == 3) return "OVERCAST";
    if (code == 45 || code == 48) return "FOG";
    if (code >= 51 && code <= 57) return "DRIZZLE";
    if (code >= 61 && code <= 67) return "RAIN";
    if (code >= 71 && code <= 77) return "SNOW";
    if (code >= 80 && code <= 82) return "SHOWERS";
    if (code >= 85 && code <= 86) return "SNOW SHWR";
    if (code >= 95) return "STORM";
    return "CLOUDY";
}

struct HttpBuf {
    std::string body;
    size_t max_bytes = 4096;
};

esp_err_t httpEventCb(esp_http_client_event_t *evt)
{
    auto *hb = static_cast<HttpBuf *>(evt->user_data);
    if (!hb) return ESP_OK;
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        if (hb->body.size() < hb->max_bytes) {
            size_t avail = hb->max_bytes - hb->body.size();
            hb->body.append(static_cast<const char *>(evt->data),
                            std::min<size_t>(avail, static_cast<size_t>(evt->data_len)));
        }
    }
    return ESP_OK;
}

bool httpGetSimple(const std::string &url, std::string &out_body, int timeout_ms = 6000)
{
    HttpBuf hb;
    hb.max_bytes = 4096;
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = timeout_ms;
    cfg.event_handler = httpEventCb;
    cfg.user_data = &hb;
    if (url.rfind("https://", 0) == 0) {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_err_t err = esp_http_client_perform(cli);
    int code = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err == ESP_OK && code >= 200 && code < 300) {
        out_body = std::move(hb.body);
        return true;
    }
    return false;
}

std::string csvEscape(const std::string &in)
{
    bool need_q = (in.find(',') != std::string::npos || in.find('"') != std::string::npos ||
                   in.find('\n') != std::string::npos);
    if (!need_q) return in;
    std::string out = "\"";
    for (char c : in) {
        if (c == '"') out += "\"\"";
        else if (c != '\r' && c != '\n') out += c;
    }
    out += '"';
    return out;
}

void fileWorkerEntry(void *arg)
{
    static_cast<DataSync *>(arg)->fileWorkerLoop();
}

void netWorkerEntry(void *arg)
{
    static_cast<DataSync *>(arg)->netWorkerLoop();
}

} // namespace

DataSync &DataSync::instance()
{
    static DataSync inst;
    return inst;
}

esp_err_t DataSync::init()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_test_wh_done) s_test_wh_done = xSemaphoreCreateBinary();
    if (!s_ev_q) s_ev_q = xQueueCreate(16, sizeof(QueuedEvent));
    if (!s_file_q) s_file_q = xQueueCreate(16, sizeof(QueuedEvent));
    if (!s_ai_q) s_ai_q = xQueueCreate(8, sizeof(QueuedAiLog));

    if (!s_file_task) {
        // Lightweight 4KB internal-DRAM worker exclusively for SPIFFS/SD writes (zero TLS!)
        xTaskCreatePinnedToCore(fileWorkerEntry, "spiffs_log", 4096, this, 2, &s_file_task, 1);
    }
    if (!s_net_task) {
        // 16KB PSRAM worker exclusively for HTTPS/TLS (Weather, Crypto, Webhooks, Speedtest)
        BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
            netWorkerEntry, "net_sync", 16384, this, 2, &s_net_task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ok != pdPASS) {
            ESP_LOGE(TAG, "Failed to start net_sync task!");
            return ESP_ERR_NO_MEM;
        }
    }
    ESP_LOGI(TAG, "DataSync ready (spiffs_log=4K int, net_sync=16K PSRAM)");
    return ESP_OK;
}

void DataSync::recordWifiScan(size_t ap_count, int open_count, const std::string &top_ssid, int top_rssi)
{
    if (!s_ev_q) return;
    QueuedEvent q = {};
    q.ts = static_cast<uint32_t>(time(nullptr));
    strlcpy(q.type, "wifi_scan", sizeof(q.type));
    std::snprintf(q.title, sizeof(q.title), "Wi-Fi Recon: %zu APs (%d open)", ap_count, open_count);
    std::snprintf(q.summary, sizeof(q.summary), "Top AP: %s (%d dBm) | Total=%zu Open=%d",
                  top_ssid.empty() ? "none" : top_ssid.c_str(), top_rssi, ap_count, open_count);
    xQueueSend(s_ev_q, &q, 0);
}

void DataSync::recordBleAlert(const std::string &kind, const std::string &name, const std::string &mac, int rssi)
{
    if (!s_ev_q) return;
    QueuedEvent q = {};
    q.ts = static_cast<uint32_t>(time(nullptr));
    strlcpy(q.type, "ble_alert", sizeof(q.type));
    std::snprintf(q.title, sizeof(q.title), "BLE %s Spotted", kind.c_str());
    std::snprintf(q.summary, sizeof(q.summary), "%s [%s] %d dBm",
                  name.empty() ? "Unknown" : name.c_str(), mac.c_str(), rssi);
    xQueueSend(s_ev_q, &q, 0);
}

void DataSync::recordDeauthAlert(uint32_t deauth_rate, uint8_t channel)
{
    if (!s_ev_q) return;
    int64_t now_us = esp_timer_get_time();
    int64_t prev = s_last_deauth_log_us.load();
    if ((now_us - prev) < 15000000LL) return; // Rate-limit IDS uploads to 1 per 15s
    s_last_deauth_log_us.store(now_us);

    QueuedEvent q = {};
    q.ts = static_cast<uint32_t>(time(nullptr));
    strlcpy(q.type, "deauth_ids", sizeof(q.type));
    std::snprintf(q.title, sizeof(q.title), "DEAUTH FLOOD CH%u", channel);
    std::snprintf(q.summary, sizeof(q.summary), "Detected %lu deauth/disassoc frames/sec on channel %u",
                  static_cast<unsigned long>(deauth_rate), channel);
    xQueueSend(s_ev_q, &q, 0);
}

void DataSync::recordSystemEvent(const std::string &title, const std::string &summary)
{
    if (!s_ev_q) return;
    QueuedEvent q = {};
    q.ts = static_cast<uint32_t>(time(nullptr));
    strlcpy(q.type, "system", sizeof(q.type));
    strlcpy(q.title, title.c_str(), sizeof(q.title));
    strlcpy(q.summary, summary.c_str(), sizeof(q.summary));
    xQueueSend(s_ev_q, &q, 0);
}

void DataSync::logAiTurn(const std::string &role, const std::string &content)
{
    if (!s_ai_q) return;
    QueuedAiLog q = {};
    strlcpy(q.role, role.c_str(), sizeof(q.role));
    strlcpy(q.content, content.c_str(), sizeof(q.content));
    xQueueSend(s_ai_q, &q, 0);
}

void DataSync::notifyWifiConnected()
{
    s_weather_req.store(true);
    s_crypto_req.store(true);
}

void DataSync::requestWeatherRefresh()
{
    s_weather_req.store(true);
}

void DataSync::requestCryptoRefresh()
{
    s_crypto_req.store(true);
}

bool DataSync::sendWakeOnLan(const std::string &mac_str, std::string &out_msg)
{
    if (!WifiRecon::instance().getStatus().sta_connected) {
        out_msg = "Connect Wi-Fi first";
        return false;
    }
    unsigned int b[6] = {};
    if (std::sscanf(mac_str.c_str(), "%x:%x:%x:%x:%x:%x",
                    &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6 &&
        std::sscanf(mac_str.c_str(), "%x-%x-%x-%x-%x-%x",
                    &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        out_msg = "Invalid MAC (use AA:BB:CC:DD:EE:FF)";
        return false;
    }

    uint8_t pkt[102];
    std::memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 6; ++j) {
            pkt[6 + i * 6 + j] = static_cast<uint8_t>(b[j] & 0xFF);
        }
    }

    int sock = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        out_msg = "UDP socket failed";
        return false;
    }
    int broadcast = 1;
    lwip_setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));

    struct sockaddr_in dst = {};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(9);
    dst.sin_addr.s_addr = inet_addr("255.255.255.255");

    // Send 3 packets for reliability on Wi-Fi
    int sent = 0;
    for (int r = 0; r < 3; ++r) {
        if (lwip_sendto(sock, pkt, sizeof(pkt), 0, reinterpret_cast<struct sockaddr *>(&dst), sizeof(dst)) == sizeof(pkt)) {
            sent++;
        }
    }
    lwip_close(sock);

    if (sent > 0) {
        out_msg = "WoL Magic Packet sent to " + mac_str;
        recordSystemEvent("Wake-on-LAN", out_msg);
        return true;
    }
    out_msg = "UDP broadcast failed";
    return false;
}

void DataSync::triggerSmartActionAsync(int idx)
{
    if (idx < 1 || idx > 2) return;
    if (s_mux) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_smart_status = "TRIGGERING...";
        xSemaphoreGive(s_mux);
    }
    s_smart_req.store(idx);
}

std::string DataSync::getLastSmartStatus() const
{
    if (!s_mux) return "READY";
    xSemaphoreTake(s_mux, portMAX_DELAY);
    std::string copy = s_smart_status;
    xSemaphoreGive(s_mux);
    return copy;
}

void DataSync::startSpeedTestAsync()
{
    if (s_speed_req.exchange(true)) return;
    if (s_mux) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_speed.running = true;
        strlcpy(s_speed.status, "MEASURING PING + SPEED...", sizeof(s_speed.status));
        xSemaphoreGive(s_mux);
    }
}

SpeedTestResult DataSync::getSpeedTest() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    SpeedTestResult copy = s_speed;
    xSemaphoreGive(s_mux);
    return copy;
}

void DataSync::appendLogFile(const IntelEvent &ev)
{
    auto st = BoardHal::instance().getStorage();
    if (!st.sd_mounted && !st.spiffs_mounted) return;

    std::string path = BoardHal::instance().getDataRoot() + "/intel_log.jsonl";
    size_t max_bytes = st.sd_mounted ? MAX_SD_LOG_BYTES : MAX_SPIFFS_LOG_BYTES;

    struct stat fst = {};
    if (stat(path.c_str(), &fst) == 0 && static_cast<size_t>(fst.st_size) > max_bytes) {
        // Rotate old log cleanly so flash never fills up
        std::string bak = path + ".old";
        std::remove(bak.c_str());
        std::rename(path.c_str(), bak.c_str());
    }

    cJSON *row = cJSON_CreateObject();
    cJSON_AddNumberToObject(row, "ts", ev.ts);
    cJSON_AddStringToObject(row, "type", ev.type.c_str());
    cJSON_AddStringToObject(row, "title", ev.title.c_str());
    cJSON_AddStringToObject(row, "summary", ev.summary.c_str());
    char *line = cJSON_PrintUnformatted(row);
    cJSON_Delete(row);

    if (line) {
        FILE *f = std::fopen(path.c_str(), "ab");
        if (f) {
            std::fputs(line, f);
            std::fputc('\n', f);
            std::fclose(f);
        }
        cJSON_free(line);
    }
}

bool DataSync::pushWebhook(const IntelEvent &ev, int &http_code, std::string &err_out)
{
    http_code = 0;
    std::string url = ConfigStore::instance().getWebhookUrl();
    if (url.empty()) {
        err_out = "No webhook URL configured";
        return false;
    }
    if (!WifiRecon::instance().getStatus().sta_connected) {
        err_out = "Wi-Fi not connected";
        return false;
    }

    bool is_discord = (url.find("discord.com/api/webhooks") != std::string::npos ||
                       url.find("discordapp.com/api/webhooks") != std::string::npos);
    bool is_ntfy    = (url.find("ntfy.sh/") != std::string::npos);

    std::string payload;
    const char *content_type = "application/json";

    if (is_discord) {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "username", "CIPHER//OS Watch");
        std::string msg = "**[" + ev.title + "]** " + ev.summary;
        cJSON_AddStringToObject(root, "content", msg.c_str());
        char *s = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (s) { payload = s; cJSON_free(s); }
    } else if (is_ntfy) {
        content_type = "text/plain";
        payload = ev.summary;
    } else {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "device", "CIPHER-WATCH");
        cJSON_AddNumberToObject(root, "ts", ev.ts);
        cJSON_AddStringToObject(root, "type", ev.type.c_str());
        cJSON_AddStringToObject(root, "title", ev.title.c_str());
        cJSON_AddStringToObject(root, "summary", ev.summary.c_str());
        char *s = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (s) { payload = s; cJSON_free(s); }
    }

    HttpBuf hb;
    hb.max_bytes = 512;
    esp_http_client_config_t hcfg = {};
    hcfg.url = url.c_str();
    hcfg.method = HTTP_METHOD_POST;
    hcfg.timeout_ms = 7000;
    hcfg.event_handler = httpEventCb;
    hcfg.user_data = &hb;
    if (url.rfind("https://", 0) == 0) {
        hcfg.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    if (!cli) {
        err_out = "HTTP client init failed";
        return false;
    }

    esp_http_client_set_header(cli, "Content-Type", content_type);
    if (is_ntfy) {
        std::string hdr_title = "CIPHER//OS: " + ev.title;
        esp_http_client_set_header(cli, "Title", hdr_title.c_str());
        esp_http_client_set_header(cli, "Tags", "satellite,watch");
    }
    esp_http_client_set_post_field(cli, payload.c_str(), static_cast<int>(payload.size()));

    esp_err_t err = esp_http_client_perform(cli);
    http_code = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err == ESP_OK && http_code >= 200 && http_code < 300) {
        err_out = "OK";
        return true;
    }
    char ebuf[64];
    std::snprintf(ebuf, sizeof(ebuf), "HTTP %d (%s)", http_code, esp_err_to_name(err));
    err_out = ebuf;
    return false;
}

bool DataSync::runTestWebhookNow(std::string &out_status)
{
    IntelEvent ev;
    ev.ts = static_cast<uint32_t>(time(nullptr));
    ev.type = "system";
    ev.title = "CIPHER//OS Uplink Verified";
    auto pwr = BoardHal::instance().getPower();
    auto ws = WifiRecon::instance().getStatus();
    char buf[160];
    std::snprintf(buf, sizeof(buf), "Watch online! Batt=%d%% IP=%s | Auto-upload active.",
                  pwr.battery_percent, ws.sta_ip.c_str());
    ev.summary = buf;

    int code = 0;
    std::string err;
    bool ok = pushWebhook(ev, code, err);

    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_stats.last_http_status = code;
    strlcpy(s_stats.last_status_msg, ok ? "TEST PUSH OK" : err.c_str(), sizeof(s_stats.last_status_msg));
    if (ok) s_stats.total_uploaded++;
    else s_stats.upload_failures++;
    xSemaphoreGive(s_mux);

    out_status = ok ? ("Sent! HTTP " + std::to_string(code)) : ("Failed: " + err);
    return ok;
}

bool DataSync::testWebhook(std::string &out_status)
{
    if (!s_net_task || !s_test_wh_done) {
        out_status = "Sync service not ready";
        return false;
    }
    if (s_test_wh_req.exchange(true)) {
        out_status = "Webhook test already running";
        return false;
    }
    // Drain any stale completion token from an earlier timed-out call
    while (xSemaphoreTake(s_test_wh_done, 0) == pdTRUE) {}
    if (xSemaphoreTake(s_test_wh_done, pdMS_TO_TICKS(15000)) == pdTRUE) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        bool ok = s_test_wh_ok;
        out_status = s_test_wh_status;
        xSemaphoreGive(s_mux);
        return ok;
    }
    s_test_wh_req.store(false);
    out_status = "Webhook test timed out";
    return false;
}

void DataSync::fetchWeatherNow()
{
    if (!WifiRecon::instance().getStatus().sta_connected) return;

    std::string geo_body;
    if (!httpGetSimple("http://ip-api.com/json/?fields=status,city,lat,lon", geo_body, 5000)) {
        ESP_LOGW(TAG, "Geo IP lookup failed");
        return;
    }
    cJSON *geo = cJSON_Parse(geo_body.c_str());
    if (!geo) return;

    cJSON *lat_j = cJSON_GetObjectItem(geo, "lat");
    cJSON *lon_j = cJSON_GetObjectItem(geo, "lon");
    cJSON *city_j = cJSON_GetObjectItem(geo, "city");
    if (!cJSON_IsNumber(lat_j) || !cJSON_IsNumber(lon_j)) {
        cJSON_Delete(geo);
        return;
    }
    double lat = lat_j->valuedouble;
    double lon = lon_j->valuedouble;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_geo_lat = lat;
    s_geo_lon = lon;
    xSemaphoreGive(s_mux);
    std::string city = cJSON_IsString(city_j) ? city_j->valuestring : "";
    cJSON_Delete(geo);

    char wurl[220];
    std::snprintf(wurl, sizeof(wurl),
                  "http://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                  "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m",
                  lat, lon);

    std::string w_body;
    if (!httpGetSimple(wurl, w_body, 6000)) {
        ESP_LOGW(TAG, "Open-Meteo weather fetch failed");
        return;
    }

    cJSON *w = cJSON_Parse(w_body.c_str());
    if (!w) return;
    cJSON *cur = cJSON_GetObjectItem(w, "current");
    if (cJSON_IsObject(cur)) {
        cJSON *t = cJSON_GetObjectItem(cur, "temperature_2m");
        cJSON *h = cJSON_GetObjectItem(cur, "relative_humidity_2m");
        cJSON *c = cJSON_GetObjectItem(cur, "weather_code");
        cJSON *wd = cJSON_GetObjectItem(cur, "wind_speed_10m");
        if (cJSON_IsNumber(t)) {
            WeatherInfo info = {};
            info.valid = true;
            info.temp_c = static_cast<float>(t->valuedouble);
            info.temp_f = info.temp_c * 9.0f / 5.0f + 32.0f;
            info.humidity = cJSON_IsNumber(h) ? h->valueint : 0;
            info.wmo_code = cJSON_IsNumber(c) ? c->valueint : 0;
            info.wind_kmh = cJSON_IsNumber(wd) ? static_cast<float>(wd->valuedouble) : 0.0f;
            strlcpy(info.condition, wmoToText(info.wmo_code), sizeof(info.condition));
            strlcpy(info.city, city.c_str(), sizeof(info.city));
            info.updated_ts = static_cast<uint32_t>(time(nullptr));

            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_weather = info;
            xSemaphoreGive(s_mux);
            s_last_weather_us.store(esp_timer_get_time());
            ESP_LOGI(TAG, "Weather updated: %s %.1fC (%.0fF) %s",
                     info.city, info.temp_c, info.temp_f, info.condition);
        }
    }
    cJSON_Delete(w);
}

void DataSync::appendAiLogFile(const std::string &role, const std::string &content)
{
    auto st = BoardHal::instance().getStorage();
    if (!st.sd_mounted && !st.spiffs_mounted) return;
    std::string path = BoardHal::instance().getDataRoot() + "/ai_history.jsonl";
    size_t max_bytes = st.sd_mounted ? MAX_SD_LOG_BYTES : MAX_SPIFFS_LOG_BYTES;

    struct stat fst = {};
    if (stat(path.c_str(), &fst) == 0 && static_cast<size_t>(fst.st_size) > max_bytes) {
        std::string bak = path + ".old";
        std::remove(bak.c_str());
        std::rename(path.c_str(), bak.c_str());
    }

    cJSON *obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(obj, "ts", static_cast<double>(time(nullptr)));
    cJSON_AddStringToObject(obj, "role", role.c_str());
    cJSON_AddStringToObject(obj, "content", content.c_str());
    char *line = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (line) {
        FILE *f = std::fopen(path.c_str(), "ab");
        if (f) {
            std::fputs(line, f);
            std::fputc('\n', f);
            std::fclose(f);
        }
        cJSON_free(line);
    }
}

void DataSync::fetchCryptoNow()
{
    if (!WifiRecon::instance().getStatus().sta_connected) return;
    std::string body;
    const std::string url =
        "https://api.coingecko.com/api/v3/simple/price"
        "?ids=bitcoin,ethereum,solana&vs_currencies=usd&include_24hr_change=true";
    if (!httpGetSimple(url, body, 7000)) {
        ESP_LOGW(TAG, "Crypto ticker fetch failed");
        return;
    }

    cJSON *root = cJSON_Parse(body.c_str());
    if (!root) return;

    auto readCoin = [&](const char *id, double &usd, double &chg) -> bool {
        cJSON *c = cJSON_GetObjectItemCaseSensitive(root, id);
        if (!cJSON_IsObject(c)) return false;
        cJSON *u = cJSON_GetObjectItemCaseSensitive(c, "usd");
        cJSON *p = cJSON_GetObjectItemCaseSensitive(c, "usd_24h_change");
        if (!cJSON_IsNumber(u)) return false;
        usd = u->valuedouble;
        chg = cJSON_IsNumber(p) ? p->valuedouble : 0.0;
        return true;
    };

    CryptoTicker t = {};
    bool ok_btc = readCoin("bitcoin", t.btc_usd, t.btc_chg);
    readCoin("ethereum", t.eth_usd, t.eth_chg);
    readCoin("solana", t.sol_usd, t.sol_chg);
    cJSON_Delete(root);

    if (ok_btc) {
        t.valid = true;
        t.updated_ts = static_cast<uint32_t>(time(nullptr));
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_crypto = t;
        xSemaphoreGive(s_mux);
        s_last_crypto_us.store(esp_timer_get_time());
        ESP_LOGI(TAG, "Crypto updated: BTC=$%.0f ETH=$%.0f SOL=$%.2f", t.btc_usd, t.eth_usd, t.sol_usd);
    }
}

void DataSync::runSmartActionNow(int idx)
{
    if (!WifiRecon::instance().getStatus().sta_connected) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_smart_status = "Connect Wi-Fi first";
        xSemaphoreGive(s_mux);
        return;
    }
    auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
    const OsConfig &cfg = *cfgp;
    std::string name  = (idx == 1) ? cfg.smart1_name  : cfg.smart2_name;
    std::string url   = (idx == 1) ? cfg.smart1_url   : cfg.smart2_url;
    std::string token = (idx == 1) ? cfg.smart1_token : cfg.smart2_token;
    std::string body  = (idx == 1) ? cfg.smart1_body  : cfg.smart2_body;

    if (url.empty()) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_smart_status = "Set URL in Web/BLE Deck";
        xSemaphoreGive(s_mux);
        return;
    }

    HttpBuf hb;
    hb.max_bytes = 512;
    esp_http_client_config_t hcfg = {};
    hcfg.url = url.c_str();
    hcfg.method = body.empty() ? HTTP_METHOD_GET : HTTP_METHOD_POST;
    hcfg.timeout_ms = 6000;
    hcfg.event_handler = httpEventCb;
    hcfg.user_data = &hb;
    if (url.rfind("https://", 0) == 0) {
        hcfg.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    int code = 0;
    esp_err_t err = ESP_FAIL;
    if (cli) {
        if (!token.empty()) {
            std::string auth = "Bearer " + token;
            esp_http_client_set_header(cli, "Authorization", auth.c_str());
        }
        if (!body.empty()) {
            esp_http_client_set_header(cli, "Content-Type", "application/json");
            esp_http_client_set_post_field(cli, body.c_str(), static_cast<int>(body.size()));
        }
        err = esp_http_client_perform(cli);
        code = esp_http_client_get_status_code(cli);
        esp_http_client_cleanup(cli);
    }

    char msg[72];
    if (err == ESP_OK && code >= 200 && code < 300) {
        std::snprintf(msg, sizeof(msg), "%s: OK (HTTP %d)", name.c_str(), code);
        BoardHal::instance().haptic(HapticPattern::Success);
    } else {
        std::snprintf(msg, sizeof(msg), "%s: ERR %d", name.c_str(), code);
        BoardHal::instance().haptic(HapticPattern::Error);
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_smart_status = msg;
    xSemaphoreGive(s_mux);
}

void DataSync::runSpeedTestNow()
{
    SpeedTestResult res = {};
    res.running = false;
    if (!WifiRecon::instance().getStatus().sta_connected) {
        strlcpy(res.status, "CONNECT WI-FI FIRST", sizeof(res.status));
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_speed = res;
        xSemaphoreGive(s_mux);
        return;
    }

    // 1. TCP handshake ping to 1.1.1.1:443 (average of 3 attempts)
    int ok_pings = 0;
    int64_t sum_ms = 0;
    for (int i = 0; i < 3; ++i) {
        int sock = lwip_socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) continue;
        struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
        lwip_setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        lwip_setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        struct sockaddr_in dst = {};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(443);
        dst.sin_addr.s_addr = inet_addr("1.1.1.1");
        int64_t t0 = esp_timer_get_time();
        if (lwip_connect(sock, reinterpret_cast<struct sockaddr *>(&dst), sizeof(dst)) == 0) {
            sum_ms += (esp_timer_get_time() - t0) / 1000LL;
            ok_pings++;
        }
        lwip_close(sock);
    }
    res.ping_ms = (ok_pings > 0) ? static_cast<int>(sum_ms / ok_pings) : -1;

    // 2. Download throughput sample (256 KB stream from Cloudflare speed endpoint)
    esp_http_client_config_t hcfg = {};
    hcfg.url = "http://speed.cloudflare.com/__down?bytes=262144";
    hcfg.method = HTTP_METHOD_GET;
    hcfg.timeout_ms = 8000;
    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    size_t total_rx = 0;
    int64_t dt_us = 0;
    if (cli) {
        if (esp_http_client_open(cli, 0) == ESP_OK) {
            esp_http_client_fetch_headers(cli);
            auto chunk = std::make_unique<char[]>(1024);
            int64_t t0 = esp_timer_get_time();
            int rd = 0;
            while ((rd = esp_http_client_read(cli, chunk.get(), 1024)) > 0) {
                total_rx += static_cast<size_t>(rd);
            }
            dt_us = esp_timer_get_time() - t0;
            esp_http_client_close(cli);
        }
        esp_http_client_cleanup(cli);
    }

    if (total_rx > 8192 && dt_us > 10000) {
        double secs = static_cast<double>(dt_us) / 1000000.0;
        res.down_mbps = static_cast<float>((static_cast<double>(total_rx) * 8.0) / (secs * 1000000.0));
        res.valid = true;
        std::snprintf(res.status, sizeof(res.status), "PING %dms | DOWN %.2f Mbps", res.ping_ms, res.down_mbps);
    } else if (res.ping_ms >= 0) {
        res.valid = true;
        std::snprintf(res.status, sizeof(res.status), "PING %dms | DOWN N/A", res.ping_ms);
    } else {
        strlcpy(res.status, "NO INTERNET UPLINK", sizeof(res.status));
    }

    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_speed = res;
    xSemaphoreGive(s_mux);
    BoardHal::instance().haptic(res.valid ? HapticPattern::Success : HapticPattern::Error);
}

void DataSync::fileWorkerLoop()
{
    auto qp = std::make_unique<QueuedEvent>();
    auto aqp = std::make_unique<QueuedAiLog>();
    while (true) {
        bool did_work = false;
        while (s_ai_q && xQueueReceive(s_ai_q, aqp.get(), 0) == pdTRUE) {
            appendAiLogFile(aqp->role, aqp->content);
            did_work = true;
        }
        if (s_file_q && xQueueReceive(s_file_q, qp.get(), pdMS_TO_TICKS(did_work ? 10 : 400)) == pdTRUE) {
            IntelEvent ev;
            ev.ts = qp->ts;
            ev.type = qp->type;
            ev.title = qp->title;
            ev.summary = qp->summary;
            appendLogFile(ev);
        }
    }
}

void DataSync::netWorkerLoop()
{
    auto qp = std::make_unique<QueuedEvent>();
    while (true) {
        if (xQueueReceive(s_ev_q, qp.get(), pdMS_TO_TICKS(250)) == pdTRUE) {
            // 1. Hand off SPIFFS/SD persistence to internal-DRAM spiffs_log worker
            if (s_file_q) {
                xQueueSend(s_file_q, qp.get(), 0);
            }

            IntelEvent ev;
            ev.ts = qp->ts;
            ev.type = qp->type;
            ev.title = qp->title;
            ev.summary = qp->summary;
            ev.uploaded = false;

            // 2. Auto-upload if webhook configured & Wi-Fi STA online
            auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
            if (cfgp->auto_upload_intel && !cfgp->webhook_url.empty() &&
                WifiRecon::instance().getStatus().sta_connected) {
                int code = 0;
                std::string err;
                bool ok = pushWebhook(ev, code, err);
                ev.uploaded = ok;
                xSemaphoreTake(s_mux, portMAX_DELAY);
                s_stats.last_http_status = code;
                if (ok) {
                    s_stats.total_uploaded++;
                    strlcpy(s_stats.last_status_msg, "UPLOADED OK", sizeof(s_stats.last_status_msg));
                } else {
                    s_stats.upload_failures++;
                    strlcpy(s_stats.last_status_msg, err.c_str(), sizeof(s_stats.last_status_msg));
                }
                xSemaphoreGive(s_mux);
            }

            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_stats.total_logged++;
            s_recent.insert(s_recent.begin(), std::move(ev));
            if (s_recent.size() > MAX_RECENT_EVENTS) {
                s_recent.resize(MAX_RECENT_EVENTS);
            }
            xSemaphoreGive(s_mux);
        }

        // Safe HTTPS webhook test triggered from WebPortal or BLE Deck
        if (s_test_wh_req.exchange(false)) {
            std::string st;
            bool ok = runTestWebhookNow(st);
            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_test_wh_ok = ok;
            s_test_wh_status = st;
            xSemaphoreGive(s_mux);
            if (s_test_wh_done) xSemaphoreGive(s_test_wh_done);
        }

        // Smart Home / Webhook Trigger
        int smart_idx = s_smart_req.exchange(0);
        if (smart_idx > 0) {
            runSmartActionNow(smart_idx);
        }

        // On-demand Wi-Fi Latency & Speedtest
        if (s_speed_req.exchange(false)) {
            runSpeedTestNow();
        }

        // Check periodic or requested weather & crypto refresh once online
        int64_t now_us = esp_timer_get_time();
        bool sta = WifiRecon::instance().getStatus().sta_connected;
        bool w_due = (s_last_weather_us.load() > 0 && (now_us - s_last_weather_us.load()) > 1800LL * 1000000LL);
        if ((s_weather_req.exchange(false) || w_due) && sta) {
            fetchWeatherNow();
        }
        bool c_due = (s_last_crypto_us.load() > 0 && (now_us - s_last_crypto_us.load()) > 300LL * 1000000LL);
        if ((s_crypto_req.exchange(false) || c_due) && sta) {
            fetchCryptoNow();
        }
    }
}

WeatherInfo DataSync::getWeather() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    WeatherInfo copy = s_weather;
    xSemaphoreGive(s_mux);
    return copy;
}

CryptoTicker DataSync::getCrypto() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    CryptoTicker copy = s_crypto;
    xSemaphoreGive(s_mux);
    return copy;
}

SyncStats DataSync::getStats() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    SyncStats copy = s_stats;
    xSemaphoreGive(s_mux);
    return copy;
}

std::vector<IntelEvent> DataSync::getRecentEvents() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    auto copy = s_recent;
    xSemaphoreGive(s_mux);
    return copy;
}

std::string DataSync::buildWifiCsv() const
{
    auto aps = WifiRecon::instance().getScanResults();
    std::string csv = "SSID,BSSID,Channel,RSSI_dBm,Security\n";
    for (const auto &ap : aps) {
        char line[128];
        std::snprintf(line, sizeof(line), "%s,%s,%u,%d,%s\n",
                      csvEscape(ap.ssid).c_str(), ap.bssidStr().c_str(),
                      ap.channel, ap.rssi, ap.authStr());
        csv += line;
    }
    return csv;
}

std::string DataSync::buildBleCsv() const
{
    auto devs = BleRadar::instance().getDevices();
    std::string csv = "MAC,Name,RSSI_dBm,Fingerprint,IsTracker,SeenCount\n";
    for (const auto &d : devs) {
        char line[180];
        std::snprintf(line, sizeof(line), "%s,%s,%d,%s,%s,%lu\n",
                      d.addrStr().c_str(),
                      csvEscape(d.name.empty() ? "Unknown" : d.name).c_str(),
                      d.rssi,
                      csvEscape(d.fingerprint).c_str(),
                      d.is_tracker ? "YES" : "NO",
                      static_cast<unsigned long>(d.seen_count));
        csv += line;
    }
    return csv;
}

std::string DataSync::buildWigleCsv() const
{
    double lat = 0.0, lon = 0.0;
    if (s_mux) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        lat = s_geo_lat;
        lon = s_geo_lon;
        xSemaphoreGive(s_mux);
    }

    time_t now = time(nullptr);
    struct tm t = {};
    gmtime_r(&now, &t);
    char ts[80];
    std::snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d",
                  t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);

    std::string csv =
        "WigleWifi-1.4,appRelease=2.4.0,model=Waveshare-ESP32-S3-2.06,release=ESP-IDF5.5,"
        "device=CIPHER-WATCH,display=410x502,board=ESP32-S3,brand=CIPHER-OS\n"
        "MAC,SSID,AuthMode,FirstSeen,Channel,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,Type\n";

    auto aps = WifiRecon::instance().getScanResults();
    for (const auto &a : aps) {
        char line[256];
        std::snprintf(line, sizeof(line), "%s,%s,[%s],%s,%u,%d,%.6f,%.6f,0,50,WIFI\n",
                      a.bssidStr().c_str(),
                      csvEscape(a.hidden ? "" : a.ssid).c_str(),
                      a.authStr(), ts, a.channel, a.rssi, lat, lon);
        csv += line;
    }

    auto devs = BleRadar::instance().getDevices();
    for (const auto &d : devs) {
        std::string label = d.name.empty() ? d.fingerprint : (d.name + " [" + d.fingerprint + "]");
        char line[256];
        std::snprintf(line, sizeof(line), "%s,%s,Misc,%s,0,%d,%.6f,%.6f,0,50,BLE\n",
                      d.addrStr().c_str(),
                      csvEscape(label).c_str(),
                      ts, d.rssi, lat, lon);
        csv += line;
    }
    return csv;
}

std::string DataSync::buildIntelJson() const
{
    auto st = getStats();
    auto w = getWeather();
    auto c = getCrypto();
    auto evs = getRecentEvents();
    auto aps = WifiRecon::instance().getScanResults();
    auto ble = BleRadar::instance().getDevices();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "total_logged", st.total_logged);
    cJSON_AddNumberToObject(root, "total_uploaded", st.total_uploaded);
    cJSON_AddNumberToObject(root, "upload_failures", st.upload_failures);
    cJSON_AddNumberToObject(root, "last_http_status", st.last_http_status);
    cJSON_AddStringToObject(root, "last_status", st.last_status_msg);

    cJSON *wj = cJSON_CreateObject();
    cJSON_AddBoolToObject(wj, "valid", w.valid);
    cJSON_AddNumberToObject(wj, "temp_c", w.temp_c);
    cJSON_AddNumberToObject(wj, "temp_f", w.temp_f);
    cJSON_AddNumberToObject(wj, "humidity", w.humidity);
    cJSON_AddNumberToObject(wj, "wind_kmh", w.wind_kmh);
    cJSON_AddStringToObject(wj, "condition", w.condition);
    cJSON_AddStringToObject(wj, "city", w.city);
    cJSON_AddItemToObject(root, "weather", wj);

    cJSON *cj = cJSON_CreateObject();
    cJSON_AddBoolToObject(cj, "valid", c.valid);
    cJSON_AddNumberToObject(cj, "btc_usd", c.btc_usd);
    cJSON_AddNumberToObject(cj, "btc_chg", c.btc_chg);
    cJSON_AddNumberToObject(cj, "eth_usd", c.eth_usd);
    cJSON_AddNumberToObject(cj, "eth_chg", c.eth_chg);
    cJSON_AddNumberToObject(cj, "sol_usd", c.sol_usd);
    cJSON_AddNumberToObject(cj, "sol_chg", c.sol_chg);
    cJSON_AddItemToObject(root, "crypto", cj);

    cJSON *ej = cJSON_CreateArray();
    for (const auto &e : evs) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "ts", e.ts);
        cJSON_AddStringToObject(o, "type", e.type.c_str());
        cJSON_AddStringToObject(o, "title", e.title.c_str());
        cJSON_AddStringToObject(o, "summary", e.summary.c_str());
        cJSON_AddBoolToObject(o, "uploaded", e.uploaded);
        cJSON_AddItemToArray(ej, o);
    }
    cJSON_AddItemToObject(root, "events", ej);

    cJSON *apj = cJSON_CreateArray();
    for (size_t i = 0; i < aps.size() && i < 30; ++i) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", aps[i].ssid.c_str());
        cJSON_AddStringToObject(o, "bssid", aps[i].bssidStr().c_str());
        cJSON_AddNumberToObject(o, "ch", aps[i].channel);
        cJSON_AddNumberToObject(o, "rssi", aps[i].rssi);
        cJSON_AddStringToObject(o, "auth", aps[i].authStr());
        cJSON_AddItemToArray(apj, o);
    }
    cJSON_AddItemToObject(root, "wifi_aps", apj);

    cJSON *bj = cJSON_CreateArray();
    for (size_t i = 0; i < ble.size() && i < 30; ++i) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "mac", ble[i].addrStr().c_str());
        cJSON_AddStringToObject(o, "name", ble[i].name.empty() ? "Unknown" : ble[i].name.c_str());
        cJSON_AddNumberToObject(o, "rssi", ble[i].rssi);
        cJSON_AddStringToObject(o, "tag", ble[i].fingerprint.c_str());
        cJSON_AddBoolToObject(o, "tracker", ble[i].is_tracker);
        cJSON_AddItemToArray(bj, o);
    }
    cJSON_AddItemToObject(root, "ble_devs", bj);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    std::string res = out ? out : "{}";
    if (out) cJSON_free(out);
    return res;
}

std::string DataSync::getIntelSummaryForAi() const
{
    auto w = getWeather();
    auto c = getCrypto();
    auto st = getStats();
    char buf[260];
    std::string out;
    if (w.valid) {
        std::snprintf(buf, sizeof(buf), "Weather=%s %.0fF %s", w.city, w.temp_f, w.condition);
        out += buf;
    }
    if (c.valid) {
        if (!out.empty()) out += " | ";
        std::snprintf(buf, sizeof(buf), "BTC=$%.0f(%.1f%%) ETH=$%.0f SOL=$%.1f",
                      c.btc_usd, c.btc_chg, c.eth_usd, c.sol_usd);
        out += buf;
    }
    if (!out.empty()) out += " | ";
    std::snprintf(buf, sizeof(buf), "Intel=%lu/%lu",
                  static_cast<unsigned long>(st.total_uploaded),
                  static_cast<unsigned long>(st.total_logged));
    out += buf;
    return out;
}

} // namespace cipher
