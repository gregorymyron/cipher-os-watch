#pragma once

#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

struct PowerTelemetry {
    bool pmu_ok = false;
    bool battery_present = false;
    bool charging = false;
    bool vbus_present = false;
    int battery_percent = 0;
    uint16_t battery_mv = 0;
    uint16_t vbus_mv = 0;
    uint16_t sys_mv = 0;
    float die_temp_c = 0.0f;
    char charge_state[24] = "UNKNOWN";
};

struct ImuTelemetry {
    bool imu_ok = false;
    float ax = 0.0f;   // g
    float ay = 0.0f;   // g
    float az = 0.0f;   // g
    float gx = 0.0f;   // deg/s
    float gy = 0.0f;   // deg/s
    float gz = 0.0f;   // deg/s
    float pitch = 0.0f; // deg
    float roll = 0.0f;  // deg
    float magnitude_g = 1.0f;
    float peak_g = 1.0f;
    uint32_t steps = 0;
};

struct I2cDeviceEntry {
    uint8_t addr;
    const char *name;
};

struct StorageInfo {
    bool sd_mounted = false;
    bool spiffs_mounted = false;
    uint64_t sd_total_bytes = 0;
    uint64_t sd_free_bytes = 0;
    char card_name[16] = {};
};

enum class HapticPattern {
    Click,
    DoubleClick,
    Alert,
    Alarm,
    Success,
    Error,
};

enum class ButtonEvent {
    BootShort,
    BootLong,
    PwrShort,
    PwrDouble,
    WristWake,
    DoubleShake,
};

using ButtonCallback = std::function<void(ButtonEvent)>;

class BoardHal {
public:
    static BoardHal &instance();

    // Initializes PMU, RTC, IMU, Haptic Motor, Buttons, SD/SPIFFS.
    // Must be called AFTER amoled_start() so shared I2C bus is ready.
    esp_err_t init();

    // Telemetry snapshots (thread-safe)
    PowerTelemetry getPower() const;
    ImuTelemetry getImu() const;
    StorageInfo getStorage() const;

    // Power & display control
    void setBrightness(int percent);
    int getBrightness() const;
    void setScreenSleep(bool sleep);
    bool isScreenAsleep() const;
    void notifyUserActivity();
    void setSleepTimeoutSec(int sec);
    void setWristWakeEnabled(bool enabled);
    void setDoubleShakeEnabled(bool enabled);
    void setReconGesturesEnabled(bool enabled);
    bool isReconGesturesEnabled() const;
    void setLowPowerRecon(bool enabled);
    bool isLowPowerRecon() const;
    void powerOffDevice();

    // RTC (PCF85063A)
    bool rtcRead(struct tm &out_tm);
    bool rtcWrite(const struct tm &in_tm);
    void syncSystemFromRtc();
    void syncRtcFromSystem();
    void requestRtcSyncFromSystem();

    // IMU controls
    void setInitialSteps(uint32_t steps, int ymd);
    void resetSteps();
    void resetPeakG();
    void setImuCalibrationOffsets(float pitch_off, float roll_off);
    bool calibrateImuLevel(float &out_pitch_off, float &out_roll_off);

    // Haptics (GPIO18)
    void haptic(HapticPattern pattern);
    void hapticPulseMs(int ms);
    void hapticMorse(const std::string &text);

    // Storage
    esp_err_t mountSdCard();
    esp_err_t unmountSdCard();
    std::string getDataRoot() const; // "/sdcard/cipher_os" or "/spiffs"

    // Live I2C bus scan (GPIO14/15) — sync for USB CLI, async for LVGL UI
    std::vector<I2cDeviceEntry> scanI2cBus();
    void requestAsyncI2cScan();
    bool isI2cScanning() const;
    std::vector<I2cDeviceEntry> getLastI2cScan() const;

    // Event callback for buttons & IMU gestures
    void setButtonCallback(ButtonCallback cb);

    // Internal sensor polling loop (called by background task)
    void sensorTaskLoop();
    void hapticTaskLoop();

private:
    BoardHal() = default;
    void initPmu();
    void initRtc();
    void initImu();
    void initButtonsAndMotor();
    void ensureDataDirs();
    void pollPmu();
    void pollImu(int64_t now_us);
    void pollButtons(int64_t now_us);
    void emitEvent(ButtonEvent ev);
};

} // namespace cipher
