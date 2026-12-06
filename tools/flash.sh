#!/usr/bin/env bash
# Build and flash the firmware, then show the console.  Run inside `nix develop`.
#   tools/flash.sh            build + flash app only (keeps NVS / saved Wi-Fi)
#   tools/flash.sh --full     bootloader + partition table + otadata + app, and erase NVS
#                             (needed the first time after the stock firmware)
#   tools/flash.sh --restore  write the stock firmware backup back to the device
# PORT defaults to the first /dev/cu.usbmodem*.
# BOARD selects the board (default: the PhotoPainter):
#   BOARD=xiao13in3e tools/flash.sh --full   Seeed XIAO ESP32S3 + 13.3" e-Paper HAT+ (E)
#     (8 MB flash; builds in firmware/build-xiao13in3e; --restore writes $RESTORE)
# Note: on this board the USB-Serial/JTAG RTS reset does not always leave the ROM
# bootloader; a watchdog reset does, so we use --after watchdog_reset.
set -euo pipefail
cd "$(dirname "$0")/.."
PORT="${PORT:-$(ls /dev/cu.usbmodem* | head -1)}"
ESPTOOL=(esptool.py --chip esp32s3 --port "$PORT" --after watchdog_reset)
BOARD="${BOARD:-photopainter}"
case "$BOARD" in
  photopainter)
    BUILD=build; IDF=(idf.py); RESTORE="${RESTORE:-backup/photopainter_stock_16MB.bin}" ;;
  xiao13in3e)
    BUILD=build-xiao13in3e
    IDF=(idf.py -B "$BUILD" -D "SDKCONFIG=$BUILD/sdkconfig"
         -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.xiao13in3e")
    RESTORE="${RESTORE:-}" ;;
  *) echo "unknown BOARD $BOARD" >&2; exit 1 ;;
esac

case "${1:-}" in
  --restore)
    [ -n "$RESTORE" ] || { echo "set RESTORE=<backup .bin>" >&2; exit 1; }
    "${ESPTOOL[@]}" write_flash 0 "$RESTORE"
    exit 0 ;;
  --full)
    (cd firmware && "${IDF[@]}" build)
    "${ESPTOOL[@]}" --after no_reset erase_region 0x9000 0x6000
    (cd "firmware/$BUILD" && "${ESPTOOL[@]}" write_flash @flash_args) ;;
  *)
    (cd firmware && "${IDF[@]}" build)
    "${ESPTOOL[@]}" write_flash 0x20000 "firmware/$BUILD/photopainter.bin" ;;
esac
sleep 2
exec python3 tools/serial_log.py "$PORT" "${MONITOR_SECONDS:-60}"
