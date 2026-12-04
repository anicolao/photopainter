#!/usr/bin/env bash
# Build and flash the firmware, then show the console.  Run inside `nix develop`.
#   tools/flash.sh            build + flash app only (keeps NVS / saved Wi-Fi)
#   tools/flash.sh --full     bootloader + partition table + otadata + app, and erase NVS
#                             (needed the first time after the stock firmware)
#   tools/flash.sh --restore  write the stock firmware backup back to the device
# PORT defaults to the first /dev/cu.usbmodem*.
# Note: on this board the USB-Serial/JTAG RTS reset does not always leave the ROM
# bootloader; a watchdog reset does, so we use --after watchdog_reset.
set -euo pipefail
cd "$(dirname "$0")/.."
PORT="${PORT:-$(ls /dev/cu.usbmodem* | head -1)}"
ESPTOOL=(esptool.py --chip esp32s3 --port "$PORT" --after watchdog_reset)

case "${1:-}" in
  --restore)
    "${ESPTOOL[@]}" write_flash 0 backup/photopainter_stock_16MB.bin
    exit 0 ;;
  --full)
    (cd firmware && idf.py build)
    "${ESPTOOL[@]}" --after no_reset erase_region 0x9000 0x6000
    (cd firmware/build && "${ESPTOOL[@]}" write_flash @flash_args) ;;
  *)
    (cd firmware && idf.py build)
    "${ESPTOOL[@]}" write_flash 0x20000 firmware/build/photopainter.bin ;;
esac
sleep 2
exec python3 tools/serial_log.py "$PORT" "${MONITOR_SECONDS:-60}"
