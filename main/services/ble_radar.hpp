#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

struct BleDeviceInfo {
    uint8_t addr[6] = {};
    uint8_t addr_type = 0;
    int8_t rssi = -100;
    std::string name;
    std::string fingerprint; // e.g., "iPhone", "Samsung Galaxy", "AirTag/FindMy", "Flock ALPR", "Axon BodyCam"
    std::string detail;      // e.g., "Screen ON", "AirDrop", "Fast Pair"
    uint16_t company_id = 0;
    bool is_tracker = false;
    bool is_phone = false;
    bool is_surveillance = false;
    int64_t last_seen_us = 0;
    uint32_t seen_count = 0;

    std::string addrStr() const;
};

class BleRadar {
public:
    static BleRadar &instance();

    esp_err_t init();

    // BLE Radar & Passive Cellphone / Surveillance Recon
    esp_err_t startScan();
    esp_err_t stopScan();
    void setContinuousScan(bool enable);
    bool isScanning() const;
    void clearDevices();
    std::vector<BleDeviceInfo> getDevices() const;
    int getTrackerCount() const;
    int getPhoneCount() const;
    int getSurveillanceCount() const;

    // BLE HID Keyboard & Consumer Media Macro Pad (HOGP)
    esp_err_t setHidAdvertising(bool enable);
    bool isHidAdvertising() const;
    bool isHidConnected() const;
    esp_err_t sendKeyCombo(const std::string &combo); // e.g. "GUI+L", "CTRL+ALT+T", "MEDIA_PLAY"
    esp_err_t sendText(const std::string &text);
    esp_err_t runMacro(const std::string &type, const std::string &payload);
    void runMacroAsync(const std::string &type, const std::string &payload);
    esp_err_t sendMouseMove(int8_t dx, int8_t dy, uint8_t buttons = 0, int8_t wheel = 0);
    esp_err_t sendMouseClick(uint8_t button_mask); // 0x01=Left, 0x02=Right
    esp_err_t sendCameraShutter();

    // Compact summary for AI telemetry
    std::string getTelemetrySummary() const;

    // ReconPipe outbound BLE UART notification bridge
    bool isConfigSubscribed() const;
    void sendConfigLine(const std::string &line);

private:
    BleRadar() = default;
};

} // namespace cipher
