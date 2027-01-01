#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

enum class ReconMode : uint8_t {
    Observe = 0, // Passive scan only, clean watchface
    Active  = 1, // Adds probe decoding + Apple Continuity + live feed
    Alert   = 2, // Haptic buzz on high-confidence match + phone intel push
};

enum class ReconEventType : uint8_t {
    WifiBeacon = 0,
    WifiProbe,
    BleApple,
    BleFindMy,
    CellLte,
    Cell5g,
    Gesture,
    Keyword,
};

struct ReconEvent {
    int64_t timestamp_ms = 0;
    ReconEventType type = ReconEventType::WifiBeacon;
    std::string payload_json; // Compact JSON object, e.g. {"model":"AirPods Pro 2"}
    std::string summary;      // Compact human-readable line for watch UI
    std::string hash;         // 12-hex SHA-256 privacy hash of MAC/cell ID
    int rssi = -100;
    float confidence = 0.8f;
    ReconMode mode = ReconMode::Observe;
};

struct PhoneIntel {
    bool active = false;
    std::string line;      // One-line intel pushed from phone
    std::string btn_label; // Execute button text (e.g. "PING" / "LOG" / "EXECUTE")
    std::string cmd;       // Opaque command payload echoed back to phone on tap
    int64_t received_ms = 0;
    bool executed = false;
};

struct ReconStats {
    ReconMode mode = ReconMode::Observe;
    uint32_t total_events = 0;
    uint32_t sent_ble = 0;
    uint32_t sent_tcp = 0;
    uint32_t dropped = 0;
    int tcp_clients = 0;
    bool ble_subscribed = false;
    bool tcp_listening = false;
};

class ReconPipe {
public:
    static ReconPipe &instance();

    esp_err_t init();

    // Mode management
    void setMode(ReconMode m);
    ReconMode getMode() const;
    static const char *modeStr(ReconMode m);
    static const char *typeStr(ReconEventType t);

    // Privacy-preserving 12-char SHA-256 hash of MAC/BSSID/CellID
    static std::string hashId(const std::string &raw);

    // Thread-safe non-blocking enqueue (callable from Core 0 radio or Core 1 UI/IMU)
    bool pushEvent(ReconEventType type,
                   const std::string &raw_id,
                   const std::string &payload_json,
                   const std::string &summary,
                   int rssi,
                   float confidence);

    // Stub 5-event end-to-end pipeline verification burst
    void emitDemoBurst();

    // Inbound Phone Contract: handle INTEL:{...} JSON from BLE or TCP :8787
    bool handlePhoneIntelJson(const std::string &json_str);
    PhoneIntel getPhoneIntel() const;
    void dismissPhoneIntel();

    // Outbound Execute: forwards EXEC:{...} back to phone over BLE + TCP :8787
    bool triggerPhoneExecute();

    // In-RAM recent feed for watch UI (never persists profiles to flash!)
    std::vector<ReconEvent> getRecentEvents() const;
    void clearRecentEvents();
    ReconStats getStats() const;

    // Optional OUI vendor lookup (checks /sdcard/oui.csv if allow_sd && SD mounted + built-in table)
    static std::string lookupOuiVendor(const uint8_t mac[6], bool allow_sd = false);

private:
    ReconPipe() = default;
};

} // namespace cipher
