#include "services/recon_pipe.hpp"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

#include "hal/board_hal.hpp"
#include "services/ble_radar.hpp"
#include "services/wifi_recon.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "RECON_PIPE";
constexpr int TCP_PORT = 8787;
constexpr int MAX_TCP_CLIENTS = 2;
constexpr size_t MAX_RING_EVENTS = 24;
constexpr size_t DEDUPE_SLOTS = 16;

struct RawEventMsg {
    int64_t timestamp_ms;
    ReconEventType type;
    char hash[13];
    int rssi;
    float confidence;
    char payload[180];
    char summary[64];
};

struct DedupeEntry {
    ReconEventType type;
    char hash[13];
    int64_t last_us;
};

SemaphoreHandle_t s_mux = nullptr;
QueueHandle_t s_evt_q = nullptr;
QueueHandle_t s_tx_q = nullptr; // For out-of-band EXEC frames
TaskHandle_t s_task = nullptr;

std::atomic<uint8_t> s_mode{static_cast<uint8_t>(ReconMode::Observe)};
std::deque<ReconEvent> s_ring;
PhoneIntel s_intel;
ReconStats s_stats;
DedupeEntry s_dedupe[DEDUPE_SLOTS] = {};
size_t s_dedupe_cursor = 0;

int s_listen_fd = -1;
int s_clients[MAX_TCP_CLIENTS] = {-1, -1};
std::string s_client_rx[MAX_TCP_CLIENTS];

int64_t currentEpochMs()
{
    time_t now = time(nullptr);
    if (now > 1700000000) {
        return static_cast<int64_t>(now) * 1000LL + ((esp_timer_get_time() / 1000LL) % 1000LL);
    }
    return esp_timer_get_time() / 1000LL;
}

void setNonBlocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

void closeClient(int idx)
{
    if (s_clients[idx] >= 0) {
        close(s_clients[idx]);
        s_clients[idx] = -1;
    }
    s_client_rx[idx].clear();
}

void ensureTcpServer()
{
    if (s_listen_fd >= 0) return;
    auto ws = WifiRecon::instance().getStatus();
    if (!ws.initialized) return;

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setNonBlocking(fd);

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(TCP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
        listen(fd, 2) != 0) {
        close(fd);
        return;
    }
    s_listen_fd = fd;
    ESP_LOGI(TAG, "Recon outbound TCP pipe listening on port %d", TCP_PORT);
}

void broadcastTcpLine(const std::string &line, uint32_t &sent_count)
{
    std::string wire = line + "\n";
    bool any = false;
    for (int i = 0; i < MAX_TCP_CLIENTS; ++i) {
        if (s_clients[i] < 0) continue;
        ssize_t r = send(s_clients[i], wire.data(), wire.size(), MSG_DONTWAIT);
        if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            closeClient(i);
        } else if (r > 0) {
            any = true;
        }
    }
    if (any) ++sent_count;
}

void handleInboundLine(const std::string &line)
{
    if (line.rfind("INTEL:", 0) == 0) {
        ReconPipe::instance().handlePhoneIntelJson(line.substr(6));
    } else if (line.rfind("MODE:", 0) == 0 || line.rfind("RECON_MODE:", 0) == 0) {
        std::string m = (line[0] == 'M') ? line.substr(5) : line.substr(11);
        for (char &c : m) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (m == "active") ReconPipe::instance().setMode(ReconMode::Active);
        else if (m == "alert") ReconPipe::instance().setMode(ReconMode::Alert);
        else ReconPipe::instance().setMode(ReconMode::Observe);
    } else if (line == "TEST" || line == "RECON_TEST") {
        ReconPipe::instance().emitDemoBurst();
    }
}

void pollTcpClients()
{
    ensureTcpServer();
    if (s_listen_fd < 0) return;

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(s_listen_fd, &rfds);
    int maxfd = s_listen_fd;
    for (int i = 0; i < MAX_TCP_CLIENTS; ++i) {
        if (s_clients[i] >= 0) {
            FD_SET(s_clients[i], &rfds);
            if (s_clients[i] > maxfd) maxfd = s_clients[i];
        }
    }

    struct timeval tv = {0, 10000}; // 10ms non-blocking poll
    int rc = select(maxfd + 1, &rfds, nullptr, nullptr, &tv);
    if (rc <= 0) return;

    if (FD_ISSET(s_listen_fd, &rfds)) {
        struct sockaddr_in cli = {};
        socklen_t clen = sizeof(cli);
        int cfd = accept(s_listen_fd, reinterpret_cast<struct sockaddr *>(&cli), &clen);
        if (cfd >= 0) {
            setNonBlocking(cfd);
            int slot = -1;
            for (int i = 0; i < MAX_TCP_CLIENTS; ++i) {
                if (s_clients[i] < 0) { slot = i; break; }
            }
            if (slot < 0) {
                closeClient(0);
                slot = 0;
            }
            s_clients[slot] = cfd;
            s_client_rx[slot].clear();
            const char *hello = "HELLO:{\"device\":\"CIPHER-WATCH\",\"schema\":\"recon-v1\",\"port\":8787}\n";
            send(cfd, hello, std::strlen(hello), MSG_DONTWAIT);
            ESP_LOGI(TAG, "TCP client connected on slot %d", slot);
        }
    }

    char buf[256];
    for (int i = 0; i < MAX_TCP_CLIENTS; ++i) {
        if (s_clients[i] < 0 || !FD_ISSET(s_clients[i], &rfds)) continue;
        ssize_t n = recv(s_clients[i], buf, sizeof(buf), 0);
        if (n <= 0) {
            if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                closeClient(i);
            }
            continue;
        }
        s_client_rx[i].append(buf, static_cast<size_t>(n));
        if (s_client_rx[i].size() > 2048) s_client_rx[i].clear();
        size_t pos;
        while ((pos = s_client_rx[i].find('\n')) != std::string::npos) {
            std::string line = s_client_rx[i].substr(0, pos);
            s_client_rx[i].erase(0, pos + 1);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) handleInboundLine(line);
        }
    }
}

std::string formatEventJson(const ReconEvent &ev)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "timestamp", static_cast<double>(ev.timestamp_ms));
    cJSON_AddStringToObject(root, "type", ReconPipe::typeStr(ev.type));
    cJSON *pay = cJSON_Parse(ev.payload_json.c_str());
    if (pay) {
        cJSON_AddItemToObject(root, "payload", pay);
    } else {
        cJSON_AddItemToObject(root, "payload", cJSON_CreateObject());
    }
    cJSON_AddStringToObject(root, "hash", ev.hash.c_str());
    cJSON_AddNumberToObject(root, "rssi", ev.rssi);
    cJSON_AddNumberToObject(root, "confidence", static_cast<int>(ev.confidence * 100.0f + 0.5f) / 100.0);
    cJSON_AddStringToObject(root, "mode", ReconPipe::modeStr(ev.mode));

    char *raw = cJSON_PrintUnformatted(root);
    std::string out = raw ? raw : "{}";
    if (raw) cJSON_free(raw);
    cJSON_Delete(root);
    return out;
}

void reconPipeWorkerLoop(void *)
{
    RawEventMsg msg = {};
    char *tx_line = nullptr;

    while (true) {
        pollTcpClients();

        // Drain any out-of-band EXEC lines first
        while (s_tx_q && xQueueReceive(s_tx_q, &tx_line, 0) == pdTRUE) {
            if (tx_line) {
                std::string line(tx_line);
                free(tx_line);
                tx_line = nullptr;
                uint32_t dummy = 0;
                if (BleRadar::instance().isConfigSubscribed()) {
                    BleRadar::instance().sendConfigLine(line);
                }
                broadcastTcpLine(line, dummy);
            }
        }

        // Drain queued Recon events
        bool processed = false;
        while (s_evt_q && xQueueReceive(s_evt_q, &msg, 0) == pdTRUE) {
            processed = true;
            ReconMode cur_mode = ReconPipe::instance().getMode();

            ReconEvent ev;
            ev.timestamp_ms = msg.timestamp_ms;
            ev.type = msg.type;
            ev.payload_json = msg.payload;
            ev.summary = msg.summary;
            ev.hash = msg.hash;
            ev.rssi = msg.rssi;
            ev.confidence = msg.confidence;
            ev.mode = cur_mode;

            std::string wire = "EVT:" + formatEventJson(ev);

            bool ble_ok = false;
            if (BleRadar::instance().isConfigSubscribed()) {
                BleRadar::instance().sendConfigLine(wire);
                ble_ok = true;
            }
            uint32_t tcp_sent = 0;
            broadcastTcpLine(wire, tcp_sent);

            if (cur_mode == ReconMode::Alert && ev.confidence >= 0.85f) {
                BoardHal::instance().haptic(HapticPattern::DoubleClick);
            }

            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_ring.push_front(std::move(ev));
            while (s_ring.size() > MAX_RING_EVENTS) s_ring.pop_back();
            s_stats.total_events++;
            if (ble_ok) s_stats.sent_ble++;
            if (tcp_sent > 0) s_stats.sent_tcp++;
            xSemaphoreGive(s_mux);
        }

        int ncli = 0;
        for (int i = 0; i < MAX_TCP_CLIENTS; ++i) {
            if (s_clients[i] >= 0) ++ncli;
        }
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_stats.mode = ReconPipe::instance().getMode();
        s_stats.tcp_clients = ncli;
        s_stats.tcp_listening = (s_listen_fd >= 0);
        s_stats.ble_subscribed = BleRadar::instance().isConfigSubscribed();
        xSemaphoreGive(s_mux);

        if (!processed) {
            // Low-power duty-cycle scan scheduler when screen is asleep in Observe/Active mode
            static int64_t s_last_duty_scan_us = 0;
            if (BoardHal::instance().isLowPowerRecon() && BoardHal::instance().isScreenAsleep()) {
                int64_t now_us = esp_timer_get_time();
                if ((now_us - s_last_duty_scan_us) >= 30000000LL) {
                    s_last_duty_scan_us = now_us;
                    if (!BleRadar::instance().isScanning()) {
                        BleRadar::instance().startScan();
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(120));
            } else {
                vTaskDelay(pdMS_TO_TICKS(35));
            }
        }
    }
}

} // namespace

ReconPipe &ReconPipe::instance()
{
    static ReconPipe inst;
    return inst;
}

esp_err_t ReconPipe::init()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_evt_q) s_evt_q = xQueueCreate(20, sizeof(RawEventMsg));
    if (!s_tx_q) s_tx_q = xQueueCreate(8, sizeof(char *));
    if (!s_task) {
        // Core 1 Application Core, PSRAM stack (6 KB) -> zero internal DRAM stack cost!
        xTaskCreatePinnedToCoreWithCaps(
            reconPipeWorkerLoop, "recon_pipe", 6144, nullptr, 3, &s_task, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    ESP_LOGI(TAG, "ReconPipe initialized (Core 1, BLE + TCP :%d)", TCP_PORT);
    return ESP_OK;
}

void ReconPipe::setMode(ReconMode m)
{
    s_mode.store(static_cast<uint8_t>(m));
    ESP_LOGI(TAG, "Recon mode -> %s", modeStr(m));
}

ReconMode ReconPipe::getMode() const
{
    return static_cast<ReconMode>(s_mode.load());
}

const char *ReconPipe::modeStr(ReconMode m)
{
    switch (m) {
        case ReconMode::Observe: return "observe";
        case ReconMode::Active:  return "active";
        case ReconMode::Alert:   return "alert";
        default:                 return "observe";
    }
}

const char *ReconPipe::typeStr(ReconEventType t)
{
    switch (t) {
        case ReconEventType::WifiBeacon: return "wifi-beacon";
        case ReconEventType::WifiProbe:  return "wifi-probe";
        case ReconEventType::BleApple:   return "ble-apple";
        case ReconEventType::BleFindMy:  return "ble-findmy";
        case ReconEventType::CellLte:    return "cell-lte";
        case ReconEventType::Cell5g:     return "cell-5g";
        case ReconEventType::Gesture:    return "gesture";
        case ReconEventType::Keyword:    return "keyword";
        default:                         return "wifi-beacon";
    }
}

std::string ReconPipe::hashId(const std::string &raw)
{
    uint8_t digest[32] = {};
    mbedtls_sha256(reinterpret_cast<const unsigned char *>(raw.data()), raw.size(), digest, 0);
    char hex[13];
    for (int i = 0; i < 6; ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    hex[12] = '\0';
    return std::string(hex);
}

bool ReconPipe::pushEvent(ReconEventType type,
                          const std::string &raw_id,
                          const std::string &payload_json,
                          const std::string &summary,
                          int rssi,
                          float confidence)
{
    if (!s_evt_q || !s_mux) return false;
    std::string h = hashId(raw_id);
    int64_t now_us = esp_timer_get_time();

    // Rate-limit identical (type, hash) to once per 4s (except gestures/keywords)
    if (type != ReconEventType::Gesture && type != ReconEventType::Keyword) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        for (size_t i = 0; i < DEDUPE_SLOTS; ++i) {
            if (s_dedupe[i].type == type && std::strcmp(s_dedupe[i].hash, h.c_str()) == 0) {
                if ((now_us - s_dedupe[i].last_us) < 4000000LL) {
                    xSemaphoreGive(s_mux);
                    return false;
                }
                s_dedupe[i].last_us = now_us;
                xSemaphoreGive(s_mux);
                goto enqueue_now;
            }
        }
        s_dedupe[s_dedupe_cursor].type = type;
        strlcpy(s_dedupe[s_dedupe_cursor].hash, h.c_str(), sizeof(s_dedupe[0].hash));
        s_dedupe[s_dedupe_cursor].last_us = now_us;
        s_dedupe_cursor = (s_dedupe_cursor + 1) % DEDUPE_SLOTS;
        xSemaphoreGive(s_mux);
    }

enqueue_now:
    RawEventMsg msg = {};
    msg.timestamp_ms = currentEpochMs();
    msg.type = type;
    strlcpy(msg.hash, h.c_str(), sizeof(msg.hash));
    msg.rssi = rssi;
    msg.confidence = confidence;
    strlcpy(msg.payload, payload_json.c_str(), sizeof(msg.payload));
    strlcpy(msg.summary, summary.c_str(), sizeof(msg.summary));

    if (xQueueSend(s_evt_q, &msg, 0) != pdTRUE) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_stats.dropped++;
        xSemaphoreGive(s_mux);
        return false;
    }
    return true;
}

void ReconPipe::emitDemoBurst()
{
    // Clear dedupe cache so repeated test presses always push all 5 events
    if (s_mux) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        std::memset(s_dedupe, 0, sizeof(s_dedupe));
        xSemaphoreGive(s_mux);
    }

    pushEvent(ReconEventType::WifiBeacon, "DEMO:AA:BB:CC:11:22:01",
              "{\"ssid\":\"LabNet_5G\",\"ch\":6,\"vendor\":\"Ubiquiti\",\"enc\":\"WPA3\"}",
              "LabNet_5G  CH6  Ubiquiti", -54, 0.95f);

    pushEvent(ReconEventType::WifiProbe, "DEMO:12:34:56:78:9A:02",
              "{\"ssid\":\"Airport_Free_WiFi\",\"vendor\":\"Apple\"}",
              "Probe: Airport_Free_WiFi", -67, 0.88f);

    pushEvent(ReconEventType::BleApple, "DEMO:AP:PL:E0:00:00:03",
              "{\"model\":\"AirPods Pro 2\",\"call_state\":\"idle\",\"airdrop\":true}",
              "AirPods Pro 2 · AirDrop", -49, 0.94f);

    pushEvent(ReconEventType::BleFindMy, "DEMO:FM:00:11:22:33:04",
              "{\"tag\":\"AirTag/FindMy\",\"state\":\"separated\"}",
              "Find My Beacon (AirTag)", -61, 0.91f);

    pushEvent(ReconEventType::CellLte, "DEMO:CELL:B66:PCI37",
              "{\"band\":66,\"freq_mhz\":2140.0,\"pci\":37,\"snr_db\":9.6,\"rx_only\":true}",
              "LTE B66 2140MHz PCI37 9.6dB", -52, 0.90f);
}

bool ReconPipe::handlePhoneIntelJson(const std::string &json_str)
{
    cJSON *root = cJSON_Parse(json_str.c_str());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return false;
    }

    std::string line, btn = "EXECUTE", cmd = "ack";
    bool alert = false;

    cJSON *jl = cJSON_GetObjectItemCaseSensitive(root, "line");
    if (cJSON_IsString(jl) && jl->valuestring) line = jl->valuestring;
    cJSON *jb = cJSON_GetObjectItemCaseSensitive(root, "btn");
    if (cJSON_IsString(jb) && jb->valuestring && jb->valuestring[0]) btn = jb->valuestring;
    cJSON *jc = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (cJSON_IsString(jc) && jc->valuestring && jc->valuestring[0]) cmd = jc->valuestring;
    cJSON *ja = cJSON_GetObjectItemCaseSensitive(root, "alert");
    if (cJSON_IsBool(ja)) alert = cJSON_IsTrue(ja);
    cJSON_Delete(root);

    if (line.empty()) return false;

    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_intel.active = true;
    s_intel.line = line;
    s_intel.btn_label = btn;
    s_intel.cmd = cmd;
    s_intel.received_ms = currentEpochMs();
    s_intel.executed = false;
    xSemaphoreGive(s_mux);

    if (alert || getMode() == ReconMode::Alert) {
        if (BoardHal::instance().isScreenAsleep()) {
            BoardHal::instance().setScreenSleep(false);
        }
        BoardHal::instance().haptic(HapticPattern::Alert);
    } else {
        BoardHal::instance().haptic(HapticPattern::DoubleClick);
    }
    ESP_LOGI(TAG, "Phone Intel received: '%s' [cmd=%s]", line.c_str(), cmd.c_str());
    return true;
}

PhoneIntel ReconPipe::getPhoneIntel() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    PhoneIntel copy = s_intel;
    xSemaphoreGive(s_mux);
    return copy;
}

void ReconPipe::dismissPhoneIntel()
{
    if (!s_mux) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_intel.active = false;
    xSemaphoreGive(s_mux);
}

bool ReconPipe::triggerPhoneExecute()
{
    if (!s_mux || !s_tx_q) return false;
    std::string cmd;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (!s_intel.active) {
        xSemaphoreGive(s_mux);
        return false;
    }
    cmd = s_intel.cmd;
    s_intel.executed = true;
    xSemaphoreGive(s_mux);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "cmd", cmd.c_str());
    cJSON_AddNumberToObject(o, "timestamp", static_cast<double>(currentEpochMs()));
    char *raw = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!raw) return false;

    std::string wire = std::string("EXEC:") + raw;
    cJSON_free(raw);

    char *copy = strdup(wire.c_str());
    if (!copy) return false;
    if (xQueueSend(s_tx_q, &copy, 0) != pdTRUE) {
        free(copy);
        return false;
    }
    BoardHal::instance().haptic(HapticPattern::Success);
    ESP_LOGI(TAG, "Forwarded EXEC command to phone: %s", cmd.c_str());
    return true;
}

std::vector<ReconEvent> ReconPipe::getRecentEvents() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    std::vector<ReconEvent> out(s_ring.begin(), s_ring.end());
    xSemaphoreGive(s_mux);
    return out;
}

void ReconPipe::clearRecentEvents()
{
    if (!s_mux) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_ring.clear();
    std::memset(s_dedupe, 0, sizeof(s_dedupe));
    xSemaphoreGive(s_mux);
}

ReconStats ReconPipe::getStats() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    ReconStats copy = s_stats;
    xSemaphoreGive(s_mux);
    return copy;
}

std::string ReconPipe::lookupOuiVendor(const uint8_t mac[6], bool allow_sd)
{
    // Locally administered (randomized) MAC check (bit 1 of first octet)
    if (mac[0] & 0x02) return "RandomMAC";

    char prefix[7];
    std::snprintf(prefix, sizeof(prefix), "%02X%02X%02X", mac[0], mac[1], mac[2]);

    // Check optional /sdcard/oui.csv ("AABBCC,VendorName") only when SD I/O is safe
    if (allow_sd && BoardHal::instance().getStorage().sd_mounted) {
        FILE *f = std::fopen("/sdcard/oui.csv", "r");
        if (f) {
            char line[96];
            while (std::fgets(line, sizeof(line), f)) {
                if (std::strncmp(line, prefix, 6) == 0 && (line[6] == ',' || line[6] == '\t')) {
                    std::string v(line + 7);
                    while (!v.empty() && (v.back() == '\n' || v.back() == '\r')) v.pop_back();
                    std::fclose(f);
                    return v.empty() ? "Unknown" : v;
                }
            }
            std::fclose(f);
        }
    }

    // Compact built-in OUI table for instant offline classification
    struct OuiEntry { const char *p; const char *v; };
    static constexpr OuiEntry TABLE[] = {
        {"001A11", "Google"},    {"F4F5D8", "Google"},    {"3C5AB4", "Google"},
        {"A483E7", "Apple"},     {"F01898", "Apple"},     {"DC2B2A", "Apple"},
        {"ACBC32", "Apple"},     {"28CFE9", "Apple"},     {"7831C1", "Apple"},
        {"7483C2", "Ubiquiti"},  {"F09FC2", "Ubiquiti"},  {"802AA8", "Ubiquiti"},
        {"DC9FDB", "Ubiquiti"},  {"245A4C", "Ubiquiti"},
        {"B0BE76", "TP-Link"},   {"50C7BF", "TP-Link"},   {"C006C3", "TP-Link"},
        {"C40415", "Netgear"},   {"20E52A", "Netgear"},   {"A040A0", "Netgear"},
        {"E89F80", "Espressif"}, {"240AC4", "Espressif"}, {"30AEA4", "Espressif"},
        {"B827EB", "Raspberry"}, {"DC4427", "Samsung"},   {"88329B", "Samsung"},
        {"001788", "Philips"},   {"44650D", "Amazon"},    {"74C246", "Amazon"},
        {"34D270", "Amazon"},    {"000C29", "VMware"},    {"00155D", "Microsoft"},
    };
    for (const auto &e : TABLE) {
        if (std::strcmp(e.p, prefix) == 0) return e.v;
    }
    return "Unknown";
}

} // namespace cipher
