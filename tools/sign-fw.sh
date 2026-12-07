#!/usr/bin/env bash
# Sign a firmware image for OTA (docs/OTA_DESIGN.md).  Run inside `nix develop`
# (ESP32) or with openssl on the PATH (ESP8266); in CI: nix shell nixpkgs#esptool nixpkgs#openssl.
#   tools/sign-fw.sh esp32   in.bin out.bin   RSA-3072 secure-boot-v2 signature block
#   tools/sign-fw.sh esp8266 in.bin out.bin   PKCS#1 v1.5 SHA-256 signature + length
#   tools/sign-fw.sh pubkey                   print the public key (for the ESP8266 source)
# The private key lives outside the repository; keep a backup of it.
set -euo pipefail
KEY="${OTA_SIGNING_KEY:-$HOME/.config/photopainter/ota-signing-key.pem}"
[ -f "$KEY" ] || { echo "no signing key at $KEY (generate: espsecure.py generate_signing_key --version 2 --scheme rsa3072 \"$KEY\")" >&2; exit 1; }
case "${1:-}" in
  esp32)
    if command -v espsecure >/dev/null; then   # esptool 5 (nixpkgs#esptool)
      espsecure sign-data --version 2 --keyfile "$KEY" --output "$3" "$2"
    else                                         # esptool 4 (ESP-IDF dev shell)
      espsecure.py sign_data --version 2 --keyfile "$KEY" --output "$3" "$2"
    fi ;;
  esp8266)
    tmp=$(mktemp); trap 'rm -f "$tmp"' EXIT
    openssl dgst -sha256 -sign "$KEY" -out "$tmp" "$2"
    len=$(wc -c < "$tmp" | tr -d ' ')
    { cat "$2" "$tmp"; python3 -c "import struct,sys; sys.stdout.buffer.write(struct.pack('<I', $len))"; } > "$3"
    echo "signed $3 ($len-byte signature)" ;;
  pubkey)
    openssl rsa -in "$KEY" -pubout 2>/dev/null ;;
  *) sed -n 2,7p "$0"; exit 1 ;;
esac
