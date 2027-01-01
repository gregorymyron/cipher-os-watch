#include "services/wifi_recon.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include "hal/board_hal.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/recon_pipe.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "WIFI_RECON";
constexpr size_t MAX_PCAP_SNAPLEN = 256;

struct PcapFrame {
    uint32_t ts_sec;
    uint32_t ts_usec;
    uint32_t orig_len;
    uint16_t cap_len;
    uint8_t data[MAX_PCAP_SNAPLEN];
};

struct __attribute__((packed)) PcapGlobalHdr {
    uint32_t magic_number;
    uint16_t version_major;
    uint16_t version_minor;
    int32_t thiszone;
    uint32_t sigfigs;
    uint32_t snaplen;
    uint32_t network; // 105 = DLT_IEEE802_11
};

struct __attribute__((packed)) PcapRecHdr {
    uint32_t ts_sec;
    uint32_t ts_usec;
    uint32_t incl_len;
    uint32_t orig_len;
};

SemaphoreHandle_t s_mux = nullptr;
esp_netif_t *s_sta_netif = nullptr;
esp_netif_t *s_ap_netif = nullptr;

WifiStatus s_status = {};
std::vector<WifiApInfo> s_aps;
uint8_t s_ch_counts[14] = {};
int8_t s_ch_peak_rssi[14] = {};

std::atomic<bool> s_scanning{false};
std::atomic<bool> s_sniffer_active{false};
std::atomic<bool> s_sniffer_hop{true};
std::atomic<bool> s_pcap_recording{false};
std::atomic<uint8_t> s_sniffer_ch{1};

std::atomic<uint32_t> s_total_pkts{0};
std::atomic<uint32_t> s_mgmt_pkts{0};
std::atomic<uint32_t> s_data_pkts{0};
std::atomic<uint32_t> s_ctrl_pkts{0};
std::atomic<uint32_t> s_beacon_pkts{0};
std::atomic<uint32_t> s_probe_pkts{0};
std::atomic<uint32_t> s_deauth_pkts{0};
std::atomic<uint32_t> s_deauth_window{0};
std::atomic<uint32_t> s_pps{0};
std::atomic<uint32_t> s_pcap_written{0};
std::atomic<bool> s_deauth_alert{false};

char s_pcap_path[96] = {};
char s_last_probe[33] = {};
portMUX_TYPE s_probe_spin = portMUX_INITIALIZER_UNLOCKED;
char s_probe_ring[6][33] = {};
int s_probe_ring_idx = 0;
int64_t s_sniff_base_us = 0;
uint32_t s_sniff_base_sec = 0;
QueueHandle_t s_pcap_q = nullptr;
TaskHandle_t s_sniffer_task = nullptr;
bool s_sntp_started = false;
bool s_wifi_started = false;
wifi_mode_t s_applied_mode = WIFI_MODE_NULL;
std::string s_applied_ap_ssid;
std::string s_applied_ap_pass;
std::atomic<bool> s_apply_pending{false};

void onSntpSync(struct timeval *)
{
    ESP_LOGI(TAG, "SNTP time synced -> scheduling PCF85063A RTC write");
    BoardHal::instance().requestRtcSyncFromSystem();
}

void wifiEventHandler(void *, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            if (ConfigStore::instance().hasWifiSsid()) {
                esp_wifi_connect();
            }
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_status.sta_connected = false;
            s_status.sta_ip.clear();
            s_status.sta_rssi = 0;
            xSemaphoreGive(s_mux);
            if (!s_sniffer_active.load() && ConfigStore::instance().hasWifiSsid()) {
                esp_wifi_connect();
            }
        } else if (id == WIFI_EVENT_AP_START) {
            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_status.ap_active = true;
            s_status.ap_ip = "192.168.4.1";
            xSemaphoreGive(s_mux);
        } else if (id == WIFI_EVENT_AP_STOP) {
            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_status.ap_active = false;
            s_status.ap_ip.clear();
            xSemaphoreGive(s_mux);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto *ev = static_cast<ip_event_got_ip_t *>(data);
        char ip_buf[32];
        esp_ip4addr_ntoa(&ev->ip_info.ip, ip_buf, sizeof(ip_buf));
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_status.sta_connected = true;
        s_status.sta_ip = ip_buf;
        wifi_ap_record_t rec = {};
        if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) {
            s_status.sta_rssi = rec.rssi;
        }
        xSemaphoreGive(s_mux);
        ESP_LOGI(TAG, "STA connected: IP=%s", ip_buf);
        DataSync::instance().notifyWifiConnected();

        if (!s_sntp_started) {
            s_sntp_started = true;
            esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "pool.ntp.org");
            esp_sntp_setservername(1, "time.google.com");
            sntp_set_time_sync_notification_cb(onSntpSync);
            esp_sntp_init();
        }
    }
}

void promiscuousRxCb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (!s_sniffer_active.load() || !buf) return;
    auto *pkt = static_cast<wifi_promiscuous_pkt_t *>(buf);
    const uint8_t *payload = pkt->payload;
    uint32_t len = pkt->rx_ctrl.sig_len;
    if (len < 4) return;

    s_total_pkts.fetch_add(1, std::memory_order_relaxed);
    if (type == WIFI_PKT_MGMT) {
        s_mgmt_pkts.fetch_add(1, std::memory_order_relaxed);
        uint8_t fc0 = payload[0];
        uint8_t subtype = (fc0 >> 4) & 0x0F;
        if (subtype == 0x08) {
            s_beacon_pkts.fetch_add(1, std::memory_order_relaxed);
        } else if (subtype == 0x04) {
            s_probe_pkts.fetch_add(1, std::memory_order_relaxed);
            // Parse probe request SSID IE (starts at offset 24)
            if (len > 26 && payload[24] == 0) {
                uint8_t slen = payload[25];
                if (slen > 0 && slen <= 32 && (26U + slen) <= len) {
                    char ssid_tmp[33];
                    std::memcpy(ssid_tmp, &payload[26], slen);
                    ssid_tmp[slen] = '\0';
                    portENTER_CRITICAL(&s_probe_spin);
                    strlcpy(s_last_probe, ssid_tmp, sizeof(s_last_probe));
                    bool dup = false;
                    for (int i = 0; i < 6; ++i) {
                        if (std::strcmp(s_probe_ring[i], ssid_tmp) == 0) { dup = true; break; }
                    }
                    if (!dup) {
                        strlcpy(s_probe_ring[s_probe_ring_idx], ssid_tmp, 33);
                        s_probe_ring_idx = (s_probe_ring_idx + 1) % 6;
                    }
                    portEXIT_CRITICAL(&s_probe_spin);

                    if (len >= 16) {
                        char cmac[18];
                        std::snprintf(cmac, sizeof(cmac), "%02X:%02X:%02X:%02X:%02X:%02X",
                                      payload[10], payload[11], payload[12],
                                      payload[13], payload[14], payload[15]);
                        std::string vendor = ReconPipe::lookupOuiVendor(&payload[10], false);
                        char pjson[140];
                        std::snprintf(pjson, sizeof(pjson), "{\"ssid\":\"%.32s\",\"vendor\":\"%s\"}",
                                      ssid_tmp, vendor.c_str());
                        std::string sum = std::string("Probe: ") + ssid_tmp;
                        ReconPipe::instance().pushEvent(
                            ReconEventType::WifiProbe, cmac, pjson, sum,
                            pkt->rx_ctrl.rssi, 0.88f);
                    }
                }
            }
        } else if (subtype == 0x0C || subtype == 0x0A) {
            // Deauthentication (0x0C) or Disassociation (0x0A)
            s_deauth_pkts.fetch_add(1, std::memory_order_relaxed);
            s_deauth_window.fetch_add(1, std::memory_order_relaxed);
        }
    } else if (type == WIFI_PKT_DATA) {
        s_data_pkts.fetch_add(1, std::memory_order_relaxed);
    } else if (type == WIFI_PKT_CTRL) {
        s_ctrl_pkts.fetch_add(1, std::memory_order_relaxed);
    }

    if (s_pcap_recording.load() && s_pcap_q) {
        PcapFrame frame = {};
        int64_t delta_us = esp_timer_get_time() - s_sniff_base_us;
        if (delta_us < 0) delta_us = 0;
        frame.ts_sec = s_sniff_base_sec + static_cast<uint32_t>(delta_us / 1000000LL);
        frame.ts_usec = static_cast<uint32_t>(delta_us % 1000000LL);
        frame.orig_len = len;
        frame.cap_len = static_cast<uint16_t>(std::min<uint32_t>(len, MAX_PCAP_SNAPLEN));
        std::memcpy(frame.data, payload, frame.cap_len);
        // Runs in Wi-Fi driver task context (NOT ISR!)
        xQueueSend(s_pcap_q, &frame, 0);
    }
}

void snifferTaskEntry(void *arg)
{
    static_cast<WifiRecon *>(arg)->snifferWriterLoop();
}

void scanTaskEntry(void *arg)
{
    static_cast<WifiRecon *>(arg)->scanWorkerLoop();
}

} // namespace

const char *WifiApInfo::authStr() const
{
    switch (auth_mode) {
        case WIFI_AUTH_OPEN:            return "OPEN";
        case WIFI_AUTH_WEP:             return "WEP";
        case WIFI_AUTH_WPA_PSK:         return "WPA";
        case WIFI_AUTH_WPA2_PSK:        return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA/2";
        case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-E";
        case WIFI_AUTH_WPA3_PSK:        return "WPA3";
        case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA2/3";
        default:                        return "OTHER";
    }
}

std::string WifiApInfo::bssidStr() const
{
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5]);
    return buf;
}

WifiRecon &WifiRecon::instance()
{
    static WifiRecon inst;
    return inst;
}

esp_err_t WifiRecon::init()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (s_status.initialized) return ESP_OK;

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(err));
        return err;
    }

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif  = esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifiEventHandler, nullptr, nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifiEventHandler, nullptr, nullptr);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);

    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_status.initialized = true;
    xSemaphoreGive(s_mux);

    return applyConfig();
}

esp_err_t WifiRecon::applyConfig()
{
    if (!s_status.initialized) return ESP_ERR_INVALID_STATE;
    if (s_sniffer_active.load()) {
        stopSniffer();
    }
    if (s_scanning.load()) {
        esp_wifi_scan_stop();
    }

    auto cfgp = std::make_unique<OsConfig>(ConfigStore::instance().get());
    const OsConfig &cfg = *cfgp;

    wifi_mode_t mode = cfg.ap_always_on ? WIFI_MODE_APSTA : WIFI_MODE_STA;
    if (cfg.wifi_ssid.empty()) {
        mode = WIFI_MODE_APSTA; // Keep AP up when no STA configured
    }

    esp_err_t err = ESP_OK;
    if (!s_wifi_started || mode != s_applied_mode) {
        err = esp_wifi_set_mode(mode);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_wifi_set_mode failed: %s", esp_err_to_name(err));
            return err;
        }
        s_applied_mode = mode;
    }

    if (mode == WIFI_MODE_APSTA || mode == WIFI_MODE_AP) {
        std::string ap_ssid = cfg.ap_ssid.empty() ? "CIPHER-WATCH" : cfg.ap_ssid;
        if (!s_wifi_started || ap_ssid != s_applied_ap_ssid || cfg.ap_pass != s_applied_ap_pass) {
            auto ap_cfg = std::make_unique<wifi_config_t>();
            std::memset(ap_cfg.get(), 0, sizeof(wifi_config_t));
            strlcpy(reinterpret_cast<char *>(ap_cfg->ap.ssid), ap_ssid.c_str(), sizeof(ap_cfg->ap.ssid));
            ap_cfg->ap.ssid_len = static_cast<uint8_t>(std::min<size_t>(ap_ssid.size(), 32));
            if (cfg.ap_pass.size() >= 8) {
                strlcpy(reinterpret_cast<char *>(ap_cfg->ap.password), cfg.ap_pass.c_str(), sizeof(ap_cfg->ap.password));
                ap_cfg->ap.authmode = WIFI_AUTH_WPA2_PSK;
            } else {
                ap_cfg->ap.password[0] = '\0';
                ap_cfg->ap.authmode = WIFI_AUTH_OPEN;
            }
            ap_cfg->ap.channel = 6;
            ap_cfg->ap.max_connection = 4;
            err = esp_wifi_set_config(WIFI_IF_AP, ap_cfg.get());
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_wifi_set_config(AP) failed: %s", esp_err_to_name(err));
            } else {
                s_applied_ap_ssid = ap_ssid;
                s_applied_ap_pass = cfg.ap_pass;
                xSemaphoreTake(s_mux, portMAX_DELAY);
                s_status.ap_ssid = ap_ssid;
                xSemaphoreGive(s_mux);
            }
        }
    }

    if (!cfg.wifi_ssid.empty()) {
        esp_wifi_disconnect();
        auto sta_cfg = std::make_unique<wifi_config_t>();
        std::memset(sta_cfg.get(), 0, sizeof(wifi_config_t));
        strlcpy(reinterpret_cast<char *>(sta_cfg->sta.ssid), cfg.wifi_ssid.c_str(), sizeof(sta_cfg->sta.ssid));
        strlcpy(reinterpret_cast<char *>(sta_cfg->sta.password), cfg.wifi_pass.c_str(), sizeof(sta_cfg->sta.password));
        sta_cfg->sta.threshold.authmode = cfg.wifi_pass.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
        err = esp_wifi_set_config(WIFI_IF_STA, sta_cfg.get());
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_wifi_set_config(STA) failed: %s", esp_err_to_name(err));
        } else {
            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_status.sta_ssid = cfg.wifi_ssid;
            xSemaphoreGive(s_mux);
        }
    } else if (s_wifi_started) {
        esp_wifi_disconnect();
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_status.sta_ssid.clear();
        xSemaphoreGive(s_mux);
    }

    if (!s_wifi_started) {
        err = esp_wifi_start();
        if (err == ESP_OK) {
            s_wifi_started = true;
        } else {
            ESP_LOGW(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (!cfg.wifi_ssid.empty()) {
        esp_err_t cerr = esp_wifi_connect();
        if (cerr != ESP_OK && cerr != ESP_ERR_WIFI_CONN) {
            ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(cerr));
        }
    }
    return ESP_OK;
}

void WifiRecon::applyConfigAsync()
{
    if (s_apply_pending.exchange(true)) return;
    if (xTaskCreatePinnedToCore(
            [](void *arg) {
                vTaskDelay(pdMS_TO_TICKS(450));
                s_apply_pending.store(false);
                static_cast<WifiRecon *>(arg)->applyConfig();
                vTaskDelete(nullptr);
            },
            "wifi_apply", 5120, this, 4, nullptr, 0) != pdPASS) {
        s_apply_pending.store(false);
    }
}

esp_err_t WifiRecon::connectSta(const std::string &ssid, const std::string &pass)
{
    auto cfg = std::make_unique<OsConfig>(ConfigStore::instance().get());
    cfg->wifi_ssid = ssid;
    cfg->wifi_pass = pass;
    ConfigStore::instance().update(*cfg);
    applyConfigAsync();
    return ESP_OK;
}

esp_err_t WifiRecon::setApEnabled(bool enable)
{
    auto cfg = std::make_unique<OsConfig>(ConfigStore::instance().get());
    cfg->ap_always_on = enable;
    ConfigStore::instance().update(*cfg);
    applyConfigAsync();
    return ESP_OK;
}

WifiStatus WifiRecon::getStatus() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    WifiStatus copy = s_status;
    if (copy.sta_connected) {
        wifi_ap_record_t rec = {};
        if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) {
            copy.sta_rssi = rec.rssi;
        }
    }
    xSemaphoreGive(s_mux);
    return copy;
}

esp_err_t WifiRecon::startScan()
{
    if (s_scanning.exchange(true)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_sniffer_active.load()) {
        stopSniffer();
    }
    if (xTaskCreatePinnedToCore(scanTaskEntry, "wifi_scan", 4096, this, 3, nullptr, 0) != pdPASS) {
        s_scanning.store(false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void WifiRecon::scanWorkerLoop()
{
    wifi_scan_config_t scan_cfg = {};
    scan_cfg.show_hidden = true;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    scan_cfg.scan_time.active.min = 80;
    scan_cfg.scan_time.active.max = 180;

    if (esp_wifi_scan_start(&scan_cfg, true) == ESP_OK) {
        uint16_t count = 0;
        esp_wifi_scan_get_ap_num(&count);
        if (count > 64) count = 64;
        std::vector<wifi_ap_record_t> recs(count);
        if (count > 0 && esp_wifi_scan_get_ap_records(&count, recs.data()) == ESP_OK) {
            std::vector<WifiApInfo> next;
            uint8_t ch_cnt[14] = {};
            int8_t ch_peak[14];
            std::fill(std::begin(ch_peak), std::end(ch_peak), static_cast<int8_t>(-100));

            for (uint16_t i = 0; i < count; ++i) {
                WifiApInfo ap;
                ap.hidden = (recs[i].ssid[0] == '\0');
                ap.ssid = ap.hidden ? "<HIDDEN>" : reinterpret_cast<const char *>(recs[i].ssid);
                std::memcpy(ap.bssid, recs[i].bssid, 6);
                ap.rssi = recs[i].rssi;
                ap.channel = recs[i].primary;
                ap.auth_mode = recs[i].authmode;
                if (ap.channel >= 1 && ap.channel <= 13) {
                    ch_cnt[ap.channel]++;
                    if (ap.rssi > ch_peak[ap.channel]) ch_peak[ap.channel] = ap.rssi;
                }
                next.push_back(std::move(ap));
            }
            std::sort(next.begin(), next.end(), [](const WifiApInfo &a, const WifiApInfo &b) {
                return a.rssi > b.rssi;
            });

            int open_cnt = 0;
            for (const auto &a : next) {
                if (a.auth_mode == WIFI_AUTH_OPEN) open_cnt++;
            }
            std::string top_ssid = next.empty() ? "" : next[0].ssid;
            int top_rssi = next.empty() ? -100 : next[0].rssi;
            size_t total_aps = next.size();

            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_aps = std::move(next);
            std::memcpy(s_ch_counts, ch_cnt, sizeof(s_ch_counts));
            std::memcpy(s_ch_peak_rssi, ch_peak, sizeof(s_ch_peak_rssi));
            xSemaphoreGive(s_mux);

            if (total_aps > 0) {
                DataSync::instance().recordWifiScan(total_aps, open_cnt, top_ssid, top_rssi);
                auto snap = getScanResults();
                for (size_t i = 0; i < snap.size() && i < 10; ++i) {
                    const auto &a = snap[i];
                    std::string vendor = ReconPipe::lookupOuiVendor(a.bssid, true);
                    char pjson[160];
                    std::snprintf(pjson, sizeof(pjson),
                                  "{\"ssid\":\"%.32s\",\"ch\":%u,\"vendor\":\"%s\",\"enc\":\"%s\"}",
                                  a.ssid.c_str(), a.channel, vendor.c_str(), a.authStr());
                    char sum[64];
                    std::snprintf(sum, sizeof(sum), "%.20s CH%u %s",
                                  a.ssid.c_str(), a.channel, vendor.c_str());
                    ReconPipe::instance().pushEvent(
                        ReconEventType::WifiBeacon, a.bssidStr(), pjson, sum, a.rssi, 0.90f);
                }
            }
        }
    }
    s_scanning.store(false);
    vTaskDelete(nullptr);
}

bool WifiRecon::isScanning() const
{
    return s_scanning.load();
}

std::vector<WifiApInfo> WifiRecon::getScanResults() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    auto copy = s_aps;
    xSemaphoreGive(s_mux);
    return copy;
}

void WifiRecon::getChannelStats(uint8_t out_counts[14], int8_t out_peak_rssi[14]) const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    std::memcpy(out_counts, s_ch_counts, 14);
    std::memcpy(out_peak_rssi, s_ch_peak_rssi, 14);
    xSemaphoreGive(s_mux);
}

esp_err_t WifiRecon::startSniffer(bool record_pcap, bool hop_channels, uint8_t fixed_ch)
{
    if (s_sniffer_active.load()) return ESP_OK;
    // Wait for any previous sniffer writer task to finish closing PCAP cleanly
    for (int i = 0; i < 40 && s_sniffer_task != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    if (s_sniffer_task != nullptr) return ESP_ERR_INVALID_STATE;

    s_total_pkts = 0;
    s_mgmt_pkts = 0;
    s_data_pkts = 0;
    s_ctrl_pkts = 0;
    s_beacon_pkts = 0;
    s_probe_pkts = 0;
    s_deauth_pkts = 0;
    s_deauth_window = 0;
    s_pps = 0;
    s_pcap_written = 0;
    s_deauth_alert = false;
    portENTER_CRITICAL(&s_probe_spin);
    s_last_probe[0] = '\0';
    std::memset(s_probe_ring, 0, sizeof(s_probe_ring));
    s_probe_ring_idx = 0;
    portEXIT_CRITICAL(&s_probe_spin);
    s_pcap_path[0] = '\0';
    s_sniff_base_us = esp_timer_get_time();
    s_sniff_base_sec = static_cast<uint32_t>(time(nullptr));

    s_sniffer_hop.store(hop_channels);
    s_sniffer_ch.store(std::clamp<uint8_t>(fixed_ch, 1, 13));

    bool can_record = record_pcap && BoardHal::instance().getStorage().sd_mounted;
    s_pcap_recording.store(can_record);

    if (can_record && !s_pcap_q) {
        s_pcap_q = xQueueCreate(32, sizeof(PcapFrame));
    }

    wifi_promiscuous_filter_t filt = {};
    filt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA | WIFI_PROMIS_FILTER_MASK_CTRL;
    esp_wifi_set_promiscuous_filter(&filt);
    esp_wifi_set_promiscuous_rx_cb(&promiscuousRxCb);
    esp_wifi_set_promiscuous(true);
    esp_wifi_set_channel(s_sniffer_ch.load(), WIFI_SECOND_CHAN_NONE);

    s_sniffer_active.store(true);
    if (xTaskCreatePinnedToCore(snifferTaskEntry, "wifi_sniffer", 4096, this, 3, &s_sniffer_task, 1) != pdPASS) {
        s_sniffer_active.store(false);
        s_pcap_recording.store(false);
        esp_wifi_set_promiscuous(false);
        esp_wifi_set_promiscuous_rx_cb(nullptr);
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Promiscuous sniffer started (pcap=%d, hop=%d)", can_record, hop_channels);
    return ESP_OK;
}

esp_err_t WifiRecon::stopSniffer()
{
    if (!s_sniffer_active.exchange(false)) return ESP_OK;
    s_pcap_recording.store(false);
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    for (int i = 0; i < 40 && s_sniffer_task != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    // Restore STA connection cleanly after leaving promiscuous channel hopping
    if (ConfigStore::instance().hasWifiSsid()) {
        esp_wifi_connect();
    }
    ESP_LOGI(TAG, "Promiscuous sniffer stopped");
    return ESP_OK;
}

void WifiRecon::setSnifferChannel(uint8_t ch, bool hop)
{
    s_sniffer_hop.store(hop);
    ch = std::clamp<uint8_t>(ch, 1, 13);
    s_sniffer_ch.store(ch);
    if (s_sniffer_active.load()) {
        esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    }
}

void WifiRecon::snifferWriterLoop()
{
    FILE *pcap_file = nullptr;
    if (s_pcap_recording.load()) {
        time_t now = time(nullptr);
        struct tm t = {};
        localtime_r(&now, &t);
        std::snprintf(s_pcap_path, sizeof(s_pcap_path),
                      "/sdcard/cipher_os/captures/cap_%04d%02d%02d_%02d%02d%02d.pcap",
                      t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
        pcap_file = std::fopen(s_pcap_path, "wb");
        if (pcap_file) {
            PcapGlobalHdr ghdr = {
                .magic_number = 0xa1b2c3d4,
                .version_major = 2,
                .version_minor = 4,
                .thiszone = 0,
                .sigfigs = 0,
                .snaplen = MAX_PCAP_SNAPLEN,
                .network = 105, // IEEE 802.11
            };
            std::fwrite(&ghdr, sizeof(ghdr), 1, pcap_file);
            std::fflush(pcap_file);
        } else {
            s_pcap_recording.store(false);
        }
    }

    uint32_t prev_total = 0;
    int64_t last_sec_us = esp_timer_get_time();
    int64_t last_hop_us = last_sec_us;
    PcapFrame frame = {};

    while (s_sniffer_active.load()) {
        if (pcap_file && s_pcap_q && xQueueReceive(s_pcap_q, &frame, pdMS_TO_TICKS(50)) == pdTRUE) {
            PcapRecHdr rhdr = {
                .ts_sec = frame.ts_sec,
                .ts_usec = frame.ts_usec,
                .incl_len = frame.cap_len,
                .orig_len = frame.orig_len,
            };
            std::fwrite(&rhdr, sizeof(rhdr), 1, pcap_file);
            std::fwrite(frame.data, 1, frame.cap_len, pcap_file);
            uint32_t w = s_pcap_written.fetch_add(1) + 1;
            if ((w % 32) == 0) std::fflush(pcap_file);
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }

        int64_t now_us = esp_timer_get_time();
        if (s_sniffer_hop.load() && (now_us - last_hop_us) >= 350000) {
            last_hop_us = now_us;
            uint8_t ch = (s_sniffer_ch.load() % 13) + 1;
            s_sniffer_ch.store(ch);
            esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
        }

        if ((now_us - last_sec_us) >= 1000000) {
            last_sec_us = now_us;
            uint32_t cur = s_total_pkts.load();
            s_pps.store(cur - prev_total);
            prev_total = cur;

            uint32_t dw = s_deauth_window.exchange(0);
            if (dw >= 5) {
                s_deauth_alert.store(true);
                DataSync::instance().recordDeauthAlert(dw, s_sniffer_ch.load());
                if (ConfigStore::instance().isDeauthIdsAlertEnabled()) {
                    BoardHal::instance().haptic(HapticPattern::Alert);
                }
            } else {
                s_deauth_alert.store(false);
            }
        }
    }

    if (pcap_file) {
        std::fflush(pcap_file);
        std::fclose(pcap_file);
    }
    s_sniffer_task = nullptr;
    vTaskDelete(nullptr);
}

SnifferStats WifiRecon::getSnifferStats() const
{
    SnifferStats st = {};
    st.active = s_sniffer_active.load();
    st.pcap_recording = s_pcap_recording.load();
    st.channel_hop = s_sniffer_hop.load();
    st.current_channel = s_sniffer_ch.load();
    st.total_pkts = s_total_pkts.load();
    st.mgmt_pkts = s_mgmt_pkts.load();
    st.data_pkts = s_data_pkts.load();
    st.ctrl_pkts = s_ctrl_pkts.load();
    st.beacon_pkts = s_beacon_pkts.load();
    st.probe_pkts = s_probe_pkts.load();
    st.deauth_pkts = s_deauth_pkts.load();
    st.pps = s_pps.load();
    st.pcap_written_pkts = s_pcap_written.load();
    st.deauth_alert = s_deauth_alert.load();
    strlcpy(st.pcap_path, s_pcap_path, sizeof(st.pcap_path));
    portENTER_CRITICAL(&s_probe_spin);
    strlcpy(st.last_probe_ssid, s_last_probe, sizeof(st.last_probe_ssid));
    portEXIT_CRITICAL(&s_probe_spin);
    return st;
}

std::vector<std::string> WifiRecon::getRecentProbes() const
{
    std::vector<std::string> out;
    portENTER_CRITICAL(&s_probe_spin);
    for (int i = 0; i < 6; ++i) {
        int idx = (s_probe_ring_idx - 1 - i + 6) % 6;
        if (s_probe_ring[idx][0] != '\0') {
            out.emplace_back(s_probe_ring[idx]);
        }
    }
    portEXIT_CRITICAL(&s_probe_spin);
    return out;
}

int WifiRecon::probeTcpPort(const std::string &host, uint16_t port, int timeout_ms)
{
    struct addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[8];
    std::snprintf(port_str, sizeof(port_str), "%u", port);
    struct addrinfo *res = nullptr;
    if (getaddrinfo(host.c_str(), port_str, &hints, &res) != 0 || !res) {
        return -1;
    }

    int sock = socket(res->ai_family, res->ai_socktype, 0);
    if (sock < 0) {
        freeaddrinfo(res);
        return -1;
    }

    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    int64_t t0 = esp_timer_get_time();
    int rc = connect(sock, res->ai_addr, res->ai_addrlen);
    int rtt_ms = -1;
    if (rc == 0) {
        rtt_ms = 1;
    } else if (errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);
        struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
        if (select(sock + 1, nullptr, &wfds, nullptr, &tv) > 0) {
            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                rtt_ms = static_cast<int>((esp_timer_get_time() - t0) / 1000);
                if (rtt_ms < 1) rtt_ms = 1;
            }
        }
    }

    close(sock);
    freeaddrinfo(res);
    return rtt_ms;
}

std::string WifiRecon::getTelemetrySummary() const
{
    WifiStatus ws = getStatus();
    auto aps = getScanResults();
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "WiFi STA=%s(%s,%ddBm) AP=%s(%s) LastScan=%zu APs",
                  ws.sta_connected ? ws.sta_ssid.c_str() : "OFF",
                  ws.sta_ip.c_str(), ws.sta_rssi,
                  ws.ap_active ? ws.ap_ssid.c_str() : "OFF",
                  ws.ap_ip.c_str(), aps.size());
    return buf;
}

} // namespace cipher
