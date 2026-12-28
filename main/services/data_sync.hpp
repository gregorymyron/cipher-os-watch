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

    // Non-blocking enqueue from Wi-Fi / BLE / IDS subsystems
    void recordWifiScan(size_t ap_count, int open_count, const std::string &top_ssid, int top_rssi);
    void recordBleAlert(const std::string &kind, const std::string &name, const std::string &mac, int rssi);
    void recordDeauthAlert(uint32_t deauth_rate, uint8_t channel);
    void recordSystemEvent(const std::string &title, const std::string &summary);

    // Trigger weather refresh + flush pending intel when Wi-Fi STA comes online
    void notifyWifiConnected();
    void requestWeatherRefresh();

    // Sends a live test push to the configured webhook (blocking, safe from httpd)
    bool testWebhook(std::string &out_status);

    // Thread-safe snapshots & exports
    WeatherInfo getWeather() const;
    SyncStats getStats() const;
    std::vector<IntelEvent> getRecentEvents() const;

    std::string buildIntelJson() const;
    std::string buildWifiCsv() const;
    std::string buildBleCsv() const;
    std::string getIntelSummaryForAi() const;

    // Internal worker loop (internal-RAM stack)
    void workerLoop();

private:
    DataSync() = default;
    void appendLogFile(const IntelEvent &ev);
    bool pushWebhook(const IntelEvent &ev, int &http_code, std::string &err_out);
    void fetchWeatherNow();
};

} // namespace cipher
