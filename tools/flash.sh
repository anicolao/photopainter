#!/usr/bin/env bash
# Build and flash the firmware, then show the console.  Run inside `nix develop`.
#   tools/flash.sh            build + flash app only (keeps NVS / saved Wi-Fi), into ota_0,
#                             clearing otadata so ota_0 boots even after an OTA update
#   tools/flash.sh --full     bootloader + partition table + otadata + app, and erase NVS
#                             (needed the first time after the stock firmware)
#   tools/flash.sh --restore  write the stock firmware backup back to the device
# PORT defaults to the first /dev/cu.usbmodem*.
# BOARD selects the board (default: the PhotoPainter):
#   BOARD=xiao13in3e tools/flash.sh --full   Seeed XIAO ESP32S3 + 13.3" e-Paper HAT+ (E)
#   BOARD=xiao5in65f tools/flash.sh --full   Seeed XIAO ESP32S3 + 5.65" e-Paper HAT (F)
#     (8 MB flash; builds in firmware/build-$BOARD; --restore writes $RESTORE)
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
  xiao13in3e|xiao5in65f)
    BUILD=build-$BOARD
    IDF=(idf.py -B "$BUILD" -D "SDKCONFIG=$BUILD/sdkconfig"
         -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.$BOARD")
    RESTORE="${RESTORE:-}" ;;
  *) echo "unknown BOARD $BOARD" >&2; exit 1 ;;
esac

# Apps are signed (docs/OTA_DESIGN.md): an OTA update is accepted only if it is
# signed with the same key as the running app, so USB-flashed apps are signed too.
build_signed() {
  (cd firmware && "${IDF[@]}" build)
  tools/sign-fw.sh esp32 "firmware/$BUILD/photopainter.bin" "firmware/$BUILD/photopainter-signed.bin"
}

case "${1:-}" in
  --restore)
    [ -n "$RESTORE" ] || { echo "set RESTORE=<backup .bin>" >&2; exit 1; }
    "${ESPTOOL[@]}" write_flash 0 "$RESTORE"
    exit 0 ;;
  --full)
    build_signed
    "${ESPTOOL[@]}" --after no_reset erase_region 0x9000 0x6000
    (cd "firmware/$BUILD" && sed 's/photopainter\.bin$/photopainter-signed.bin/' flash_args > flash_args.signed &&
      "${ESPTOOL[@]}" write_flash @flash_args.signed) ;;
  *)
    build_signed
    "${ESPTOOL[@]}" --after no_reset erase_region 0xf000 0x2000
    "${ESPTOOL[@]}" write_flash 0x20000 "firmware/$BUILD/photopainter-signed.bin" ;;
esac
sleep 2
exec python3 tools/serial_log.py "$PORT" "${MONITOR_SECONDS:-60}"
