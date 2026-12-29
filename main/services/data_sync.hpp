#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

struct IntelEvent {
    uint32_t ts = 0;
    std::string type;     // "wifi_scan", "ble_alert", "deauth_ids", "system"
    std::string title;
    std::string summary;
    bool uploaded = false;
};

struct WeatherInfo {
    bool valid = false;
    float temp_c = 0.0f;
    float temp_f = 32.0f;
    int humidity = 0;
    float wind_kmh = 0.0f;
    int wmo_code = 0;
    char condition[24] = "OFFLINE";
    char city[40] = "";
    uint32_t updated_ts = 0;
};

struct CryptoTicker {
    bool valid = false;
    double btc_usd = 0.0;
    double btc_chg = 0.0;
    double eth_usd = 0.0;
    double eth_chg = 0.0;
    double sol_usd = 0.0;
    double sol_chg = 0.0;
    uint32_t updated_ts = 0;
};

struct SpeedTestResult {
    bool running = false;
    bool valid = false;
    int ping_ms = 0;
    float down_mbps = 0.0f;
    char status[64] = "TAP RUN TO TEST";
};

struct SyncStats {
    uint32_t total_logged = 0;
    uint32_t total_uploaded = 0;
    uint32_t upload_failures = 0;
    int last_http_status = 0;
    char last_status_msg[64] = "IDLE";
};

class DataSync {
public:
    static DataSync &instance();

    esp_err_t init();

    // Non-blocking enqueue from Wi-Fi / BLE / IDS / AI subsystems
    void recordWifiScan(size_t ap_count, int open_count, const std::string &top_ssid, int top_rssi);
    void recordBleAlert(const std::string &kind, const std::string &name, const std::string &mac, int rssi);
    void recordDeauthAlert(uint32_t deauth_rate, uint8_t channel);
    void recordSystemEvent(const std::string &title, const std::string &summary);
    void logAiTurn(const std::string &role, const std::string &content);

    // Trigger weather & crypto refresh when Wi-Fi STA comes online
    void notifyWifiConnected();
    void requestWeatherRefresh();
    void requestCryptoRefresh();

    // Wake-on-LAN magic packet blaster (UDP broadcast port 9)
    bool sendWakeOnLan(const std::string &mac_str, std::string &out_msg);

    // Smart Home / Home Assistant / Webhook quick trigger (idx = 1 or 2)
    void triggerSmartActionAsync(int idx);
    std::string getLastSmartStatus() const;

    // Live Wi-Fi Latency & Download Speedtest
    void startSpeedTestAsync();
    SpeedTestResult getSpeedTest() const;

    // Sends a live test push to the configured webhook (blocking, safe from httpd)
    bool testWebhook(std::string &out_status);

    // Thread-safe snapshots & exports
    WeatherInfo getWeather() const;
    CryptoTicker getCrypto() const;
    SyncStats getStats() const;
    std::vector<IntelEvent> getRecentEvents() const;

    std::string buildIntelJson() const;
    std::string buildWifiCsv() const;
    std::string buildBleCsv() const;
    std::string buildWigleCsv() const;
    std::string getIntelSummaryForAi() const;

    // Split worker loops: 4KB internal-DRAM SPIFFS logger + 16KB PSRAM HTTPS/TLS net worker
    void fileWorkerLoop();
    void netWorkerLoop();

private:
    DataSync() = default;
    void appendLogFile(const IntelEvent &ev);
    void appendAiLogFile(const std::string &role, const std::string &content);
    bool pushWebhook(const IntelEvent &ev, int &http_code, std::string &err_out);
    bool runTestWebhookNow(std::string &out_status);
    void fetchWeatherNow();
    void fetchCryptoNow();
    void runSmartActionNow(int idx);
    void runSpeedTestNow();
};

} // namespace cipher
