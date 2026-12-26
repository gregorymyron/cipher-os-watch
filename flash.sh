#!/usr/bin/env bash
set -euo pipefail
PORT="${1:-/dev/ttyACM0}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

echo "Flashing CIPHER//OS merged image to ${PORT}..."
echo "(Tip: If connection fails, hold BOOT button while tapping reset or plugging in USB-C)"
python3 -m esptool --chip esp32s3 -p "${PORT}" -b 460800 \
  --before default_reset --after hard_reset \
  write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m \
  0x0 "${SCRIPT_DIR}/release/cipher-os-merged.bin"

echo "Done! Unplug or reset if it does not boot automatically."
