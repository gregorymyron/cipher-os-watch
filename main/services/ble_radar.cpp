#include "services/ble_radar.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/recon_pipe.hpp"
#include "services/wifi_recon.hpp"

extern "C" void ble_store_config_init(void);

namespace cipher {

namespace {

constexpr char TAG[] = "BLE_RADAR";

SemaphoreHandle_t s_mux = nullptr;
SemaphoreHandle_t s_hid_mux = nullptr;
std::vector<BleDeviceInfo> s_devices;

std::atomic<bool> s_inited{false};
std::atomic<bool> s_synced{false};
std::atomic<bool> s_scanning{false};
std::atomic<bool> s_continuous_scan{false};
std::atomic<bool> s_hid_adv{false};
std::atomic<uint16_t> s_conn_handle{BLE_HS_CONN_HANDLE_NONE};
std::atomic<bool> s_cfg_subscribed{false};
uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;

// GATT characteristic value handles for HOGP + Config Console
uint16_t s_hid_input_kb_handle = 0;
uint16_t s_hid_input_media_handle = 0;
uint16_t s_hid_input_mouse_handle = 0;
uint16_t s_cfg_tx_handle = 0;
uint8_t s_hid_proto_mode = 1; // Report Protocol
uint8_t s_hid_ctrl_point = 0;
uint8_t s_hid_kb_report[8] = {};
uint8_t s_hid_media_report[2] = {};
uint8_t s_hid_mouse_report[4] = {};

// BLE Config Console RX accumulator & async command/macro worker
SemaphoreHandle_t s_cfg_mux = nullptr;
SemaphoreHandle_t s_tx_mux = nullptr;
std::string s_ble_rx_buf;
QueueHandle_t s_ble_cmd_q = nullptr;
TaskHandle_t s_ble_cfg_task = nullptr;

esp_err_t notifyReport(uint16_t val_handle, const uint8_t *data, size_t len);

void sendBleConfigLine(const std::string &line)
{
    uint16_t ch = s_conn_handle.load();
    if (ch == BLE_HS_CONN_HANDLE_NONE || s_cfg_tx_handle == 0) return;

    if (s_tx_mux && xSemaphoreTake(s_tx_mux, pdMS_TO_TICKS(500)) != pdTRUE) return;

    uint16_t mtu = ble_att_mtu(ch);
    size_t chunk_sz = (mtu > 23) ? std::min<size_t>(mtu - 3, 180) : 20;

    std::string payload = line;
    if (payload.empty() || payload.back() != '\n') payload.push_back('\n');

    size_t pos = 0;
    while (pos < payload.size() && s_conn_handle.load() == ch) {
        size_t n = std::min<size_t>(chunk_sz, payload.size() - pos);
        notifyReport(s_cfg_tx_handle, reinterpret_cast<const uint8_t *>(payload.data() + pos), n);
        pos += n;
        vTaskDelay(pdMS_TO_TICKS(14));
    }

    if (s_tx_mux) xSemaphoreGive(s_tx_mux);
}

void bleCfgWorkerTask(void *)
{
    std::string *cmd_ptr = nullptr;
    while (true) {
        if (xQueueReceive(s_ble_cmd_q, &cmd_ptr, portMAX_DELAY) == pdTRUE && cmd_ptr) {
            std::string cmd = std::move(*cmd_ptr);
            delete cmd_ptr;
            cmd_ptr = nullptr;

            // Trim trailing CR/LF/spaces
            while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == '\n' || cmd.back() == ' ')) {
                cmd.pop_back();
            }
            if (cmd.empty()) continue;

            ESP_LOGI(TAG, "BLE Config cmd: %.32s", cmd.c_str());

            if (cmd == "GET_CFG") {
                sendBleConfigLine("CFG:" + ConfigStore::instance().toJson(true));
            } else if (cmd == "GET_TELE") {
                auto p = BoardHal::instance().getPower();
                auto im = BoardHal::instance().getImu();
                auto ws = WifiRecon::instance().getStatus();
                auto ds = DataSync::instance().getStats();
                auto w = DataSync::instance().getWeather();

                cJSON *root = cJSON_CreateObject();
                cJSON_AddNumberToObject(root, "batt_pct", p.battery_percent);
                cJSON_AddNumberToObject(root, "batt_mv", p.battery_mv);
                cJSON_AddStringToObject(root, "charge_state", p.charge_state);
                cJSON_AddBoolToObject(root, "sta_connected", ws.sta_connected);
                cJSON_AddStringToObject(root, "sta_ssid", ws.sta_ssid.c_str());
                cJSON_AddStringToObject(root, "sta_ip", ws.sta_ip.c_str());
                cJSON_AddStringToObject(root, "ap_ip", ws.ap_ip.c_str());
                cJSON_AddNumberToObject(root, "steps", static_cast<double>(im.steps));
                cJSON_AddNumberToObject(root, "intel_logged", static_cast<double>(ds.total_logged));
                cJSON_AddNumberToObject(root, "intel_up", static_cast<double>(ds.total_uploaded));
                cJSON_AddNumberToObject(root, "uptime_s", static_cast<double>(esp_timer_get_time() / 1000000LL));
                if (w.valid) {
                    char wbuf[64];
                    std::snprintf(wbuf, sizeof(wbuf), "%.0fF / %.0fC %s", w.temp_f, w.temp_c, w.condition);
                    cJSON_AddStringToObject(root, "weather", wbuf);
                } else {
                    cJSON_AddStringToObject(root, "weather", ws.sta_connected ? "SYNCING" : "OFFLINE");
                }
                char *s = cJSON_PrintUnformatted(root);
                cJSON_Delete(root);
                if (s) {
                    sendBleConfigLine(std::string("TELE:") + s);
                    cJSON_free(s);
                }
            } else if (cmd == "SCAN_WIFI") {
                WifiRecon::instance().startScan();
                for (int i = 0; i < 45 && WifiRecon::instance().isScanning(); ++i) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                auto aps = WifiRecon::instance().getScanResults();
                cJSON *arr = cJSON_CreateArray();
                for (size_t i = 0; i < aps.size() && i < 20; ++i) {
                    if (aps[i].hidden) continue;
                    cJSON *o = cJSON_CreateObject();
                    cJSON_AddStringToObject(o, "ssid", aps[i].ssid.c_str());
                    cJSON_AddNumberToObject(o, "rssi", aps[i].rssi);
                    cJSON_AddNumberToObject(o, "ch", aps[i].channel);
                    cJSON_AddStringToObject(o, "auth", aps[i].authStr());
                    cJSON_AddItemToArray(arr, o);
                }
                char *s = cJSON_PrintUnformatted(arr);
                cJSON_Delete(arr);
                if (s) {
                    sendBleConfigLine(std::string("WIFI:") + s);
                    cJSON_free(s);
                }
            } else if (cmd.rfind("SET_CFG:", 0) == 0) {
                std::string json = cmd.substr(8);
                std::string before_sig = ConfigStore::instance().getWifiSignature();
                if (ConfigStore::instance().applyJson(json)) {
                    std::string after_sig = ConfigStore::instance().getWifiSignature();
                    ConfigStore::instance().save();
                    bool wifi_changed = (before_sig != after_sig);
                    if (wifi_changed) {
                        WifiRecon::instance().applyConfigAsync();
                    }
                    BoardHal::instance().haptic(HapticPattern::Success);
                    sendBleConfigLine(wifi_changed
                        ? "SAVED:{\"ok\":true,\"wifi_reconnecting\":true}"
                        : "SAVED:{\"ok\":true,\"wifi_reconnecting\":false}");
                } else {
                    sendBleConfigLine("SAVED:{\"ok\":false,\"error\":\"Invalid JSON\"}");
                }
            } else if (cmd == "TEST_WEBHOOK") {
                std::string status;
                bool ok = DataSync::instance().testWebhook(status);
                cJSON *o = cJSON_CreateObject();
                cJSON_AddBoolToObject(o, "ok", ok);
                cJSON_AddStringToObject(o, "status", status.c_str());
                char *s = cJSON_PrintUnformatted(o);
                cJSON_Delete(o);
                if (s) {
                    sendBleConfigLine(std::string("WEBHOOK:") + s);
                    cJSON_free(s);
                }
            } else if (cmd.rfind("__MACRO__:", 0) == 0) {
                size_t sep = cmd.find(':', 10);
                if (sep != std::string::npos) {
                    std::string mtype = cmd.substr(10, sep - 10);
                    std::string mpay  = cmd.substr(sep + 1);
                    BleRadar::instance().runMacro(mtype, mpay);
                }
            } else if (cmd.rfind("INTEL:", 0) == 0) {
                bool ok = ReconPipe::instance().handlePhoneIntelJson(cmd.substr(6));
                sendBleConfigLine(ok ? "INTEL_ACK:{\"ok\":true}" : "INTEL_ACK:{\"ok\":false}");
            } else if (cmd.rfind("RECON_MODE:", 0) == 0) {
                std::string m = cmd.substr(11);
                for (char &c : m) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (m == "active") ReconPipe::instance().setMode(ReconMode::Active);
                else if (m == "alert") ReconPipe::instance().setMode(ReconMode::Alert);
                else ReconPipe::instance().setMode(ReconMode::Observe);
                sendBleConfigLine(std::string("MODE_ACK:{\"mode\":\"") +
                                  ReconPipe::modeStr(ReconPipe::instance().getMode()) + "\"}");
            } else if (cmd == "RECON_TEST") {
                ReconPipe::instance().emitDemoBurst();
                sendBleConfigLine("OK:RECON_TEST_QUEUED");
            } else if (cmd == "REBOOT") {
                sendBleConfigLine("OK:REBOOTING");
                vTaskDelay(pdMS_TO_TICKS(350));
                esp_restart();
            } else {
                sendBleConfigLine("ERR:UNKNOWN_CMD");
            }
        }
    }
}

// Standard USB HID Report Map:
// Report ID 1: Boot/Standard Keyboard (8 bytes: mod, reserved, 6 keycodes)
// Report ID 2: Consumer Control Media Keys & Camera Shutter (2 bytes)
// Report ID 3: Relative Mouse / Trackpad (4 bytes: buttons, dx, dy, wheel)
const uint8_t s_hid_report_map[] = {
    // Keyboard (Report ID 1)
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x06,       // Usage (Keyboard)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x01,       //   Report ID (1)
    0x05, 0x07,       //   Usage Page (Keyboard/Keypad)
    0x19, 0xE0,       //   Usage Minimum (224)
    0x29, 0xE7,       //   Usage Maximum (231)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x01,       //   Logical Maximum (1)
    0x75, 0x01,       //   Report Size (1)
    0x95, 0x08,       //   Report Count (8)
    0x81, 0x02,       //   Input (Data, Variable, Absolute) - Modifier byte
    0x95, 0x01,       //   Report Count (1)
    0x75, 0x08,       //   Report Size (8)
    0x81, 0x01,       //   Input (Constant) - Reserved
    0x95, 0x06,       //   Report Count (6)
    0x75, 0x08,       //   Report Size (8)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x65,       //   Logical Maximum (101)
    0x05, 0x07,       //   Usage Page (Keyboard/Keypad)
    0x19, 0x00,       //   Usage Minimum (0)
    0x29, 0x65,       //   Usage Maximum (101)
    0x81, 0x00,       //   Input (Data, Array) - Keycodes
    0xC0,             // End Collection
    // Consumer Control (Report ID 2)
    0x05, 0x0C,       // Usage Page (Consumer)
    0x09, 0x01,       // Usage (Consumer Control)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x02,       //   Report ID (2)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x01,       //   Logical Maximum (1)
    0x75, 0x01,       //   Report Size (1)
    0x95, 0x08,       //   Report Count (8)
    0x09, 0xCD,       //   Usage (Play/Pause)        bit 0
    0x09, 0xB5,       //   Usage (Scan Next Track)   bit 1
    0x09, 0xB6,       //   Usage (Scan Prev Track)   bit 2
    0x09, 0xE9,       //   Usage (Volume Increment)  bit 3  (also iOS/Android Camera Shutter!)
    0x09, 0xEA,       //   Usage (Volume Decrement)  bit 4
    0x09, 0xE2,       //   Usage (Mute)              bit 5
    0x09, 0xB7,       //   Usage (Stop)              bit 6
    0x09, 0xB8,       //   Usage (Eject)             bit 7
    0x81, 0x02,       //   Input (Data, Variable, Absolute)
    0x75, 0x08,       //   Report Size (8)
    0x95, 0x01,       //   Report Count (1)
    0x81, 0x01,       //   Input (Constant)
    0xC0,             // End Collection
    // Relative Mouse / Trackpad (Report ID 3)
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x02,       // Usage (Mouse)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x03,       //   Report ID (3)
    0x09, 0x01,       //   Usage (Pointer)
    0xA1, 0x00,       //   Collection (Physical)
    0x05, 0x09,       //     Usage Page (Buttons)
    0x19, 0x01,       //     Usage Minimum (Button 1)
    0x29, 0x03,       //     Usage Maximum (Button 3)
    0x15, 0x00,       //     Logical Minimum (0)
    0x25, 0x01,       //     Logical Maximum (1)
    0x95, 0x03,       //     Report Count (3)
    0x75, 0x01,       //     Report Size (1)
    0x81, 0x02,       //     Input (Data, Variable, Absolute) - 3 buttons
    0x95, 0x01,       //     Report Count (1)
    0x75, 0x05,       //     Report Size (5)
    0x81, 0x01,       //     Input (Constant) - 5 padding bits
    0x05, 0x01,       //     Usage Page (Generic Desktop)
    0x09, 0x30,       //     Usage (X)
    0x09, 0x31,       //     Usage (Y)
    0x09, 0x38,       //     Usage (Wheel)
    0x15, 0x81,       //     Logical Minimum (-127)
    0x25, 0x7F,       //     Logical Maximum (127)
    0x75, 0x08,       //     Report Size (8)
    0x95, 0x03,       //     Report Count (3)
    0x81, 0x06,       //     Input (Data, Variable, Relative)
    0xC0,             //   End Collection
    0xC0              // End Collection
};

// HID Information: bcdHID=1.11, bCountryCode=0, Flags=NormallyConnectable|RemoteWake
const uint8_t s_hid_info[4] = {0x11, 0x01, 0x00, 0x03};
const uint8_t s_report_ref_kb[2]    = {0x01, 0x01}; // Report ID 1, Input
const uint8_t s_report_ref_media[2] = {0x02, 0x01}; // Report ID 2, Input
const uint8_t s_report_ref_mouse[2] = {0x03, 0x01}; // Report ID 3, Input
const uint8_t s_pnp_id[7]           = {0x02, 0xE5, 0x02, 0x06, 0x20, 0x01, 0x00};

static int gattAccessCb(uint16_t, uint16_t, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    int id = reinterpret_cast<intptr_t>(arg);
    switch (id) {
        case 1: // HID Info
            return os_mbuf_append(ctxt->om, s_hid_info, sizeof(s_hid_info)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case 2: // Report Map
            return os_mbuf_append(ctxt->om, s_hid_report_map, sizeof(s_hid_report_map)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case 3: // Protocol Mode
            if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
                if (OS_MBUF_PKTLEN(ctxt->om) == 1) {
                    os_mbuf_copydata(ctxt->om, 0, 1, &s_hid_proto_mode);
                }
                return 0;
            }
            return os_mbuf_append(ctxt->om, &s_hid_proto_mode, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case 4: // HID Control Point
            if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && OS_MBUF_PKTLEN(ctxt->om) == 1) {
                os_mbuf_copydata(ctxt->om, 0, 1, &s_hid_ctrl_point);
            }
            return 0;
        case 5: { // Keyboard Input Report
            uint8_t rep[8];
            if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
            std::memcpy(rep, s_hid_kb_report, sizeof(rep));
            if (s_hid_mux) xSemaphoreGive(s_hid_mux);
            return os_mbuf_append(ctxt->om, rep, sizeof(rep)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 6: { // Media Input Report
            uint8_t rep[2];
            if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
            std::memcpy(rep, s_hid_media_report, sizeof(rep));
            if (s_hid_mux) xSemaphoreGive(s_hid_mux);
            return os_mbuf_append(ctxt->om, rep, sizeof(rep)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 7: // Battery Level
        {
            uint8_t lvl = static_cast<uint8_t>(BoardHal::instance().getPower().battery_percent);
            return os_mbuf_append(ctxt->om, &lvl, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 8: // PnP ID
            return os_mbuf_append(ctxt->om, s_pnp_id, sizeof(s_pnp_id)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case 9: // Manufacturer
        {
            const char *m = "CIPHER//OS";
            return os_mbuf_append(ctxt->om, m, std::strlen(m)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 10: // Report Ref KB
            return os_mbuf_append(ctxt->om, s_report_ref_kb, sizeof(s_report_ref_kb)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case 11: // Report Ref Media
            return os_mbuf_append(ctxt->om, s_report_ref_media, sizeof(s_report_ref_media)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case 12: { // Mouse Input Report
            uint8_t rep[4];
            if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
            std::memcpy(rep, s_hid_mouse_report, sizeof(rep));
            if (s_hid_mux) xSemaphoreGive(s_hid_mux);
            return os_mbuf_append(ctxt->om, rep, sizeof(rep)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 13: // Report Ref Mouse
            return os_mbuf_append(ctxt->om, s_report_ref_mouse, sizeof(s_report_ref_mouse)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case 14: // BLE Config RX (Write chunks ending in \n)
            if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && s_cfg_mux && s_ble_cmd_q) {
                uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
                if (len > 0 && len <= 512) {
                    std::string tmp(len, '\0');
                    os_mbuf_copydata(ctxt->om, 0, len, tmp.data());
                    xSemaphoreTake(s_cfg_mux, portMAX_DELAY);
                    if (s_ble_rx_buf.size() + len > 16384) {
                        s_ble_rx_buf.clear();
                    }
                    s_ble_rx_buf.append(tmp.data(), len);
                    size_t nl = std::string::npos;
                    while ((nl = s_ble_rx_buf.find('\n')) != std::string::npos) {
                        auto *line = new std::string(s_ble_rx_buf.substr(0, nl));
                        s_ble_rx_buf.erase(0, nl + 1);
                        if (xQueueSend(s_ble_cmd_q, &line, 0) != pdTRUE) {
                            delete line;
                        }
                    }
                    xSemaphoreGive(s_cfg_mux);
                }
                return 0;
            }
            return 0;
        case 15: // BLE Config TX (Read/Notify)
        {
            const char *ready = "CIPHER//OS v3.0 BLE READY\n";
            return os_mbuf_append(ctxt->om, ready, std::strlen(ready)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        default:
            return BLE_ATT_ERR_UNLIKELY;
    }
}

static ble_uuid16_t s_uuid_dis        = BLE_UUID16_INIT(0x180A);
static ble_uuid16_t s_uuid_mfr        = BLE_UUID16_INIT(0x2A29);
static ble_uuid16_t s_uuid_pnp        = BLE_UUID16_INIT(0x2A50);
static ble_uuid16_t s_uuid_bas        = BLE_UUID16_INIT(0x180F);
static ble_uuid16_t s_uuid_batt_lvl   = BLE_UUID16_INIT(0x2A19);
static ble_uuid16_t s_uuid_hid        = BLE_UUID16_INIT(0x1812);
static ble_uuid16_t s_uuid_hid_info   = BLE_UUID16_INIT(0x2A4A);
static ble_uuid16_t s_uuid_hid_map    = BLE_UUID16_INIT(0x2A4B);
static ble_uuid16_t s_uuid_hid_ctrl   = BLE_UUID16_INIT(0x2A4C);
static ble_uuid16_t s_uuid_hid_rep    = BLE_UUID16_INIT(0x2A4D);
static ble_uuid16_t s_uuid_hid_proto  = BLE_UUID16_INIT(0x2A4E);
static ble_uuid16_t s_uuid_rep_ref    = BLE_UUID16_INIT(0x2908);

// 128-bit CIPHER Config GATT Service (NUS standard UUIDs, little-endian)
// Service: 6e400001-b5a3-f393-e0a9-e50e24dcca9e
// RX:      6e400002-b5a3-f393-e0a9-e50e24dcca9e
// TX:      6e400003-b5a3-f393-e0a9-e50e24dcca9e
static ble_uuid128_t s_uuid_cfg_svc = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
static ble_uuid128_t s_uuid_cfg_rx  = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
static ble_uuid128_t s_uuid_cfg_tx  = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

static struct ble_gatt_dsc_def s_kb_dscs[] = {
    { .uuid = &s_uuid_rep_ref.u, .att_flags = BLE_ATT_F_READ, .min_key_size = 0, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(10) },
    { 0 }
};

static struct ble_gatt_dsc_def s_media_dscs[] = {
    { .uuid = &s_uuid_rep_ref.u, .att_flags = BLE_ATT_F_READ, .min_key_size = 0, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(11) },
    { 0 }
};

static struct ble_gatt_dsc_def s_mouse_dscs[] = {
    { .uuid = &s_uuid_rep_ref.u, .att_flags = BLE_ATT_F_READ, .min_key_size = 0, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(13) },
    { 0 }
};

static struct ble_gatt_chr_def s_dis_chrs[] = {
    { .uuid = &s_uuid_mfr.u, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(9), .descriptors = nullptr, .flags = BLE_GATT_CHR_F_READ, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { .uuid = &s_uuid_pnp.u, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(8), .descriptors = nullptr, .flags = BLE_GATT_CHR_F_READ, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { 0 }
};

static struct ble_gatt_chr_def s_bas_chrs[] = {
    { .uuid = &s_uuid_batt_lvl.u, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(7), .descriptors = nullptr, .flags = BLE_GATT_CHR_F_READ, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { 0 }
};

static struct ble_gatt_chr_def s_hid_chrs[] = {
    { .uuid = &s_uuid_hid_info.u,  .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(1),  .descriptors = nullptr,      .flags = BLE_GATT_CHR_F_READ, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { .uuid = &s_uuid_hid_map.u,   .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(2),  .descriptors = nullptr,      .flags = BLE_GATT_CHR_F_READ, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { .uuid = &s_uuid_hid_proto.u, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(3),  .descriptors = nullptr,      .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { .uuid = &s_uuid_hid_ctrl.u,  .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(4),  .descriptors = nullptr,      .flags = BLE_GATT_CHR_F_WRITE_NO_RSP, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { .uuid = &s_uuid_hid_rep.u,   .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(5),  .descriptors = s_kb_dscs,    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .min_key_size = 0, .val_handle = &s_hid_input_kb_handle, .cpfd = nullptr },
    { .uuid = &s_uuid_hid_rep.u,   .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(6),  .descriptors = s_media_dscs, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .min_key_size = 0, .val_handle = &s_hid_input_media_handle, .cpfd = nullptr },
    { .uuid = &s_uuid_hid_rep.u,   .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(12), .descriptors = s_mouse_dscs, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .min_key_size = 0, .val_handle = &s_hid_input_mouse_handle, .cpfd = nullptr },
    { 0 }
};

static struct ble_gatt_chr_def s_cfg_chrs[] = {
    { .uuid = &s_uuid_cfg_rx.u, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(14), .descriptors = nullptr, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP, .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr },
    { .uuid = &s_uuid_cfg_tx.u, .access_cb = gattAccessCb, .arg = reinterpret_cast<void *>(15), .descriptors = nullptr, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .min_key_size = 0, .val_handle = &s_cfg_tx_handle, .cpfd = nullptr },
    { 0 }
};

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &s_uuid_dis.u,     .includes = nullptr, .characteristics = s_dis_chrs },
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &s_uuid_bas.u,     .includes = nullptr, .characteristics = s_bas_chrs },
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &s_uuid_hid.u,     .includes = nullptr, .characteristics = s_hid_chrs },
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &s_uuid_cfg_svc.u, .includes = nullptr, .characteristics = s_cfg_chrs },
    { 0 }
};

void fingerprintDevice(BleDeviceInfo &dev, const struct ble_hs_adv_fields &fields)
{
    dev.is_tracker = false;
    dev.is_phone = false;
    dev.is_surveillance = false;
    dev.detail.clear();
    dev.fingerprint = "BLE Device";

    if (fields.mfg_data_len >= 2 && fields.mfg_data) {
        uint16_t cid = static_cast<uint16_t>(fields.mfg_data[0]) | (static_cast<uint16_t>(fields.mfg_data[1]) << 8);
        dev.company_id = cid;
        switch (cid) {
            case 0x004C: // Apple Continuity Protocol (AirPods, Call State, AirDrop, Find My)
                if (fields.mfg_data_len >= 3) {
                    uint8_t t = fields.mfg_data[2];
                    if (t == 0x12) {
                        dev.fingerprint = "AirTag/FindMy";
                        dev.is_tracker = true;
                        dev.detail = "FindMy";
                    } else if (t == 0x07) {
                        const char *model = "AirPods/Beats";
                        if (fields.mfg_data_len >= 7) {
                            uint16_t mid = (static_cast<uint16_t>(fields.mfg_data[5]) << 8) | fields.mfg_data[6];
                            switch (mid) {
                                case 0x0220: model = "AirPods 1"; break;
                                case 0x0F20: model = "AirPods 2"; break;
                                case 0x1320: model = "AirPods 3"; break;
                                case 0x1920: model = "AirPods 4"; break;
                                case 0x0E20: model = "AirPods Pro"; break;
                                case 0x1420: model = "AirPods Pro 2"; break;
                                case 0x2420: model = "AirPods Pro 2C"; break;
                                case 0x0A20: model = "AirPods Max"; break;
                                case 0x0520: model = "BeatsX"; break;
                                case 0x0620: model = "Beats Solo3"; break;
                                case 0x0B20: model = "Powerbeats Pro"; break;
                                case 0x1020: model = "Beats Flex"; break;
                                case 0x1120: model = "Beats Studio"; break;
                                case 0x1620: model = "Beats Buds+"; break;
                                case 0x1720: model = "Beats Pro"; break;
                                default: break;
                            }
                        }
                        dev.fingerprint = model;
                        dev.detail = "Audio";
                    } else if (t == 0x10) {
                        dev.fingerprint = "iPhone/iPad";
                        dev.is_phone = true;
                        if (fields.mfg_data_len >= 6) {
                            uint8_t act = fields.mfg_data[4] & 0x0F;
                            if (act == 0x0A) dev.detail = "On Call";
                            else if (act == 0x0B || act == 0x07 || act == 0x01) dev.detail = "Screen ON";
                            else if (act != 0) dev.detail = "Active";
                            else dev.detail = "Idle";
                        }
                    } else if (t == 0x05) {
                        dev.fingerprint = "iPhone AirDrop";
                        dev.is_phone = true;
                        dev.detail = "AirDrop";
                    } else if (t == 0x0C || t == 0x0F) {
                        dev.fingerprint = "iPhone/Apple";
                        dev.is_phone = true;
                        dev.detail = "Handoff";
                    } else if (t == 0x09) {
                        dev.fingerprint = "Apple AirPlay";
                        dev.detail = "AirPlay";
                    } else {
                        dev.fingerprint = "Apple Device";
                        dev.is_phone = true;
                    }
                } else {
                    dev.fingerprint = "Apple Device";
                    dev.is_phone = true;
                }
                break;
            case 0x0075:
                dev.fingerprint = "Samsung Galaxy";
                dev.is_phone = true;
                break;
            case 0x00E0:
                dev.fingerprint = "Android/Pixel";
                dev.is_phone = true;
                break;
            case 0x058E:
            case 0x01AB:
                dev.fingerprint = "Meta Glasses";
                dev.is_surveillance = true;
                dev.detail = "Smart Cam";
                break;
            case 0x0006: dev.fingerprint = "Microsoft"; break;
            case 0x0059: dev.fingerprint = "Nordic Semi"; break;
            case 0x02E5: dev.fingerprint = "Espressif"; break;
            case 0x0087: dev.fingerprint = "Garmin"; break;
            case 0x0157:
            case 0x038F:
                dev.fingerprint = "Xiaomi/Phone";
                dev.is_phone = true;
                break;
            case 0x0171: dev.fingerprint = "Amazon"; break;
            case 0x012D: dev.fingerprint = "Sony Audio"; break;
            default: break;
        }
    }

    for (int i = 0; i < fields.num_uuids16; ++i) {
        uint16_t u = fields.uuids16[i].value;
        if (u == 0xFEED) { dev.fingerprint = "Tile Tracker"; dev.is_tracker = true; }
        else if (u == 0xFD5A) { dev.fingerprint = "SmartTag"; dev.is_tracker = true; dev.is_phone = false; }
        else if (u == 0xFE2C) { dev.fingerprint = "Android Phone"; dev.is_phone = true; dev.detail = "Fast Pair"; }
        else if (u == 0xFCF1 || u == 0xFEAA) { dev.fingerprint = "Android FindMy"; dev.is_phone = true; }
        else if (u == 0x3080 || u == 0x3081 || u == 0x3082) { dev.fingerprint = "Flipper Zero"; dev.is_surveillance = true; }
        else if (u == 0x1812) { dev.fingerprint = "BLE HID"; }
        else if (u == 0x180D) { dev.fingerprint = "Heart Monitor"; }
    }

    if (!dev.name.empty()) {
        std::string low = dev.name;
        for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (low.find("flipper") != std::string::npos) { dev.fingerprint = "Flipper Zero"; dev.is_surveillance = true; }
        else if (low.find("flock") != std::string::npos || low.find("penguin") != std::string::npos || low.find("fs_ext") != std::string::npos) {
            dev.fingerprint = "Flock ALPR"; dev.is_surveillance = true; dev.detail = "Plate Cam";
        }
        else if (low.find("axon") != std::string::npos || low.find("taser") != std::string::npos || low.find("bodycam") != std::string::npos) {
            dev.fingerprint = "Axon BodyCam"; dev.is_surveillance = true; dev.detail = "BodyCam";
        }
        else if (low.find("wyze") != std::string::npos || low.find("ring") != std::string::npos ||
                 low.find("blink") != std::string::npos || low.find("arlo") != std::string::npos ||
                 low.find("reolink") != std::string::npos || low.find("eufy") != std::string::npos) {
            dev.fingerprint = "Smart Camera"; dev.is_surveillance = true;
        }
        else if (low.find("airtag") != std::string::npos) { dev.fingerprint = "AirTag"; dev.is_tracker = true; }
        else if (low.find("tile") != std::string::npos) { dev.fingerprint = "Tile Tracker"; dev.is_tracker = true; }
        else if (low.find("smarttag") != std::string::npos) { dev.fingerprint = "SmartTag"; dev.is_tracker = true; }
        else if (low.find("iphone") != std::string::npos) { dev.fingerprint = "iPhone"; dev.is_phone = true; }
        else if (low.find("galaxy") != std::string::npos || low.find("s21") != std::string::npos ||
                 low.find("s22") != std::string::npos || low.find("s23") != std::string::npos ||
                 low.find("s24") != std::string::npos || low.find("s25") != std::string::npos) {
            dev.fingerprint = "Samsung Galaxy"; dev.is_phone = true;
        }
        else if (low.find("pixel") != std::string::npos || low.find("oneplus") != std::string::npos ||
                 low.find("motorola") != std::string::npos || low.find("android") != std::string::npos) {
            dev.fingerprint = "Android Phone"; dev.is_phone = true;
        }
    }
}

void startHidAdvInternal();

int gapEventCb(struct ble_gap_event *event, void *)
{
    switch (event->type) {
        case BLE_GAP_EVENT_DISC: {
            struct ble_hs_adv_fields fields = {};
            ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data);

            bool newly_found_alert = false;
            std::string alert_kind, alert_name, alert_mac;
            int alert_rssi = event->disc.rssi;
            int64_t now_us = esp_timer_get_time();

            xSemaphoreTake(s_mux, portMAX_DELAY);
            auto it = std::find_if(s_devices.begin(), s_devices.end(), [&](const BleDeviceInfo &d) {
                return std::memcmp(d.addr, event->disc.addr.val, 6) == 0;
            });

            if (it == s_devices.end()) {
                if (s_devices.size() >= 64) {
                    // Evict stalest (>45s) non-alert device so radar stays fresh in crowded areas
                    auto evict_it = s_devices.end();
                    int64_t oldest_us = now_us - 45000000LL;
                    for (auto e = s_devices.begin(); e != s_devices.end(); ++e) {
                        if (!e->is_tracker && !e->is_surveillance && e->last_seen_us < oldest_us) {
                            oldest_us = e->last_seen_us;
                            evict_it = e;
                        }
                    }
                    if (evict_it != s_devices.end()) {
                        s_devices.erase(evict_it);
                    }
                }
                if (s_devices.size() < 64) {
                    BleDeviceInfo d;
                    std::memcpy(d.addr, event->disc.addr.val, 6);
                    d.addr_type = event->disc.addr.type;
                    d.rssi = event->disc.rssi;
                    if (fields.name && fields.name_len > 0) {
                        d.name.assign(reinterpret_cast<const char *>(fields.name), fields.name_len);
                    }
                    fingerprintDevice(d, fields);
                    d.last_seen_us = now_us;
                    d.seen_count = 1;
                    if (d.is_tracker || d.is_surveillance) {
                        newly_found_alert = true;
                        alert_kind = d.fingerprint;
                        alert_name = d.name.empty() ? d.fingerprint : d.name;
                        alert_mac = d.addrStr();
                    }
                    s_devices.push_back(std::move(d));
                }
            } else {
                it->rssi = event->disc.rssi;
                it->last_seen_us = now_us;
                it->seen_count++;
                if (it->name.empty() && fields.name && fields.name_len > 0) {
                    it->name.assign(reinterpret_cast<const char *>(fields.name), fields.name_len);
                    fingerprintDevice(*it, fields);
                }
            }
            xSemaphoreGive(s_mux);

            if (newly_found_alert) {
                BoardHal::instance().haptic(HapticPattern::DoubleClick);
                DataSync::instance().recordBleAlert(alert_kind, alert_name, alert_mac, alert_rssi);
            }

            // Stream decoded Apple Continuity & Find My events into ReconPipe (rate-limited inside ReconPipe)
            if (fields.mfg_data_len >= 3 && fields.mfg_data) {
                uint16_t cid = static_cast<uint16_t>(fields.mfg_data[0]) | (static_cast<uint16_t>(fields.mfg_data[1]) << 8);
                if (cid == 0x004C) {
                    uint8_t sub = fields.mfg_data[2];
                    char mac_s[18];
                    std::snprintf(mac_s, sizeof(mac_s), "%02X:%02X:%02X:%02X:%02X:%02X",
                                  event->disc.addr.val[5], event->disc.addr.val[4], event->disc.addr.val[3],
                                  event->disc.addr.val[2], event->disc.addr.val[1], event->disc.addr.val[0]);
                    BleDeviceInfo tmp;
                    fingerprintDevice(tmp, fields);
                    if (sub == 0x12) {
                        ReconPipe::instance().pushEvent(
                            ReconEventType::BleFindMy, mac_s,
                            "{\"tag\":\"AirTag/FindMy\"}",
                            "Find My Beacon", event->disc.rssi, 0.92f);
                    } else if (sub == 0x07 || sub == 0x05 || sub == 0x10) {
                        char pbuf[160];
                        std::snprintf(pbuf, sizeof(pbuf),
                                      "{\"model\":\"%s\",\"state\":\"%s\",\"airdrop\":%s,\"call\":%s}",
                                      tmp.fingerprint.c_str(),
                                      tmp.detail.empty() ? "idle" : tmp.detail.c_str(),
                                      (sub == 0x05) ? "true" : "false",
                                      (tmp.detail == "On Call") ? "true" : "false");
                        std::string sum = tmp.fingerprint + (tmp.detail.empty() ? "" : (" · " + tmp.detail));
                        ReconPipe::instance().pushEvent(
                            ReconEventType::BleApple, mac_s, pbuf, sum, event->disc.rssi,
                            (sub == 0x07 || sub == 0x05) ? 0.94f : 0.85f);
                    }
                }
            }
            return 0;
        }
        case BLE_GAP_EVENT_DISC_COMPLETE:
            s_scanning.store(false);
            if (s_continuous_scan.load() && s_synced.load()) {
                BleRadar::instance().startScan();
            }
            return 0;

        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                s_conn_handle.store(event->connect.conn_handle);
                s_cfg_subscribed.store(false);
                s_hid_adv.store(false);
                if (s_cfg_mux) {
                    xSemaphoreTake(s_cfg_mux, portMAX_DELAY);
                    s_ble_rx_buf.clear();
                    xSemaphoreGive(s_cfg_mux);
                }
                BoardHal::instance().haptic(HapticPattern::Success);
                ESP_LOGI(TAG, "BLE client connected (handle=%u)", event->connect.conn_handle);
            } else {
                startHidAdvInternal();
            }
            return 0;

        case BLE_GAP_EVENT_DISCONNECT:
            s_conn_handle.store(BLE_HS_CONN_HANDLE_NONE);
            s_cfg_subscribed.store(false);
            ESP_LOGI(TAG, "BLE client disconnected (reason=%d) — resuming ADV", event->disconnect.reason);
            startHidAdvInternal();
            return 0;

        case BLE_GAP_EVENT_ENC_CHANGE:
            ESP_LOGI(TAG, "BLE encryption changed (status=%d)", event->enc_change.status);
            return 0;

        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
                ble_store_util_delete_peer(&desc.peer_id_addr);
            }
            ESP_LOGI(TAG, "BLE repeat pairing -> cleared stale bond & retrying");
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }

        case BLE_GAP_EVENT_SUBSCRIBE:
            if (event->subscribe.attr_handle == s_cfg_tx_handle) {
                s_cfg_subscribed.store(event->subscribe.cur_notify != 0);
                ESP_LOGI(TAG, "BLE Config TX subscribed=%d", event->subscribe.cur_notify);
            }
            return 0;

        case BLE_GAP_EVENT_MTU:
            ESP_LOGI(TAG, "BLE MTU updated: %u", event->mtu.value);
            return 0;

        default:
            return 0;
    }
}

void startHidAdvInternal()
{
    if (!s_synced.load()) return;

    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.appearance = 0x03C1; // HID Keyboard
    fields.appearance_is_present = 1;

    static ble_uuid16_t hid_uuid = BLE_UUID16_INIT(0x1812);
    fields.uuids16 = &hid_uuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    const char *name = "CIPHER-WATCH";
    fields.name = reinterpret_cast<const uint8_t *>(name);
    fields.name_len = static_cast<uint8_t>(std::strlen(name));
    fields.name_is_complete = 1;

    ble_gap_adv_set_fields(&fields);

    // Put 128-bit CIPHER Config Service UUID in Scan Response for instant Web Bluetooth discovery
    struct ble_hs_adv_fields rsp = {};
    rsp.uuids128 = &s_uuid_cfg_svc;
    rsp.num_uuids128 = 1;
    rsp.uuids128_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);

    struct ble_gap_adv_params adv_params = {};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    int rc = ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &adv_params, gapEventCb, nullptr);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        s_hid_adv.store(true);
    } else {
        ESP_LOGW(TAG, "ble_gap_adv_start rc=%d", rc);
    }
}

void onBleSync()
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_synced.store(true);
    ESP_LOGI(TAG, "NimBLE synced (addr_type=%u) -> auto-advertising CIPHER-WATCH", s_own_addr_type);
    startHidAdvInternal();
}

void onBleReset(int reason)
{
    ESP_LOGW(TAG, "NimBLE reset reason=%d", reason);
    s_synced.store(false);
}

void nimbleHostTask(void *)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

// ASCII to USB HID usage code + shift flag
bool asciiToHid(char ch, uint8_t &mod, uint8_t &code)
{
    mod = 0;
    code = 0;
    if (ch >= 'a' && ch <= 'z') { code = static_cast<uint8_t>(0x04 + (ch - 'a')); return true; }
    if (ch >= 'A' && ch <= 'Z') { mod = 0x02; code = static_cast<uint8_t>(0x04 + (ch - 'A')); return true; }
    if (ch >= '1' && ch <= '9') { code = static_cast<uint8_t>(0x1E + (ch - '1')); return true; }
    if (ch == '0') { code = 0x27; return true; }
    switch (ch) {
        case '\n': case '\r': code = 0x28; return true;
        case '\t': code = 0x2B; return true;
        case ' ':  code = 0x2C; return true;
        case '-':  code = 0x2D; return true;
        case '_':  mod = 0x02; code = 0x2D; return true;
        case '=':  code = 0x2E; return true;
        case '+':  mod = 0x02; code = 0x2E; return true;
        case '[':  code = 0x2F; return true;
        case '{':  mod = 0x02; code = 0x2F; return true;
        case ']':  code = 0x30; return true;
        case '}':  mod = 0x02; code = 0x30; return true;
        case '\\': code = 0x31; return true;
        case '|':  mod = 0x02; code = 0x31; return true;
        case ';':  code = 0x33; return true;
        case ':':  mod = 0x02; code = 0x33; return true;
        case '\'': code = 0x34; return true;
        case '"':  mod = 0x02; code = 0x34; return true;
        case '`':  code = 0x35; return true;
        case '~':  mod = 0x02; code = 0x35; return true;
        case ',':  code = 0x36; return true;
        case '<':  mod = 0x02; code = 0x36; return true;
        case '.':  code = 0x37; return true;
        case '>':  mod = 0x02; code = 0x37; return true;
        case '/':  code = 0x38; return true;
        case '?':  mod = 0x02; code = 0x38; return true;
        case '!':  mod = 0x02; code = 0x1E; return true;
        case '@':  mod = 0x02; code = 0x1F; return true;
        case '#':  mod = 0x02; code = 0x20; return true;
        case '$':  mod = 0x02; code = 0x21; return true;
        case '%':  mod = 0x02; code = 0x22; return true;
        case '^':  mod = 0x02; code = 0x23; return true;
        case '&':  mod = 0x02; code = 0x24; return true;
        case '*':  mod = 0x02; code = 0x25; return true;
        case '(':  mod = 0x02; code = 0x26; return true;
        case ')':  mod = 0x02; code = 0x27; return true;
        default: return false;
    }
}

esp_err_t notifyReport(uint16_t val_handle, const uint8_t *data, size_t len)
{
    uint16_t ch = s_conn_handle.load();
    if (ch == BLE_HS_CONN_HANDLE_NONE || val_handle == 0) return ESP_ERR_INVALID_STATE;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (!om) return ESP_ERR_NO_MEM;
    int rc = ble_gatts_notify_custom(ch, val_handle, om);
    return (rc == 0) ? ESP_OK : ESP_FAIL;
}

} // namespace

std::string BleDeviceInfo::addrStr() const
{
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
    return buf;
}

BleRadar &BleRadar::instance()
{
    static BleRadar inst;
    return inst;
}

esp_err_t BleRadar::init()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_hid_mux) s_hid_mux = xSemaphoreCreateMutex();
    if (!s_cfg_mux) s_cfg_mux = xSemaphoreCreateMutex();
    if (!s_tx_mux) s_tx_mux = xSemaphoreCreateMutex();
    if (!s_ble_cmd_q) s_ble_cmd_q = xQueueCreate(8, sizeof(std::string *));
    if (s_inited.exchange(true)) return ESP_OK;

    if (!s_ble_cfg_task) {
        xTaskCreatePinnedToCoreWithCaps(
            bleCfgWorkerTask, "ble_cfg", 8192, nullptr, 3, &s_ble_cfg_task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
        s_inited.store(false);
        return err;
    }

    ble_hs_cfg.sync_cb = onBleSync;
    ble_hs_cfg.reset_cb = onBleReset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_store_config_init();

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("CIPHER-WATCH");
    ble_svc_gap_device_appearance_set(0x03C1);

    ble_gatts_count_cfg(s_gatt_svcs);
    ble_gatts_add_svcs(s_gatt_svcs);

    nimble_port_freertos_init(nimbleHostTask);
    ESP_LOGI(TAG, "BLE Radar + HOGP HID initialized");
    return ESP_OK;
}

esp_err_t BleRadar::startScan()
{
    if (!s_synced.load()) return ESP_ERR_INVALID_STATE;
    if (s_scanning.load()) return ESP_OK;

    struct ble_gap_disc_params params = {};
    params.filter_duplicates = 0;
    params.passive = 0; // Active scan to grab scan response names
    params.itvl = 0x50;
    params.window = 0x30;
    int rc = ble_gap_disc(s_own_addr_type, 20000, &params, gapEventCb, nullptr);
    if (rc == 0) {
        s_scanning.store(true);
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t BleRadar::stopScan()
{
    s_continuous_scan.store(false);
    if (!s_scanning.load()) return ESP_OK;
    ble_gap_disc_cancel();
    s_scanning.store(false);
    return ESP_OK;
}

void BleRadar::setContinuousScan(bool enable)
{
    s_continuous_scan.store(enable);
    if (enable && !s_scanning.load()) {
        startScan();
    }
}

bool BleRadar::isScanning() const { return s_scanning.load(); }

void BleRadar::clearDevices()
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_devices.clear();
    xSemaphoreGive(s_mux);
}

std::vector<BleDeviceInfo> BleRadar::getDevices() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    auto copy = s_devices;
    xSemaphoreGive(s_mux);
    std::sort(copy.begin(), copy.end(), [](const BleDeviceInfo &a, const BleDeviceInfo &b) {
        bool a_alert = (a.is_tracker || a.is_surveillance);
        bool b_alert = (b.is_tracker || b.is_surveillance);
        if (a_alert != b_alert) return a_alert > b_alert;
        return a.rssi > b.rssi;
    });
    return copy;
}

int BleRadar::getTrackerCount() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    int n = 0;
    for (const auto &d : s_devices) {
        if (d.is_tracker) n++;
    }
    xSemaphoreGive(s_mux);
    return n;
}

esp_err_t BleRadar::setHidAdvertising(bool enable)
{
    if (!s_synced.load()) return ESP_ERR_INVALID_STATE;
    if (enable) {
        startHidAdvInternal();
    } else {
        s_hid_adv.store(false);
        ble_gap_adv_stop();
    }
    return ESP_OK;
}

bool BleRadar::isHidAdvertising() const { return s_hid_adv.load(); }
bool BleRadar::isHidConnected() const { return s_conn_handle.load() != BLE_HS_CONN_HANDLE_NONE; }

esp_err_t BleRadar::sendKeyCombo(const std::string &combo)
{
    if (!isHidConnected()) return ESP_ERR_INVALID_STATE;

    // Consumer media keys
    uint8_t media_bit = 0;
    if (combo == "MEDIA_PLAY") media_bit = (1U << 0);
    else if (combo == "MEDIA_NEXT") media_bit = (1U << 1);
    else if (combo == "MEDIA_PREV") media_bit = (1U << 2);
    else if (combo == "MEDIA_VOL_UP") media_bit = (1U << 3);
    else if (combo == "MEDIA_VOL_DN") media_bit = (1U << 4);
    else if (combo == "MEDIA_MUTE") media_bit = (1U << 5);

    if (media_bit != 0) {
        uint8_t rep[2] = {media_bit, 0};
        if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
        std::memcpy(s_hid_media_report, rep, 2);
        if (s_hid_mux) xSemaphoreGive(s_hid_mux);
        notifyReport(s_hid_input_media_handle, rep, 2);
        vTaskDelay(pdMS_TO_TICKS(30));
        rep[0] = 0;
        if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
        std::memcpy(s_hid_media_report, rep, 2);
        if (s_hid_mux) xSemaphoreGive(s_hid_mux);
        return notifyReport(s_hid_input_media_handle, rep, 2);
    }

    // Keyboard modifier+key combo like "CTRL+ALT+T", "GUI+L"
    uint8_t mod = 0;
    uint8_t key = 0;
    size_t start = 0;
    while (start < combo.size()) {
        size_t plus = combo.find('+', start);
        std::string tok = (plus == std::string::npos) ? combo.substr(start) : combo.substr(start, plus - start);
        for (char &c : tok) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (tok == "CTRL") mod |= 0x01;
        else if (tok == "SHIFT") mod |= 0x02;
        else if (tok == "ALT") mod |= 0x04;
        else if (tok == "GUI" || tok == "WIN" || tok == "CMD") mod |= 0x08;
        else if (tok == "ENTER") key = 0x28;
        else if (tok == "ESC") key = 0x29;
        else if (tok == "TAB") key = 0x2B;
        else if (tok == "SPACE") key = 0x2C;
        else if (tok.size() == 1) {
            uint8_t dummy = 0;
            asciiToHid(static_cast<char>(std::tolower(static_cast<unsigned char>(tok[0]))), dummy, key);
        }
        if (plus == std::string::npos) break;
        start = plus + 1;
    }

    uint8_t rep[8] = {};
    rep[0] = mod;
    rep[2] = key;
    if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
    std::memcpy(s_hid_kb_report, rep, 8);
    if (s_hid_mux) xSemaphoreGive(s_hid_mux);
    notifyReport(s_hid_input_kb_handle, rep, 8);
    vTaskDelay(pdMS_TO_TICKS(35));
    std::memset(rep, 0, 8);
    if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
    std::memcpy(s_hid_kb_report, rep, 8);
    if (s_hid_mux) xSemaphoreGive(s_hid_mux);
    return notifyReport(s_hid_input_kb_handle, rep, 8);
}

esp_err_t BleRadar::sendText(const std::string &text)
{
    if (!isHidConnected()) return ESP_ERR_INVALID_STATE;
    for (char ch : text) {
        uint8_t mod = 0, code = 0;
        if (!asciiToHid(ch, mod, code)) continue;
        uint8_t rep[8] = {};
        rep[0] = mod;
        rep[2] = code;
        if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
        std::memcpy(s_hid_kb_report, rep, 8);
        if (s_hid_mux) xSemaphoreGive(s_hid_mux);
        notifyReport(s_hid_input_kb_handle, rep, 8);
        vTaskDelay(pdMS_TO_TICKS(18));
        std::memset(rep, 0, 8);
        if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
        std::memcpy(s_hid_kb_report, rep, 8);
        if (s_hid_mux) xSemaphoreGive(s_hid_mux);
        notifyReport(s_hid_input_kb_handle, rep, 8);
        vTaskDelay(pdMS_TO_TICKS(18));
    }
    return ESP_OK;
}

esp_err_t BleRadar::runMacro(const std::string &type, const std::string &payload)
{
    if (type == "combo") return sendKeyCombo(payload);
    return sendText(payload);
}

void BleRadar::runMacroAsync(const std::string &type, const std::string &payload)
{
    if (!s_ble_cmd_q) return;
    auto *cmd = new std::string("__MACRO__:" + type + ":" + payload);
    if (xQueueSend(s_ble_cmd_q, &cmd, 0) != pdTRUE) {
        delete cmd;
    }
}

esp_err_t BleRadar::sendMouseMove(int8_t dx, int8_t dy, uint8_t buttons, int8_t wheel)
{
    if (!isHidConnected()) return ESP_ERR_INVALID_STATE;
    uint8_t rep[4] = {
        static_cast<uint8_t>(buttons & 0x07),
        static_cast<uint8_t>(dx),
        static_cast<uint8_t>(dy),
        static_cast<uint8_t>(wheel),
    };
    if (s_hid_mux) xSemaphoreTake(s_hid_mux, portMAX_DELAY);
    std::memcpy(s_hid_mouse_report, rep, 4);
    if (s_hid_mux) xSemaphoreGive(s_hid_mux);
    return notifyReport(s_hid_input_mouse_handle, rep, sizeof(rep));
}

esp_err_t BleRadar::sendMouseClick(uint8_t button_mask)
{
    if (!isHidConnected()) return ESP_ERR_INVALID_STATE;
    sendMouseMove(0, 0, button_mask, 0);
    vTaskDelay(pdMS_TO_TICKS(28));
    return sendMouseMove(0, 0, 0, 0);
}

esp_err_t BleRadar::sendCameraShutter()
{
    // Volume Increment triggers camera shutter on iOS and Android stock camera apps
    return sendKeyCombo("MEDIA_VOL_UP");
}

int BleRadar::getPhoneCount() const
{
    int cnt = 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    for (const auto &d : s_devices) {
        if (d.is_phone) cnt++;
    }
    xSemaphoreGive(s_mux);
    return cnt;
}

int BleRadar::getSurveillanceCount() const
{
    int cnt = 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    for (const auto &d : s_devices) {
        if (d.is_surveillance) cnt++;
    }
    xSemaphoreGive(s_mux);
    return cnt;
}

std::string BleRadar::getTelemetrySummary() const
{
    auto devs = getDevices();
    char buf[160];
    std::snprintf(buf, sizeof(buf), "BLE=%zu (%d phones, %d trackers, %d cams/alerts) HID=%s",
                  devs.size(), getPhoneCount(), getTrackerCount(), getSurveillanceCount(),
                  isHidConnected() ? "PAIRED" : "IDLE");
    return buf;
}

bool BleRadar::isConfigSubscribed() const
{
    return (s_conn_handle.load() != BLE_HS_CONN_HANDLE_NONE &&
            s_cfg_tx_handle != 0 &&
            s_cfg_subscribed.load());
}

void BleRadar::sendConfigLine(const std::string &line)
{
    sendBleConfigLine(line);
}

} // namespace cipher
