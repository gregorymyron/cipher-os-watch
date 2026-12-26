# CIPHER//OS — Custom Cyberdeck OS for Waveshare ESP32-S3-Touch-AMOLED-2.06

A complete custom ESP-IDF v5.5 + LVGL 9.5 hacker smartwatch OS engineered specifically for the **Waveshare ESP32-S3-Touch-AMOLED-2.06**, utilizing every onboard peripheral and replacing the stock cloud-locked AI assistant with **GHOST//AI** — a 100% user-owned voice & text AI copilot with zero hardcoded guardrails.

---

## Hardware Coverage (100% Onboard Peripherals)

| Peripheral | Chip / Interface | CIPHER//OS Usage |
|---|---|---|
| **MCU** | ESP32-S3R8 (240 MHz dual-core, 8 MB Octal PSRAM, 32 MB Flash) | Dual-core RTOS, PSRAM audio/TLS buffers, dual-OTA partitions |
| **AMOLED** | 2.06" 410×502 QSPI CO5300/SH8601 | True-black `#000000` cyberdeck UI, brightness control, auto-sleep, White/Red flashlight |
| **Touch** | FT3168 / CST816S (I2C GPIO14/15) | Auto-detected capacitive touch + screen wake |
| **PMIC** | AXP2101 (I2C `0x34`) | Live battery %, mV, VBUS/SYS voltage, charge stage, die temp, safe 400 mA charge, software shutdown |
| **RTC** | PCF85063A (I2C `0x51`) | Battery-backed real-time clock, SNTP auto-sync write-back, offline TOTP 2FA |
| **6-Axis IMU** | QMI8658C (I2C `0x6B`) | Artificial horizon / spirit level, accel/gyro telemetry, pedometer, peak-G shock tracker, wrist-raise wake, double-shake AI launch |
| **Audio Out** | ES8311 DAC + NS4150B Amp (I2S + GPIO46) | AI TTS voice replies, WAV playback, 440Hz–4kHz tone generator, cyber chimes |
| **Audio In** | ES7210 Dual-Mic TDM ADC (slots 0 & 2) | 32-band real-time 256-pt FFT spectrum analyzer, WAV field recorder, Push-to-Talk Whisper STT |
| **Haptics** | Vibration Motor (GPIO18) | Tactile clicks, Deauth IDS alerts, BLE tracker alerts, Morse code pulser (`SOS` / custom) |
| **Storage** | TF microSD (SDMMC 1-bit GPIO1/2/3) + SPIFFS | Wireshark `.pcap` captures, `.wav` recordings, `ai_history.jsonl`, offline `config.json` |
| **Wi-Fi** | 2.4 GHz 802.11 b/g/n (STA + SoftAP + Promiscuous) | AP scanner, 13-ch congestion graph, promiscuous sniffer, Deauth Flood IDS, PCAP logger, TCP port probe, Web Command Deck |
| **Bluetooth** | NimBLE Bluetooth 5.0 LE | BLE radar, AirTag/FindMy/Tile/SmartTag/Flipper Zero fingerprinting, Tracker Watchdog, BLE HID wireless keyboard & media macro deck |
| **Buttons** | BOOT (GPIO0) & PWR (GPIO10) | BOOT short = Home/Apps, BOOT hold = GHOST AI; PWR short = Sleep/Wake, PWR double = Flashlight |
| **USB-C** | Native USB-Serial/JTAG (GPIO19/20) | Flashing + interactive `cipher>` hacker REPL console |

---

## Flashing Instructions

### Option 1: From Your Phone (Android USB-C OTG)
1. Download `release/cipher-os-merged.bin` to your phone.
2. Put the watch into **Download Mode** (optional if auto-reset works): hold the **BOOT** side button while plugging USB-C into your phone.
3. Open **ESP32 Flasher** / **ESPConnect** / **Serial USB Terminal** (or Chrome desktop Web Serial at [espressif.github.io/esptool-js](https://espressif.github.io/esptool-js/)).
4. Select chip `ESP32-S3`, baud `460800`, offset **`0x0`**, pick `release/cipher-os-merged.bin`, and flash.

### Option 2: Linux / macOS / Windows
```bash
# Linux / macOS
pip install esptool
./flash.sh /dev/ttyACM0

# Windows
pip install esptool
flash.bat COM3
```

### Option 3: Wireless OTA Updates (After Initial Flash)
1. Connect your phone to the watch Wi-Fi AP **`CIPHER-WATCH`** (password: `cipher1337`), or open the watch's LAN IP shown on the watchface.
2. Browse to **`http://192.168.4.1`** → **OTA FLASH** tab → select `release/cipher-os-ota.bin` → flash wirelessly.

---

## First-Boot Setup (Configuring GHOST//AI & Wi-Fi)

1. On boot, CIPHER//OS starts its own Wi-Fi AP **`CIPHER-WATCH`** (`cipher1337`) and Web Command Deck at **`http://192.168.4.1`**.
2. Open **`http://192.168.4.1`** from your phone browser:
   - **WI-FI & OS tab**: Enter your Wi-Fi SSID/password, timezone, brightness, wrist-wake, and Deauth IDS alert preferences.
   - **GHOST AI tab**: Click a 1-click preset (**Ollama (LAN)**, **OpenRouter**, **Groq**, **OpenAI**) or enter any OpenAI-compatible URL, model name, API key, and your own **custom unfiltered System Prompt**. Optionally configure Whisper STT (voice input) and TTS (speaker voice replies).
   - **TOTP & MACROS tab**: Add your Base32 2FA secrets and customize BLE HID keyboard/media macros.
   - **SD FILES tab**: Download captured Wireshark `.pcap` files and `.wav` voice memos directly to your phone.

*(You can also drop a `config.json` directly into `/sdcard/cipher_os/config.json` on a microSD card or configure everything over USB-C via `cipher> config set {...}`!)*

---

## Hardware Controls

- **BOOT (short press)**: Toggle between Watchface and App Matrix
- **BOOT (long press ~0.9s)**: Jump straight to **GHOST//AI** from any app
- **Double-shake wrist**: Quick-launch **GHOST//AI**
- **PWR (short press)**: Screen sleep / wake
- **PWR (double press)**: Cycle Tactical AMOLED Flashlight (White → Night-Vision Red → Off)
- **PWR (hold 6s)**: Hardware PMIC power off

---

## USB-C Serial Hacker Console (`cipher>`)

Connect over USB-C at `115200` baud (USB-Serial/JTAG):
- `status` — full system, PMU, IMU, Wi-Fi, BLE, and heap telemetry
- `i2cscan` — live-probe all devices on shared I2C bus (GPIO14/15)
- `wifi connect <ssid> [pass]` | `wifi scan` | `wifi sniffer <on|off> [pcap]`
- `ble scan` | `ble hid <on|off|type <str>|combo <GUI+L>>`
- `ai <prompt>` — query GHOST AI directly from terminal
- `totp` — print live RTC-backed 2FA codes
- `haptic [ms]` | `haptic morse <text>`
- `tone [hz] [ms]`
- `ls [path]` | `config [set <json>]` | `reboot`
