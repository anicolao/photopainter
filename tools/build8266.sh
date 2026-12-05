#!/usr/bin/env bash
# Build (and optionally flash) the ESP8266 firmware with the core pinned in the
# flake; nothing is downloaded at build time.
#   nix develop .#esp8266 -c tools/build8266.sh            # build
#   nix develop .#esp8266 -c tools/build8266.sh flash PORT # build + flash app
#   nix develop .#esp8266 -c tools/build8266.sh backup PORT FILE # read the whole flash first
set -euo pipefail
: "${ESP8266_ARDUINO:?run inside: nix develop .#esp8266}"
if [ "${1:-}" = backup ]; then
  exec esptool --chip esp8266 --port "${2:?port}" --baud 115200 read-flash 0 ALL "${3:?output file}"
fi
root=$(cd "$(dirname "$0")/.." && pwd)
sketch=$root/firmware8266
work=$sketch/.arduino
mkdir -p "$work/user/hardware" "$work/data" "$work/dl"
ln -sfn "$ESP8266_ARDUINO/hardware/esp8266com" "$work/user/hardware/esp8266com"
export ARDUINO_DIRECTORIES_USER=$work/user ARDUINO_DIRECTORIES_DATA=$work/data ARDUINO_DIRECTORIES_DOWNLOADS=$work/dl
core=$ESP8266_ARDUINO/hardware/esp8266com/esp8266
python3 "$root/tools/gen8266.py"
# 4 MB flash: 1 MB app slot, 2 MB LittleFS (settings, identity, the frame); 160 MHz
fqbn=esp8266com:esp8266:generic:xtal=160,eesz=4M2M,mmu=4816H,ssl=all,FlashMode=dio,ResetMethod=nodemcu,dbg=Disabled,lvl=None____
arduino-cli compile --fqbn "$fqbn" --warnings default \
  --build-property "runtime.tools.xtensa-lx106-elf-gcc.path=$core/tools/xtensa-lx106-elf" \
  --build-property "runtime.tools.python3.path=$(dirname "$(command -v python3)")" \
  --build-path "$sketch/build" "$sketch"
case "${1:-}" in
  flash)
    # the app image only: the filesystem (settings, identity) is kept
    esptool --chip esp8266 --port "${2:?port}" --baud 115200 write-flash 0x0 "$sketch/build/firmware8266.ino.bin" ;;
esac
