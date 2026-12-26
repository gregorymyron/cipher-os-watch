#include "services/usb_shell.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "hal/board_hal.hpp"
#include "services/ai_agent.hpp"
#include "services/audio_engine.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/totp_engine.hpp"
#include "services/wifi_recon.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "USB_SHELL";

int cmdStatus(int, char **)
{
    auto p = BoardHal::instance().getPower();
    auto im = BoardHal::instance().getImu();
    auto st = BoardHal::instance().getStorage();
    auto ws = WifiRecon::instance().getStatus();
    auto sn = WifiRecon::instance().getSnifferStats();
    std::printf("\n=== CIPHER//OS SYSTEM STATUS ===\n");
    std::printf("Uptime   : %lld s\n", static_cast<long long>(esp_timer_get_time() / 1000000LL));
    std::printf("Heap Int : %u KB | PSRAM Free: %u KB\n",
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    std::printf("PMU      : %d%% (%umV) VBUS=%umV SYS=%umV %s %.1fC\n",
                p.battery_percent, p.battery_mv, p.vbus_mv, p.sys_mv, p.charge_state, p.die_temp_c);
    std::printf("IMU      : A=(%.2f,%.2f,%.2f)g Pitch=%.1f Roll=%.1f Steps=%lu Peak=%.2fg\n",
                im.ax, im.ay, im.az, im.pitch, im.roll, static_cast<unsigned long>(im.steps), im.peak_g);
    std::printf("Storage  : SD=%s (%lluMB free) SPIFFS=%s\n",
                st.sd_mounted ? st.card_name : "NO",
                static_cast<unsigned long long>(st.sd_free_bytes / (1024 * 1024)),
                st.spiffs_mounted ? "OK" : "NO");
    std::printf("Wi-Fi    : STA=%s (%s) AP=%s (%s)\n",
                ws.sta_connected ? ws.sta_ssid.c_str() : "OFF", ws.sta_ip.c_str(),
                ws.ap_active ? ws.ap_ssid.c_str() : "OFF", ws.ap_ip.c_str());
    std::printf("Sniffer  : %s CH=%u Pkts=%lu Deauth=%lu\n",
                sn.active ? "RUN" : "IDLE", sn.current_channel,
                static_cast<unsigned long>(sn.total_pkts), static_cast<unsigned long>(sn.deauth_pkts));
    std::printf("BLE      : %s\n", BleRadar::instance().getTelemetrySummary().c_str());
    return 0;
}

int cmdI2cScan(int, char **)
{
    auto devs = BoardHal::instance().scanI2cBus();
    std::printf("I2C bus (GPIO14 SCL / GPIO15 SDA) — %zu devices:\n", devs.size());
    for (const auto &d : devs) {
        std::printf("  0x%02X  %s\n", d.addr, d.name);
    }
    return 0;
}

int cmdWifi(int argc, char **argv)
{
    if (argc >= 3 && std::strcmp(argv[1], "connect") == 0) {
        std::string pass = (argc >= 4) ? argv[3] : "";
        WifiRecon::instance().connectSta(argv[2], pass);
        std::printf("Connecting to '%s'...\n", argv[2]);
        return 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "scan") == 0) {
        WifiRecon::instance().startScan();
        std::printf("Wi-Fi scan started...\n");
        vTaskDelay(pdMS_TO_TICKS(2500));
        auto aps = WifiRecon::instance().getScanResults();
        std::printf("Found %zu APs:\n", aps.size());
        for (const auto &ap : aps) {
            std::printf("  CH%-2u %4ddBm %-6s %s  %s\n",
                        ap.channel, ap.rssi, ap.authStr(), ap.bssidStr().c_str(), ap.ssid.c_str());
        }
        return 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "sniffer") == 0) {
        bool on = (argc >= 3 && std::strcmp(argv[2], "on") == 0);
        bool pcap = (argc >= 4 && std::strcmp(argv[3], "pcap") == 0);
        if (on) {
            WifiRecon::instance().startSniffer(pcap, true, 1);
            std::printf("Sniffer ON (pcap=%d)\n", pcap);
        } else {
            WifiRecon::instance().stopSniffer();
            std::printf("Sniffer OFF\n");
        }
        return 0;
    }
    std::printf("Usage: wifi connect <ssid> [pass] | wifi scan | wifi sniffer <on|off> [pcap]\n");
    return 0;
}

int cmdBle(int argc, char **argv)
{
    if (argc >= 2 && std::strcmp(argv[1], "scan") == 0) {
        BleRadar::instance().startScan();
        std::printf("BLE scanning (5s)...\n");
        vTaskDelay(pdMS_TO_TICKS(5000));
        auto devs = BleRadar::instance().getDevices();
        std::printf("Found %zu BLE devices:\n", devs.size());
        for (const auto &d : devs) {
            std::printf("  %s %4ddBm %-14s %s %s\n",
                        d.addrStr().c_str(), d.rssi, d.fingerprint.c_str(),
                        d.is_tracker ? "[TRACKER]" : "", d.name.c_str());
        }
        return 0;
    }
    if (argc >= 3 && std::strcmp(argv[1], "hid") == 0) {
        if (std::strcmp(argv[2], "on") == 0) {
            BleRadar::instance().setHidAdvertising(true);
            std::printf("BLE HID advertising as CIPHER-WATCH\n");
        } else if (std::strcmp(argv[2], "off") == 0) {
            BleRadar::instance().setHidAdvertising(false);
            std::printf("BLE HID stopped\n");
        } else if (std::strcmp(argv[2], "type") == 0 && argc >= 4) {
            BleRadar::instance().sendText(argv[3]);
            std::printf("Sent text over BLE HID\n");
        } else if (std::strcmp(argv[2], "combo") == 0 && argc >= 4) {
            BleRadar::instance().sendKeyCombo(argv[3]);
            std::printf("Sent combo %s\n", argv[3]);
        }
        return 0;
    }
    std::printf("Usage: ble scan | ble hid <on|off|type <str>|combo <GUI+L>>\n");
    return 0;
}

int cmdAi(int argc, char **argv)
{
    if (argc < 2) {
        std::printf("Usage: ai <your prompt>\n");
        return 0;
    }
    std::string prompt;
    for (int i = 1; i < argc; ++i) {
        if (i > 1) prompt += ' ';
        prompt += argv[i];
    }
    std::printf("[GHOST] Thinking...\n");
    std::string err;
    std::string reply = AiAgent::instance().querySync(prompt, &err);
    if (!reply.empty()) {
        std::printf("\n%s\n\n", reply.c_str());
    } else {
        std::printf("Error: %s\n", err.c_str());
    }
    return 0;
}

int cmdTotp(int, char **)
{
    auto cfg = ConfigStore::instance().get();
    for (const auto &acc : cfg.totp_accounts) {
        auto t = TotpEngine::generate(acc.secret_b32);
        std::printf("  %-14s %-12s -> %s (%ds)\n",
                    acc.issuer.c_str(), acc.label.c_str(), t.code.c_str(), t.seconds_remaining);
    }
    return 0;
}

int cmdHaptic(int argc, char **argv)
{
    if (argc >= 2 && std::strcmp(argv[1], "morse") == 0 && argc >= 3) {
        BoardHal::instance().hapticMorse(argv[2]);
        std::printf("Pulsing Morse: %s\n", argv[2]);
        return 0;
    }
    int ms = (argc >= 2) ? std::atoi(argv[1]) : 80;
    BoardHal::instance().hapticPulseMs(ms);
    return 0;
}

int cmdTone(int argc, char **argv)
{
    float hz = (argc >= 2) ? static_cast<float>(std::atof(argv[1])) : 880.0f;
    int ms = (argc >= 3) ? std::atoi(argv[2]) : 250;
    AudioEngine::instance().playTone(hz, ms);
    return 0;
}

int cmdLs(int argc, char **argv)
{
    const char *path = (argc >= 2) ? argv[1] : "/sdcard";
    DIR *dir = opendir(path);
    if (!dir) {
        std::printf("Cannot open %s\n", path);
        return 1;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != nullptr) {
        std::printf("  %s%s\n", ent->d_name, ent->d_type == DT_DIR ? "/" : "");
    }
    closedir(dir);
    return 0;
}

int cmdConfig(int argc, char **argv)
{
    if (argc >= 3 && std::strcmp(argv[1], "set") == 0) {
        // Apply partial JSON snippet, e.g.: config set {"llm_url":"http://192.168.1.10:11434/v1/chat/completions"}
        if (ConfigStore::instance().applyJson(argv[2])) {
            ConfigStore::instance().save();
            std::printf("Config updated & saved.\n");
            return 0;
        }
        std::printf("Invalid JSON.\n");
        return 1;
    }
    std::printf("%s\n", ConfigStore::instance().toJson(true).c_str());
    return 0;
}

int cmdReboot(int, char **)
{
    std::printf("Rebooting CIPHER//OS...\n");
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return 0;
}

void registerCmd(const char *cmd, const char *help, esp_console_cmd_func_t fn)
{
    esp_console_cmd_t c = {};
    c.command = cmd;
    c.help = help;
    c.func = fn;
    esp_console_cmd_register(&c);
}

} // namespace

UsbShell &UsbShell::instance()
{
    static UsbShell inst;
    return inst;
}

esp_err_t UsbShell::start()
{
    esp_console_repl_t *repl = nullptr;
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt = "cipher> ";
    repl_cfg.max_cmdline_length = 512;
    repl_cfg.task_stack_size = 6144;

    esp_console_dev_usb_serial_jtag_config_t hw_cfg = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_usb_serial_jtag(&hw_cfg, &repl_cfg, &repl);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "USB REPL init failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_console_register_help_command();
    registerCmd("status",  "Show full watch telemetry & status", cmdStatus);
    registerCmd("i2cscan", "Scan shared I2C bus (GPIO14/15)", cmdI2cScan);
    registerCmd("wifi",    "Wi-Fi connect/scan/sniffer", cmdWifi);
    registerCmd("ble",     "BLE radar scan & HID keyboard macros", cmdBle);
    registerCmd("ai",      "Query GHOST AI agent: ai <prompt>", cmdAi);
    registerCmd("totp",    "Print live 2FA TOTP codes", cmdTotp);
    registerCmd("haptic",  "Pulse motor: haptic [ms] | haptic morse <text>", cmdHaptic);
    registerCmd("tone",    "Play speaker tone: tone [hz] [ms]", cmdTone);
    registerCmd("ls",      "List SD/SPIFFS directory: ls [path]", cmdLs);
    registerCmd("config",  "Show or patch JSON config: config [set <json>]", cmdConfig);
    registerCmd("reboot",  "Reboot watch", cmdReboot);

    ESP_LOGI(TAG, "USB Serial Hacker Shell started");
    return esp_console_start_repl(repl);
}

} // namespace cipher
