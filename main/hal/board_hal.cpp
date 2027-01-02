#include "hal/board_hal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <sys/time.h>

#include "amoled_display.h"
#include "media_io.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pcf85063a.h"
#include "qmi8658.h"

#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/recon_pipe.hpp"
#include "esp_wifi.h"

#define XPOWERS_CHIP_AXP2101
#include "XPowersLib.h"

namespace cipher {

namespace {

constexpr char TAG[] = "BOARD_HAL";
constexpr gpio_num_t PIN_BOOT_BTN = GPIO_NUM_0;
constexpr gpio_num_t PIN_PWR_BTN  = GPIO_NUM_10;
constexpr gpio_num_t PIN_MOTOR    = GPIO_NUM_18;

constexpr uint16_t AXP2101_ADDR = 0x34;
constexpr uint32_t I2C_DEV_HZ   = 400000;
constexpr int I2C_TIMEOUT_MS    = 100;

struct HapticCmd {
    bool is_morse = false;
    int pulse_ms = 0;
    int repeat = 1;
    int gap_ms = 0;
    char morse_text[48] = {};
};

i2c_master_dev_handle_t s_pmu_dev = nullptr;
XPowersPMU s_pmu;
pcf85063a_dev_t s_rtc = {};
qmi8658_dev_t s_imu = {};

bool s_pmu_ok = false;
bool s_rtc_ok = false;
bool s_imu_ok = false;

SemaphoreHandle_t s_state_mux = nullptr;
SemaphoreHandle_t s_i2c_mux = nullptr;
QueueHandle_t s_haptic_q = nullptr;

PowerTelemetry s_power = {};
ImuTelemetry s_imu_data = {};
StorageInfo s_storage = {};
ButtonCallback s_btn_cb;
std::vector<I2cDeviceEntry> s_last_i2c_scan;

std::atomic<int> s_saved_brightness{85};
std::atomic<bool> s_screen_asleep{false};
std::atomic<int> s_sleep_timeout_sec{60};
std::atomic<bool> s_wrist_wake{true};
std::atomic<bool> s_double_shake_en{false};
std::atomic<bool> s_recon_gestures{false};
std::atomic<bool> s_low_power_recon{true};
std::atomic<int64_t> s_last_activity_us{0};
std::atomic<int64_t> s_haptic_quiet_until_us{0};
std::atomic<bool> s_rtc_sync_req{false};
std::atomic<bool> s_i2c_scan_req{false};
std::atomic<bool> s_i2c_scanning{false};
std::atomic<int> s_steps_ymd{0};
std::atomic<bool> s_steps_inited{false};
uint32_t s_last_saved_steps = 0;
float s_imu_pitch_off = 0.0f;
float s_imu_roll_off  = 0.0f;
float s_imu_raw_pitch = 0.0f;
float s_imu_raw_roll  = 0.0f;

int currentYmd()
{
    time_t now = time(nullptr);
    struct tm t = {};
    localtime_r(&now, &t);
    if (t.tm_year + 1900 < 2024) return 0;
    return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

int pmuReadCb(uint8_t, uint8_t reg, uint8_t *data, uint8_t len)
{
    if (!s_pmu_dev || !data || len == 0) return -1;
    esp_err_t err = i2c_master_transmit_receive(s_pmu_dev, &reg, 1, data, len, I2C_TIMEOUT_MS);
    return (err == ESP_OK) ? 0 : -1;
}

int pmuWriteCb(uint8_t, uint8_t reg, uint8_t *data, uint8_t len)
{
    if (!s_pmu_dev || !data || len == 0) return -1;
    std::array<uint8_t, 256> buf{};
    buf[0] = reg;
    std::copy_n(data, len, buf.begin() + 1);
    esp_err_t err = i2c_master_transmit(s_pmu_dev, buf.data(), len + 1, I2C_TIMEOUT_MS);
    return (err == ESP_OK) ? 0 : -1;
}

const char *knownI2cName(uint8_t addr)
{
    switch (addr) {
        case 0x18: return "ES8311 Audio DAC";
        case 0x34: return "AXP2101 PMIC";
        case 0x38: return "FT3168 Touch";
        case 0x15: return "CST816S Touch";
        case 0x40: return "ES7210 Dual-Mic ADC";
        case 0x51: return "PCF85063A RTC";
        case 0x6A:
        case 0x6B: return "QMI8658C 6-Axis IMU";
        case 0x24: return "PN532 NFC (Ext)";
        case 0x3C:
        case 0x3D: return "OLED/Display (Ext)";
        case 0x48: return "ADS1115/TMP102 (Ext)";
        case 0x68: return "MPU6050/DS3231 (Ext)";
        case 0x76:
        case 0x77: return "BME280/BMP280 (Ext)";
        default:   return "Unknown I2C Device";
    }
}

const char *morseForChar(char c)
{
    switch (std::toupper(static_cast<unsigned char>(c))) {
        case 'A': return ".-";    case 'B': return "-...";  case 'C': return "-.-.";
        case 'D': return "-..";   case 'E': return ".";     case 'F': return "..-.";
        case 'G': return "--.";   case 'H': return "....";  case 'I': return "..";
        case 'J': return ".---";  case 'K': return "-.-";   case 'L': return ".-..";
        case 'M': return "--";    case 'N': return "-.";    case 'O': return "---";
        case 'P': return ".--.";  case 'Q': return "--.-";  case 'R': return ".-.";
        case 'S': return "...";   case 'T': return "-";     case 'U': return "..-";
        case 'V': return "...-";  case 'W': return ".--";   case 'X': return "-..-";
        case 'Y': return "-.--";  case 'Z': return "--..";
        case '0': return "-----"; case '1': return ".----"; case '2': return "..---";
        case '3': return "...--"; case '4': return "....-"; case '5': return ".....";
        case '6': return "-...."; case '7': return "--..."; case '8': return "---..";
        case '9': return "----.";
        default:  return nullptr;
    }
}

void sensorTaskEntry(void *arg)
{
    static_cast<BoardHal *>(arg)->sensorTaskLoop();
}

void hapticTaskEntry(void *arg)
{
    static_cast<BoardHal *>(arg)->hapticTaskLoop();
}

} // namespace

BoardHal &BoardHal::instance()
{
    static BoardHal inst;
    return inst;
}

esp_err_t BoardHal::init()
{
    if (!s_state_mux) s_state_mux = xSemaphoreCreateMutex();
    if (!s_i2c_mux) s_i2c_mux = xSemaphoreCreateMutex();
    if (!s_haptic_q) s_haptic_q = xQueueCreate(8, sizeof(HapticCmd));

    s_last_activity_us.store(esp_timer_get_time());

    initButtonsAndMotor();
    initPmu();
    initRtc();
    initImu();

    // Mount SPIFFS (fallback storage) & SD card (primary storage)
    esp_err_t spiffs_err = media_spiffs_mount();
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_storage.spiffs_mounted = (spiffs_err == ESP_OK || spiffs_err == ESP_ERR_INVALID_STATE);
    xSemaphoreGive(s_state_mux);

    mountSdCard();
    ensureDataDirs();

    // Sync system clock from battery-backed RTC
    syncSystemFromRtc();

    // Start background sensor + button polling task (6KB PSRAM) & haptic task (3KB PSRAM)
    xTaskCreatePinnedToCoreWithCaps(sensorTaskEntry, "hal_sensors", 6144, this, 4, nullptr, 1,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    xTaskCreatePinnedToCoreWithCaps(hapticTaskEntry, "hal_haptic",  3072, this, 3, nullptr, 1,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    ESP_LOGI(TAG, "HAL init complete: PMU=%d RTC=%d IMU=%d SD=%d SPIFFS=%d",
             s_pmu_ok, s_rtc_ok, s_imu_ok, getStorage().sd_mounted, getStorage().spiffs_mounted);
    return ESP_OK;
}

void BoardHal::initButtonsAndMotor()
{
    gpio_config_t motor_cfg = {};
    motor_cfg.pin_bit_mask = (1ULL << PIN_MOTOR);
    motor_cfg.mode = GPIO_MODE_OUTPUT;
    gpio_config(&motor_cfg);
    gpio_set_level(PIN_MOTOR, 0);

    gpio_config_t boot_cfg = {};
    boot_cfg.pin_bit_mask = (1ULL << PIN_BOOT_BTN);
    boot_cfg.mode = GPIO_MODE_INPUT;
    boot_cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&boot_cfg);

    gpio_config_t pwr_cfg = {};
    pwr_cfg.pin_bit_mask = (1ULL << PIN_PWR_BTN);
    pwr_cfg.mode = GPIO_MODE_INPUT;
    pwr_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    pwr_cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    gpio_config(&pwr_cfg);
}

void BoardHal::initPmu()
{
    i2c_master_bus_handle_t bus = amoled_i2c_bus();
    if (!bus) return;

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = AXP2101_ADDR;
    dev_cfg.scl_speed_hz = I2C_DEV_HZ;

    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    if (i2c_master_bus_add_device(bus, &dev_cfg, &s_pmu_dev) == ESP_OK) {
        if (s_pmu.begin(AXP2101_SLAVE_ADDRESS, pmuReadCb, pmuWriteCb)) {
            s_pmu.enableVbusVoltageMeasure();
            s_pmu.enableBattVoltageMeasure();
            s_pmu.enableSystemVoltageMeasure();
            s_pmu.enableTemperatureMeasure();
            // Critical on Waveshare 2.06: disable TS pin so battery charges normally
            s_pmu.disableTSPinMeasure();
            s_pmu.setPrechargeCurr(XPOWERS_AXP2101_PRECHARGE_50MA);
            s_pmu.setChargerConstantCurr(XPOWERS_AXP2101_CHG_CUR_400MA);
            s_pmu.setChargerTerminationCurr(XPOWERS_AXP2101_CHG_ITERM_25MA);
            s_pmu.setChargeTargetVoltage(XPOWERS_AXP2101_CHG_VOL_4V2);
            s_pmu.clearIrqStatus();
            s_pmu_ok = true;
            ESP_LOGI(TAG, "AXP2101 PMU ready (batt=%d%%)", s_pmu.getBatteryPercent());
        }
    }
    xSemaphoreGive(s_i2c_mux);
}

void BoardHal::initRtc()
{
    i2c_master_bus_handle_t bus = amoled_i2c_bus();
    if (!bus) return;

    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    if (pcf85063a_init(&s_rtc, bus, PCF85063A_ADDRESS) == ESP_OK) {
        s_rtc_ok = true;
        ESP_LOGI(TAG, "PCF85063A RTC ready");
    }
    xSemaphoreGive(s_i2c_mux);
}

void BoardHal::initImu()
{
    i2c_master_bus_handle_t bus = amoled_i2c_bus();
    if (!bus) return;

    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    if (qmi8658_init(&s_imu, bus, QMI8658_ADDRESS_HIGH) == ESP_OK) {
        qmi8658_set_accel_range(&s_imu, QMI8658_ACCEL_RANGE_8G);
        qmi8658_set_accel_odr(&s_imu, QMI8658_ACCEL_ODR_125HZ);
        qmi8658_set_accel_unit_mps2(&s_imu, false); // read in mg (1000.0 = 1g)
        qmi8658_set_gyro_range(&s_imu, QMI8658_GYRO_RANGE_512DPS);
        qmi8658_set_gyro_odr(&s_imu, QMI8658_GYRO_ODR_125HZ);
        qmi8658_set_gyro_unit_rads(&s_imu, false);  // read in deg/s
        qmi8658_write_register(&s_imu, QMI8658_CTRL5, 0x03); // LPF
        s_imu_ok = true;
        ESP_LOGI(TAG, "QMI8658C 6-axis IMU ready");
    }
    xSemaphoreGive(s_i2c_mux);
}

esp_err_t BoardHal::mountSdCard()
{
    if (getStorage().sd_mounted && media_sdcard) {
        return ESP_OK;
    }
    esp_err_t err = media_sdcard_mount();
    bool mounted = false;
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    if (err == ESP_OK && media_sdcard) {
        s_storage.sd_mounted = true;
        mounted = true;
        strlcpy(s_storage.card_name, media_sdcard->cid.name, sizeof(s_storage.card_name));
        uint64_t total = 0, free_b = 0;
        if (esp_vfs_fat_info(CONFIG_MEDIA_SD_MOUNT_POINT, &total, &free_b) == ESP_OK) {
            s_storage.sd_total_bytes = total;
            s_storage.sd_free_bytes = free_b;
        }
        ESP_LOGI(TAG, "SD mounted: %s (%llu MB free)", s_storage.card_name,
                 static_cast<unsigned long long>(s_storage.sd_free_bytes / (1024 * 1024)));
    } else {
        s_storage.sd_mounted = false;
        ESP_LOGW(TAG, "SD card not inserted or mount failed (%s)", esp_err_to_name(err));
    }
    xSemaphoreGive(s_state_mux);
    if (mounted) {
        ensureDataDirs();
    }
    return err;
}

esp_err_t BoardHal::unmountSdCard()
{
    if (!getStorage().sd_mounted) return ESP_OK;
    esp_err_t err = media_sdcard_unmount();
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_storage.sd_mounted = false;
    s_storage.sd_total_bytes = 0;
    s_storage.sd_free_bytes = 0;
    media_sdcard = nullptr;
    xSemaphoreGive(s_state_mux);
    return err;
}

void BoardHal::ensureDataDirs()
{
    if (getStorage().sd_mounted) {
        mkdir("/sdcard/cipher_os", 0755);
        mkdir("/sdcard/cipher_os/captures", 0755);
        mkdir("/sdcard/cipher_os/recordings", 0755);
        mkdir("/sdcard/cipher_os/macros", 0755);
    }
}

std::string BoardHal::getDataRoot() const
{
    return getStorage().sd_mounted ? "/sdcard/cipher_os" : "/spiffs";
}

PowerTelemetry BoardHal::getPower() const
{
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    PowerTelemetry copy = s_power;
    xSemaphoreGive(s_state_mux);
    return copy;
}

ImuTelemetry BoardHal::getImu() const
{
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    ImuTelemetry copy = s_imu_data;
    xSemaphoreGive(s_state_mux);
    return copy;
}

StorageInfo BoardHal::getStorage() const
{
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    StorageInfo copy = s_storage;
    xSemaphoreGive(s_state_mux);
    return copy;
}

void BoardHal::setBrightness(int percent)
{
    percent = std::clamp(percent, 5, 100);
    s_saved_brightness.store(percent);
    if (!s_screen_asleep.load()) {
        amoled_set_brightness(percent);
    }
}

int BoardHal::getBrightness() const
{
    return s_saved_brightness.load();
}

void BoardHal::setScreenSleep(bool sleep)
{
    bool prev = s_screen_asleep.exchange(sleep);
    if (sleep && !prev) {
        amoled_set_brightness(0);
    } else if (!sleep) {
        s_last_activity_us.store(esp_timer_get_time());
        amoled_set_brightness(s_saved_brightness.load());
    }
}

bool BoardHal::isScreenAsleep() const
{
    return s_screen_asleep.load();
}

void BoardHal::notifyUserActivity()
{
    s_last_activity_us.store(esp_timer_get_time());
    if (s_screen_asleep.load()) {
        setScreenSleep(false);
    }
}

void BoardHal::setSleepTimeoutSec(int sec)
{
    s_sleep_timeout_sec.store(sec);
}

void BoardHal::setWristWakeEnabled(bool enabled)
{
    s_wrist_wake.store(enabled);
}

void BoardHal::setDoubleShakeEnabled(bool enabled)
{
    s_double_shake_en.store(enabled);
}

void BoardHal::setReconGesturesEnabled(bool enabled)
{
    s_recon_gestures.store(enabled);
}

bool BoardHal::isReconGesturesEnabled() const
{
    return s_recon_gestures.load();
}

void BoardHal::setLowPowerRecon(bool enabled)
{
    s_low_power_recon.store(enabled);
    esp_wifi_set_ps(enabled ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
}

bool BoardHal::isLowPowerRecon() const
{
    return s_low_power_recon.load();
}

void BoardHal::powerOffDevice()
{
    hapticPulseMs(80);
    vTaskDelay(pdMS_TO_TICKS(120));
    amoled_set_brightness(0);
    if (s_pmu_ok) {
        xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
        s_pmu.shutdown();
        xSemaphoreGive(s_i2c_mux);
    }
}

bool BoardHal::rtcRead(struct tm &out_tm)
{
    if (!s_rtc_ok) return false;
    pcf85063a_datetime_t dt = {};
    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    esp_err_t err = pcf85063a_get_time_date(&s_rtc, &dt);
    xSemaphoreGive(s_i2c_mux);
    if (err != ESP_OK) return false;

    std::memset(&out_tm, 0, sizeof(out_tm));
    out_tm.tm_year = dt.year - 1900;
    out_tm.tm_mon  = dt.month - 1;
    out_tm.tm_mday = dt.day;
    out_tm.tm_wday = dt.dotw;
    out_tm.tm_hour = dt.hour;
    out_tm.tm_min  = dt.min;
    out_tm.tm_sec  = dt.sec;
    return true;
}

bool BoardHal::rtcWrite(const struct tm &in_tm)
{
    if (!s_rtc_ok) return false;
    int year = in_tm.tm_year + 1900;
    if (year < 2020 || year > 2069) return false;
    pcf85063a_datetime_t dt = {
        .year  = static_cast<uint16_t>(year),
        .month = static_cast<uint8_t>(in_tm.tm_mon + 1),
        .day   = static_cast<uint8_t>(in_tm.tm_mday),
        .dotw  = static_cast<uint8_t>(in_tm.tm_wday),
        .hour  = static_cast<uint8_t>(in_tm.tm_hour),
        .min   = static_cast<uint8_t>(in_tm.tm_min),
        .sec   = static_cast<uint8_t>(in_tm.tm_sec),
    };
    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    esp_err_t err = pcf85063a_set_time_date(&s_rtc, dt);
    xSemaphoreGive(s_i2c_mux);
    return (err == ESP_OK);
}

void BoardHal::syncSystemFromRtc()
{
    struct tm t = {};
    if (!rtcRead(t)) return;
    if (t.tm_year + 1900 < 2024) {
        t.tm_year = 2026 - 1900;
        t.tm_mon = 0;
        t.tm_mday = 1;
        t.tm_hour = 0;
        t.tm_min = 0;
        t.tm_sec = 0;
    }
    time_t epoch = mktime(&t);
    if (epoch > 0) {
        struct timeval tv = {.tv_sec = epoch, .tv_usec = 0};
        settimeofday(&tv, nullptr);
    }
}

void BoardHal::syncRtcFromSystem()
{
    time_t now = time(nullptr);
    struct tm local_tm = {};
    localtime_r(&now, &local_tm);
    if (local_tm.tm_year + 1900 >= 2024) {
        rtcWrite(local_tm);
    }
}

void BoardHal::requestRtcSyncFromSystem()
{
    s_rtc_sync_req.store(true);
}

void BoardHal::setInitialSteps(uint32_t steps, int ymd)
{
    if (!s_state_mux || s_steps_inited.exchange(true)) return;
    int today = currentYmd();
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    if (today == 0 || ymd == 0 || ymd == today) {
        s_imu_data.steps = steps;
        s_last_saved_steps = steps;
        s_steps_ymd.store(today != 0 ? today : ymd);
    } else {
        s_imu_data.steps = 0;
        s_last_saved_steps = 0;
        s_steps_ymd.store(today);
    }
    xSemaphoreGive(s_state_mux);
}

void BoardHal::resetSteps()
{
    if (!s_state_mux) return;
    int today = currentYmd();
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_imu_data.steps = 0;
    s_last_saved_steps = 0;
    if (today != 0) s_steps_ymd.store(today);
    xSemaphoreGive(s_state_mux);
    ConfigStore::instance().saveSteps(0, s_steps_ymd.load());
}

void BoardHal::resetPeakG()
{
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_imu_data.peak_g = 1.0f;
    xSemaphoreGive(s_state_mux);
}

void BoardHal::setImuCalibrationOffsets(float pitch_off, float roll_off)
{
    if (!s_state_mux) return;
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_imu_pitch_off = pitch_off;
    s_imu_roll_off  = roll_off;
    s_imu_data.pitch = s_imu_raw_pitch - s_imu_pitch_off;
    s_imu_data.roll  = s_imu_raw_roll  - s_imu_roll_off;
    xSemaphoreGive(s_state_mux);
}

bool BoardHal::calibrateImuLevel(float &out_pitch_off, float &out_roll_off)
{
    if (!s_imu_ok) return false;
    float sum_p = 0.0f;
    float sum_r = 0.0f;
    int valid = 0;
    for (int i = 0; i < 16; ++i) {
        qmi8658_data_t raw = {};
        xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
        esp_err_t err = qmi8658_read_sensor_data(&s_imu, &raw);
        xSemaphoreGive(s_i2c_mux);
        if (err == ESP_OK) {
            float p = std::atan2(raw.accelX, std::sqrt(raw.accelY * raw.accelY + raw.accelZ * raw.accelZ)) * 57.29578f;
            float r = std::atan2(raw.accelY, raw.accelZ) * 57.29578f;
            sum_p += p;
            sum_r += r;
            valid++;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (valid == 0) return false;
    out_pitch_off = sum_p / static_cast<float>(valid);
    out_roll_off  = sum_r / static_cast<float>(valid);
    setImuCalibrationOffsets(out_pitch_off, out_roll_off);
    ESP_LOGI(TAG, "IMU level calibrated: pitch_off=%.2f roll_off=%.2f", out_pitch_off, out_roll_off);
    return true;
}

void BoardHal::haptic(HapticPattern pattern)
{
    if (!s_haptic_q) return;
    HapticCmd cmd = {};
    switch (pattern) {
        case HapticPattern::Click:       cmd.pulse_ms = 22;  cmd.repeat = 1; cmd.gap_ms = 0;  break;
        case HapticPattern::DoubleClick: cmd.pulse_ms = 28;  cmd.repeat = 2; cmd.gap_ms = 55; break;
        case HapticPattern::Success:     cmd.pulse_ms = 35;  cmd.repeat = 2; cmd.gap_ms = 40; break;
        case HapticPattern::Alert:       cmd.pulse_ms = 90;  cmd.repeat = 3; cmd.gap_ms = 75; break;
        case HapticPattern::Alarm:       cmd.pulse_ms = 180; cmd.repeat = 4; cmd.gap_ms = 90; break;
        case HapticPattern::Error:       cmd.pulse_ms = 140; cmd.repeat = 1; cmd.gap_ms = 0;  break;
    }
    xQueueSend(s_haptic_q, &cmd, 0);
}

void BoardHal::hapticPulseMs(int ms)
{
    if (!s_haptic_q) return;
    HapticCmd cmd = {};
    cmd.pulse_ms = std::clamp(ms, 10, 250);
    cmd.repeat = 1;
    xQueueSend(s_haptic_q, &cmd, 0);
}

void BoardHal::hapticMorse(const std::string &text)
{
    if (!s_haptic_q || text.empty()) return;
    HapticCmd cmd = {};
    cmd.is_morse = true;
    strlcpy(cmd.morse_text, text.c_str(), sizeof(cmd.morse_text));
    xQueueSend(s_haptic_q, &cmd, 0);
}

void BoardHal::hapticTaskLoop()
{
    HapticCmd cmd = {};
    while (true) {
        if (xQueueReceive(s_haptic_q, &cmd, portMAX_DELAY) == pdTRUE) {
            // Suppress IMU shake/step detection while motor vibrates + 450ms settle window
            s_haptic_quiet_until_us.store(esp_timer_get_time() + 1000000LL);
            if (!cmd.is_morse) {
                for (int i = 0; i < cmd.repeat; ++i) {
                    gpio_set_level(PIN_MOTOR, 1);
                    vTaskDelay(pdMS_TO_TICKS(std::clamp(cmd.pulse_ms, 10, 250)));
                    gpio_set_level(PIN_MOTOR, 0);
                    if (i + 1 < cmd.repeat && cmd.gap_ms > 0) {
                        vTaskDelay(pdMS_TO_TICKS(cmd.gap_ms));
                    }
                }
            } else {
                constexpr int UNIT_MS = 65;
                for (size_t i = 0; cmd.morse_text[i] != '\0'; ++i) {
                    if (cmd.morse_text[i] == ' ') {
                        vTaskDelay(pdMS_TO_TICKS(UNIT_MS * 4));
                        continue;
                    }
                    const char *code = morseForChar(cmd.morse_text[i]);
                    if (!code) continue;
                    for (size_t j = 0; code[j] != '\0'; ++j) {
                        int dur = (code[j] == '-') ? (UNIT_MS * 3) : UNIT_MS;
                        gpio_set_level(PIN_MOTOR, 1);
                        vTaskDelay(pdMS_TO_TICKS(dur));
                        gpio_set_level(PIN_MOTOR, 0);
                        vTaskDelay(pdMS_TO_TICKS(UNIT_MS));
                    }
                    vTaskDelay(pdMS_TO_TICKS(UNIT_MS * 2));
                }
            }
            gpio_set_level(PIN_MOTOR, 0);
            s_haptic_quiet_until_us.store(esp_timer_get_time() + 450000LL);
        }
    }
}

std::vector<I2cDeviceEntry> BoardHal::scanI2cBus()
{
    std::vector<I2cDeviceEntry> found;
    i2c_master_bus_handle_t bus = amoled_i2c_bus();
    if (!bus) return found;

    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    for (uint8_t addr = 0x08; addr <= 0x77; ++addr) {
        if (i2c_master_probe(bus, addr, 15) == ESP_OK) {
            found.push_back({addr, knownI2cName(addr)});
        }
    }
    xSemaphoreGive(s_i2c_mux);

    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_last_i2c_scan = found;
    xSemaphoreGive(s_state_mux);
    return found;
}

void BoardHal::requestAsyncI2cScan()
{
    s_i2c_scan_req.store(true);
}

bool BoardHal::isI2cScanning() const
{
    return s_i2c_scanning.load() || s_i2c_scan_req.load();
}

std::vector<I2cDeviceEntry> BoardHal::getLastI2cScan() const
{
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    auto copy = s_last_i2c_scan;
    xSemaphoreGive(s_state_mux);
    return copy;
}

void BoardHal::setButtonCallback(ButtonCallback cb)
{
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_btn_cb = std::move(cb);
    xSemaphoreGive(s_state_mux);
}

void BoardHal::emitEvent(ButtonEvent ev)
{
    ButtonCallback cb;
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    cb = s_btn_cb;
    xSemaphoreGive(s_state_mux);
    if (cb) {
        cb(ev);
    }
}

void BoardHal::pollPmu()
{
    if (!s_pmu_ok) return;
    PowerTelemetry p = {};
    p.pmu_ok = true;

    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    p.battery_present = s_pmu.isBatteryConnect();
    p.charging = s_pmu.isCharging();
    p.vbus_present = s_pmu.isVbusIn();
    p.battery_percent = p.battery_present ? s_pmu.getBatteryPercent() : 100;
    p.battery_mv = s_pmu.getBattVoltage();
    p.vbus_mv = s_pmu.getVbusVoltage();
    p.sys_mv = s_pmu.getSystemVoltage();
    p.die_temp_c = s_pmu.getTemperature();
    uint8_t st = s_pmu.getChargerStatus();
    xSemaphoreGive(s_i2c_mux);

    const char *st_str = "IDLE";
    switch (st) {
        case XPOWERS_AXP2101_CHG_TRI_STATE:  st_str = "TRICKLE"; break;
        case XPOWERS_AXP2101_CHG_PRE_STATE:  st_str = "PRE-CHG"; break;
        case XPOWERS_AXP2101_CHG_CC_STATE:   st_str = "FAST CC"; break;
        case XPOWERS_AXP2101_CHG_CV_STATE:   st_str = "CV TAPER"; break;
        case XPOWERS_AXP2101_CHG_DONE_STATE: st_str = "FULL"; break;
        case XPOWERS_AXP2101_CHG_STOP_STATE: st_str = p.vbus_present ? "USB PWR" : "DISCHG"; break;
        default: break;
    }
    strlcpy(p.charge_state, st_str, sizeof(p.charge_state));

    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_power = p;
    xSemaphoreGive(s_state_mux);
}

void BoardHal::pollImu(int64_t now_us)
{
    if (!s_imu_ok) return;
    // Dynamic EWMA pedometer state (25 Hz polling)
    static float s_mag_avg = 1.0f;
    static bool s_in_peak = false;
    static int64_t s_last_step_us = 0;
    static int s_rhythm_pending = 0;
    static int64_t last_shake_us = 0;
    static int shake_count = 0;
    static bool was_tilted_away = true;

    qmi8658_data_t raw = {};
    xSemaphoreTake(s_i2c_mux, portMAX_DELAY);
    esp_err_t err = qmi8658_read_sensor_data(&s_imu, &raw);
    xSemaphoreGive(s_i2c_mux);
    if (err != ESP_OK) return;

    // waveshare__qmi8658 returns milli-g (1000.0 = 1g) when accel_unit_mps2=false -> convert to true g
    float ax_g = raw.accelX * 0.001f;
    float ay_g = raw.accelY * 0.001f;
    float az_g = raw.accelZ * 0.001f;

    float mag = std::sqrt(ax_g * ax_g + ay_g * ay_g + az_g * az_g);
    float pitch = std::atan2(ax_g, std::sqrt(ay_g * ay_g + az_g * az_g)) * 57.29578f;
    float roll  = std::atan2(ay_g, az_g) * 57.29578f;

    bool haptic_quiet = (now_us < s_haptic_quiet_until_us.load());

    // Dynamic EWMA step detector: tracks gravity baseline, requires peak > +0.14g then trough < -0.08g,
    // 260..1200 ms cadence, and a 3-step rhythmic latch so random wrist flicks are ignored.
    s_mag_avg = 0.92f * s_mag_avg + 0.08f * mag;
    float dyn = mag - s_mag_avg;
    uint32_t steps_to_add = 0;

    if (!haptic_quiet) {
        if (s_rhythm_pending > 0 && (now_us - s_last_step_us) > 1600000LL) {
            s_rhythm_pending = 0;
        }
        if (!s_in_peak && dyn > 0.14f) {
            s_in_peak = true;
        } else if (s_in_peak && dyn < -0.08f) {
            s_in_peak = false;
            int64_t dt = now_us - s_last_step_us;
            if (dt >= 260000LL) {
                if (dt <= 1200000LL) {
                    s_rhythm_pending++;
                    if (s_rhythm_pending == 3) {
                        steps_to_add = 3; // Latch confirmed walking rhythm!
                    } else if (s_rhythm_pending > 3) {
                        steps_to_add = 1;
                    }
                } else {
                    s_rhythm_pending = 1;
                }
                s_last_step_us = now_us;
            }
        }
    } else {
        s_in_peak = false;
    }

    // Optional double-shake gesture (disabled by default; true g threshold > 3.2g + haptic suppression)
    if (!haptic_quiet && s_double_shake_en.load() && mag > 3.2f && (now_us - last_shake_us) > 180000) {
        if ((now_us - last_shake_us) < 600000) {
            shake_count++;
            if (shake_count >= 2) {
                shake_count = 0;
                emitEvent(ButtonEvent::DoubleShake);
            }
        } else {
            shake_count = 1;
        }
        last_shake_us = now_us;
    }

    // Recon 3-Gesture Classifier (Fist=Observe, Circle=Active, Double-Shake=Alert)
    static int64_t s_gest_cool_us = 0;
    static int s_circle_frames = 0;
    static float s_prev_az = 1.0f;
    static int64_t s_rshake_us = 0;
    static int s_rshake_cnt = 0;
    if (!haptic_quiet && s_recon_gestures.load() && now_us > s_gest_cool_us) {
        float gyro_mag = std::sqrt(raw.gyroX * raw.gyroX + raw.gyroY * raw.gyroY + raw.gyroZ * raw.gyroZ);
        float daz = az_g - s_prev_az;

        // 1) Double-Shake -> ALERT push
        if (mag > 2.7f && (now_us - s_rshake_us) > 160000LL) {
            if ((now_us - s_rshake_us) < 650000LL) {
                s_rshake_cnt++;
                if (s_rshake_cnt >= 2) {
                    s_rshake_cnt = 0;
                    s_gest_cool_us = now_us + 1800000LL;
                    ReconPipe::instance().setMode(ReconMode::Alert);
                    ReconPipe::instance().pushEvent(
                        ReconEventType::Gesture, "IMU_DOUBLE_SHAKE",
                        "{\"gesture\":\"double_shake\",\"mode\":\"alert\"}",
                        "Gesture: Double-Shake -> ALERT", 0, 0.93f);
                    haptic(HapticPattern::Alert);
                    if (!BleRadar::instance().isScanning()) BleRadar::instance().startScan();
                }
            } else {
                s_rshake_cnt = 1;
            }
            s_rshake_us = now_us;
        } else if (gyro_mag > 250.0f) {
            // 2) Circle / Wrist-Roll -> ACTIVE recon mode
            s_circle_frames++;
            if (s_circle_frames >= 7) {
                s_circle_frames = 0;
                s_gest_cool_us = now_us + 1800000LL;
                ReconPipe::instance().setMode(ReconMode::Active);
                ReconPipe::instance().pushEvent(
                    ReconEventType::Gesture, "IMU_CIRCLE",
                    "{\"gesture\":\"circle\",\"mode\":\"active\"}",
                    "Gesture: Circle -> ACTIVE", 0, 0.89f);
                haptic(HapticPattern::DoubleClick);
                if (!BleRadar::instance().isScanning()) BleRadar::instance().startScan();
            }
        } else {
            s_circle_frames = 0;
            // 3) Fist / Sharp Down-Snap -> OBSERVE quiet mode
            if (daz < -1.35f && gyro_mag < 160.0f && mag > 1.75f) {
                s_gest_cool_us = now_us + 1800000LL;
                ReconPipe::instance().setMode(ReconMode::Observe);
                ReconPipe::instance().pushEvent(
                    ReconEventType::Gesture, "IMU_FIST",
                    "{\"gesture\":\"fist\",\"mode\":\"observe\"}",
                    "Gesture: Fist -> OBSERVE", 0, 0.87f);
                haptic(HapticPattern::Click);
            }
        }
    }
    s_prev_az = az_g;

    // Wrist-raise wake: watch transitions from tilted away to facing user (~flat)
    bool facing_user = (std::fabs(pitch) < 35.0f && std::fabs(roll) < 35.0f && az_g > 0.65f);
    if (s_wrist_wake.load() && s_screen_asleep.load() && was_tilted_away && facing_user) {
        setScreenSleep(false);
        emitEvent(ButtonEvent::WristWake);
    }
    if (!facing_user && std::fabs(roll) > 55.0f) {
        was_tilted_away = true;
    } else if (facing_user) {
        was_tilted_away = false;
    }

    uint32_t save_steps_val = 0;
    int save_steps_day = 0;
    bool need_save_steps = false;

    xSemaphoreTake(s_state_mux, portMAX_DELAY);
    s_imu_raw_pitch = pitch;
    s_imu_raw_roll  = roll;
    s_imu_data.imu_ok = true;
    s_imu_data.ax = ax_g;
    s_imu_data.ay = ay_g;
    s_imu_data.az = az_g;
    s_imu_data.gx = raw.gyroX;
    s_imu_data.gy = raw.gyroY;
    s_imu_data.gz = raw.gyroZ;
    s_imu_data.pitch = pitch - s_imu_pitch_off;
    s_imu_data.roll  = roll  - s_imu_roll_off;
    s_imu_data.magnitude_g = mag;
    if (mag > s_imu_data.peak_g) s_imu_data.peak_g = mag;
    if (steps_to_add > 0) {
        s_imu_data.steps += steps_to_add;
        if (s_imu_data.steps >= s_last_saved_steps + 25) {
            s_last_saved_steps = s_imu_data.steps;
            save_steps_val = s_imu_data.steps;
            save_steps_day = s_steps_ymd.load();
            need_save_steps = true;
        }
    }
    xSemaphoreGive(s_state_mux);

    if (need_save_steps) {
        int today = currentYmd();
        if (today != 0) {
            s_steps_ymd.store(today);
            save_steps_day = today;
        }
        ConfigStore::instance().saveSteps(save_steps_val, save_steps_day);
    }
}

void BoardHal::pollButtons(int64_t now_us)
{
    static bool boot_seen_idle = false;
    static bool boot_down = false;
    static bool boot_long_fired = false;
    static int64_t boot_press_us = 0;

    static bool pwr_down = false;
    static int64_t pwr_last_release_us = 0;
    static int pwr_clicks = 0;

    bool boot_now = (gpio_get_level(PIN_BOOT_BTN) == 0);
    if (!boot_seen_idle) {
        if (!boot_now) boot_seen_idle = true;
        boot_now = false;
    }
    if (boot_now && !boot_down) {
        boot_down = true;
        boot_long_fired = false;
        boot_press_us = now_us;
        notifyUserActivity();
    } else if (boot_now && boot_down && !boot_long_fired) {
        if ((now_us - boot_press_us) >= 1200000) {
            boot_long_fired = true;
            haptic(HapticPattern::DoubleClick);
            emitEvent(ButtonEvent::BootLong);
        }
    } else if (!boot_now && boot_down) {
        boot_down = false;
        if (!boot_long_fired && (now_us - boot_press_us) >= 35000) {
            haptic(HapticPattern::Click);
            emitEvent(ButtonEvent::BootShort);
        }
    }

    bool pwr_now = (gpio_get_level(PIN_PWR_BTN) == 1);
    if (pwr_now && !pwr_down) {
        pwr_down = true;
    } else if (!pwr_now && pwr_down) {
        pwr_down = false;
        if ((now_us - pwr_last_release_us) < 380000) {
            pwr_clicks++;
        } else {
            pwr_clicks = 1;
        }
        pwr_last_release_us = now_us;
    }

    if (pwr_clicks > 0 && !pwr_down && (now_us - pwr_last_release_us) >= 380000) {
        int clicks = pwr_clicks;
        pwr_clicks = 0;
        if (clicks >= 2) {
            notifyUserActivity();
            haptic(HapticPattern::DoubleClick);
            emitEvent(ButtonEvent::PwrDouble);
        } else {
            emitEvent(ButtonEvent::PwrShort);
        }
    }
}

void BoardHal::sensorTaskLoop()
{
    int pmu_div = 0;
    while (true) {
        int64_t now_us = esp_timer_get_time();
        pollButtons(now_us);
        pollImu(now_us);

        if ((pmu_div++ % 20) == 0) {
            pollPmu();
            // Midnight daily-step auto-reset check
            int today = currentYmd();
            int prev_day = s_steps_ymd.load();
            if (today != 0 && prev_day != 0 && today != prev_day) {
                s_steps_ymd.store(today);
                resetSteps();
            } else if (today != 0 && prev_day == 0) {
                s_steps_ymd.store(today);
            }
        }

        if (s_rtc_sync_req.exchange(false)) {
            syncRtcFromSystem();
        }

        if (s_i2c_scan_req.exchange(false)) {
            s_i2c_scanning.store(true);
            scanI2cBus();
            s_i2c_scanning.store(false);
        }

        // Auto-sleep check
        int timeout_s = s_sleep_timeout_sec.load();
        if (timeout_s > 0 && !s_screen_asleep.load()) {
            if ((now_us - s_last_activity_us.load()) > static_cast<int64_t>(timeout_s) * 1000000LL) {
                setScreenSleep(true);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

} // namespace cipher
