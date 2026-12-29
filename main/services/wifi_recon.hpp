#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

struct WifiApInfo {
    std::string ssid;
    uint8_t bssid[6] = {};
    int8_t rssi = -100;
    uint8_t channel = 0;
    uint8_t auth_mode = 0;
    bool hidden = false;
    const char *authStr() const;
    std::string bssidStr() const;
};

struct SnifferStats {
    bool active = false;
    bool pcap_recording = false;
    bool channel_hop = true;
    uint8_t current_channel = 1;
    uint32_t total_pkts = 0;
    uint32_t mgmt_pkts = 0;
    uint32_t data_pkts = 0;
    uint32_t ctrl_pkts = 0;
    uint32_t beacon_pkts = 0;
    uint32_t probe_pkts = 0;
    uint32_t deauth_pkts = 0;
    uint32_t pps = 0;
    uint32_t pcap_written_pkts = 0;
    bool deauth_alert = false;
    char pcap_path[96] = {};
    char last_probe_ssid[33] = {};
};

struct WifiStatus {
    bool initialized = false;
    bool sta_connected = false;
    bool ap_active = false;
    std::string sta_ssid;
    std::string sta_ip;
    std::string ap_ssid;
    std::string ap_ip;
    int8_t sta_rssi = 0;
};

class WifiRecon {
public:
    static WifiRecon &instance();

    esp_err_t init();
    esp_err_t applyConfig();
    void applyConfigAsync();
    esp_err_t connectSta(const std::string &ssid, const std::string &pass);
    esp_err_t setApEnabled(bool enable);

    WifiStatus getStatus() const;

    // Active Wi-Fi AP scan (thread-safe snapshot)
    esp_err_t startScan();
    bool isScanning() const;
    std::vector<WifiApInfo> getScanResults() const;
    void getChannelStats(uint8_t out_counts[14], int8_t out_peak_rssi[14]) const;

    // Promiscuous 802.11 sniffer + Deauth IDS + PCAP writer
    esp_err_t startSniffer(bool record_pcap = false, bool hop_channels = true, uint8_t fixed_ch = 1);
    esp_err_t stopSniffer();
    void setSnifferChannel(uint8_t ch, bool hop);
    SnifferStats getSnifferStats() const;
    std::vector<std::string> getRecentProbes() const;

    // Quick TCP port reachability probe (returns RTT ms, or -1 if closed/unreachable)
    int probeTcpPort(const std::string &host, uint16_t port, int timeout_ms = 1200);

    // Compact summary for AI Agent telemetry injection
    std::string getTelemetrySummary() const;

    // Internal worker loops
    void snifferWriterLoop();
    void scanWorkerLoop();

private:
    WifiRecon() = default;
    void initSntp();
};

} // namespace cipher
