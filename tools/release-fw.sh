#!/usr/bin/env bash
# Build, sign and publish a firmware release for over-the-air updates
# (docs/OTA_DESIGN.md): uploads firmware/<board>/<version>.bin to the admin
# site's gh-pages branch and makes it the board's version in manifest.json.
#   tools/release-fw.sh photopainter | xiao13in3e | xiao5in65f   (inside `nix develop`)
#   tools/release-fw.sh esp8266-bwr42                 (inside `nix develop .#esp8266`)
#   tools/release-fw.sh <board> --select <version>    point the board at an already published version
#   tools/release-fw.sh <board> --image <unsigned.bin> [--if-new]
#       sign and publish an image built elsewhere (the Firmware workflow);
#       --if-new: succeed quietly when this FW_VERSION is already published
# Signing key: OTA_SIGNING_KEY or ~/.config/photopainter/ota-signing-key.pem.
# Frames pick the change up at their next check (cold boot, or about hourly).
set -euo pipefail
cd "$(dirname "$0")/.."
BOARD="${1:?board}"
version_of() { sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' "$1"; }
case "$BOARD" in
  photopainter|xiao13in3e|xiao5in65f) VERSION=$(version_of firmware/main/app.h) ;;
  esp8266-bwr42)           VERSION=$(version_of firmware8266/src/app.h) ;;
  *) echo "unknown board $BOARD" >&2; exit 1 ;;
esac
SELECT="" PREBUILT="" IF_NEW=""
shift
while [ $# -gt 0 ]; do
  case "$1" in
    --select) SELECT="${2:?version}"; VERSION="$SELECT"; shift 2 ;;
    --image)  PREBUILT="${2:?file}"; shift 2 ;;
    --if-new) IF_NEW=1; shift ;;
    *) echo "unknown option $1" >&2; exit 1 ;;
  esac
done

remote=$(git remote get-url origin)
site=$(mktemp -d); trap 'rm -rf "$site"' EXIT
git -C "$site" init -q -b gh-pages
git -C "$site" remote add origin "$remote"
git -C "$site" fetch -q --depth=1 origin gh-pages
git -C "$site" reset -q --hard FETCH_HEAD
mkdir -p "$site/firmware/$BOARD"
image="$site/firmware/$BOARD/$VERSION.bin"

if [ -z "$SELECT" ]; then
  if [ -e "$image" ]; then
    [ -n "$IF_NEW" ] && { echo "$BOARD $VERSION is already published; nothing to do"; exit 0; }
    echo "$BOARD $VERSION is already published; bump FW_VERSION" >&2; exit 1
  fi
  if [ -n "$PREBUILT" ]; then
    case "$BOARD" in esp8266-bwr42) kind=esp8266 ;; *) kind=esp32 ;; esac
    tools/sign-fw.sh "$kind" "$PREBUILT" "$image"
  else
  case "$BOARD" in
    photopainter)
      (cd firmware && idf.py build)
      tools/sign-fw.sh esp32 firmware/build/photopainter.bin "$image" ;;
    xiao13in3e|xiao5in65f)
      (cd firmware && idf.py -B "build-$BOARD" -D "SDKCONFIG=build-$BOARD/sdkconfig" \
        -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.$BOARD" build)
      tools/sign-fw.sh esp32 "firmware/build-$BOARD/photopainter.bin" "$image" ;;
    esp8266-bwr42)
      tools/build8266.sh
      tools/sign-fw.sh esp8266 firmware8266/build/firmware8266.ino.bin "$image" ;;
  esac
  fi
  if [ "$BOARD" != esp8266-bwr42 ]; then
    # the image's own version (esp_app_desc_t at 0x20, version at +16) is what a
    # frame compares after a rollback: it must be FW_VERSION
    embedded=$(python3 -c "import sys; print(open(sys.argv[1],'rb').read()[0x30:0x50].split(b'\\0')[0].decode())" "$image")
    [ "$embedded" = "$VERSION" ] || { echo "image says version '$embedded', expected $VERSION; reconfigure the build" >&2; exit 1; }
  fi
else
  [ -e "$image" ] || { echo "$BOARD $VERSION is not published" >&2; exit 1; }
fi

commit=$(git rev-parse HEAD)
dirty=$( [ -z "$(git status --porcelain -- firmware firmware8266)" ] && echo false || echo true )
python3 - "$site/firmware/manifest.json" "$BOARD" "$VERSION" "$image" "$commit" "$dirty" <<'PY'
import hashlib, json, os, sys, datetime
path, board, version, image, commit, dirty = sys.argv[1:]
m = json.load(open(path)) if os.path.exists(path) else {"v": 1, "boards": {}}
data = open(image, "rb").read()
m["boards"][board] = {
    "version": version, "path": f"{board}/{version}.bin", "size": len(data),
    "sha256": hashlib.sha256(data).hexdigest(), "commit": commit, "dirty": dirty == "true",
    "publishedAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
}
json.dump(m, open(path, "w"), indent=2, sort_keys=True)
open(path, "a").write("\n")
PY
git -C "$site" add firmware
git -C "$site" commit -q -m "Firmware: $BOARD $VERSION (${commit:0:7})"
# the site deploy (Pages workflow) may have pushed meanwhile; it never touches
# firmware/, so replaying this commit on top of it is safe
for attempt in 1 2 3 4 5; do
  git -C "$site" push -q origin HEAD:gh-pages && break
  [ "$attempt" = 5 ] && { echo "push to gh-pages failed" >&2; exit 1; }
  sleep $((attempt * 3))
  git -C "$site" fetch -q origin gh-pages
  git -C "$site" rebase -q FETCH_HEAD
done
echo "published $BOARD $VERSION; frames update at their next check"
