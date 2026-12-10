# Over-the-air firmware updates

Frames update their own firmware from signed builds published with the admin
site, so a fix reaches every frame without a USB cable. Covers the ESP32-S3
boards (PhotoPainter, XIAO + 13.3") and the ESP8266 4.2" frame; the Raspberry
Pi frame is a later addition (it can update its Python files the same way).

## What a release is

A release is one firmware build for one **board**, published under the admin
site's GitHub Pages:

```text
https://anicolao.github.io/photopainter/firmware/
  manifest.json                     which version each board should run
  <board>/<version>.bin             signed image
```

| board | hardware | image |
| --- | --- | --- |
| `photopainter` | Waveshare ESP32-S3 PhotoPainter (7.3") | ESP-IDF app, signature block appended |
| `xiao13in3e` | XIAO ESP32S3 + 13.3" HAT+ | ESP-IDF app, signature block appended |
| `xiao5in65f` | XIAO ESP32S3 + 5.65" HAT (F) | ESP-IDF app, signature block appended |
| `esp8266-bwr42` | Waveshare ESP8266 driver board (4.2") | Arduino sketch, signature + length appended |

`manifest.json`:

```json
{
  "v": 1,
  "boards": {
    "xiao13in3e": { "version": "0.5.0", "path": "xiao13in3e/0.5.0.bin", "size": 1234567, "sha256": "…", "publishedAt": "…" }
  }
}
```

Each board has one current version; publishing a release moves it. Old
images stay published, so going back is publishing the old version again
(the manifest can name any published version, not only the newest).
Version strings are the firmware's `FW_VERSION` and must be unique per
board: the release tool refuses to publish a version that already exists.

`tools/release-fw.sh <board>` builds, signs, uploads the image and updates
the manifest in one commit on `gh-pages` (the Firmware workflow runs it; see
Releasing). The two site deployers (the Pages
workflow and `tools/deploy-pages.mjs`) keep `firmware/` when they replace
the site.

## Who can make a frame update

Only someone who can sign. The images are signed with an RSA-3072 key kept
outside the repository (a GitHub environment secret, and
`~/.config/photopainter/ota-signing-key.pem` on the release machine), and frames verify every image
against the public key before switching to it:

- **ESP32-S3:** ESP-IDF's *signed apps without hardware secure boot*
  (`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT`, RSA-3072 "secure boot v2"
  signature block). `esp_ota_end` refuses an image that isn't signed by a key
  of the running app, so the first signed build must go on by USB
  (`tools/flash.sh` signs before flashing). eFuses and the bootloader are
  untouched; someone with the device in hand can still flash anything.
- **ESP8266:** the Arduino core's signed updates: the image ends with an
  RSA PKCS#1 v1.5 SHA-256 signature and its length, and `Update.end()`
  refuses it unless the compiled-in public key verifies it.

Losing the key means the next update must go on by USB (with a new key);
keep a backup of it. Who can push to `gh-pages` decides *which* signed
version runs, never *what* code runs.

The manifest is not signed: someone who could change it could only move a
board to another signed build (a downgrade). Firestore is not involved, so
nothing a signed-in admin-site user can write affects firmware.

## When a frame checks

First thing once online, before any content work, on a cold boot and every
12th timer wake (about hourly at the usual 5-minute interval): whatever
goes wrong later in a wake (content that hangs, a broken screen), a fixed
release can still arrive. The check is one small HTTPS GET of
`manifest.json`. If the
board's version differs from the running `FW_VERSION`, and that version
hasn't already failed on this frame, the frame downloads the image to its
spare slot, verifies it, and restarts into it. Downloads are streamed; the
ESP8266 needs ~25 KB of heap for TLS, which it has before the content work.

On battery, the ESP8266 only updates when its battery reads ≥ 3.6 V (or
has no battery reading): a flash write on a sagging supply is what broke
the content store.

## Wake deadline

Every wake has a deadline (ESP32: 240 s, ESP8266: 180 s; setup mode and
the ESP32's post-boot web window are exempt). A wake that overruns it is
stuck somewhere that doesn't trip a watchdog (on 2026-12-10 an ESP8266 sat
awake on Wi-Fi for 40 minutes before a power cycle). A timer then records
the wake's current stage (`wifi`, `ota`, `ota-download`, `content-url`,
`fetch`, `download`, `decode`, `refresh`, `report`, `sleep`), its detail
(a host, image ID or version), the time awake and free heap in RTC memory,
and deep-sleeps for 60 s. The next wake sends a `wakeDeadline` event with
them. On the ESP32 that deep sleep also counts against a pending update,
so a new image that hangs is rolled back.

## Reporting

| event | when | data |
| --- | --- | --- |
| `firmwareUpdate` | an update was attempted | `from`, `to`, `ok`, `error`, `bytes`, `ms` |
| `boot` | the new firmware's first boot | as today; `fw` is the new version, `resetReason` software |
| `firmwareRollback` | the ESP32 bootloader went back to the old image | `failed` (version), `running` |

The admin site shows these in the frame's event history like any other
event.

## Safety

- **ESP32-S3: rollback.** The bootloader already has
  `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`. A newly installed image boots as
  *pending verify*; it marks itself valid only after it has been online and
  delivered a status record. If it crashes, hangs (task watchdog) or resets
  before that (deep sleep counts), the bootloader returns to the previous
  image. The old image then sees the failed version as the last invalid
  partition, reports `firmwareRollback` once, and doesn't retry it.
- **ESP8266: no rollback.** The core copies the new image over the old one
  on the next boot, so a broken build needs USB. Mitigations: signature and
  size checks before the copy; a failed download or verification is
  remembered (`/kv/ota_failed`) so the frame doesn't retry the same version
  more than 3 times; and ESP8266 releases should first run on a frame on the
  desk. The new image must keep the `esp8266-bwr42` flash layout (4M2M) so the
  filesystem (Wi-Fi networks, identity, current frame) survives.
- **USB flashing still works** after an OTA update: `tools/flash.sh` writes
  the app to `ota_0` and clears `otadata`, so the board boots what was just
  flashed rather than the OTA slot.
- **Identity and settings** (NVS on the ESP32, LittleFS on the ESP8266) are
  never touched by an update.

## Releasing

Normally through GitHub (`.github/workflows/firmware.yml`): bump
`FW_VERSION` (`firmware/main/app.h` for both ESP32 boards,
`firmware8266/src/app.h` for the ESP8266) in a pull request; the workflow
builds every board on the PR, and when it merges it signs and publishes each
board whose version isn't published yet. Test an ESP8266 change on the desk
frame by USB before merging its bump: there is no rollback there.

From the Actions tab, *Run workflow* on `main` releases one board, or with
*select* points a board at an already published version (going back).

The signing key is the `OTA_SIGNING_KEY` secret of the repository's
`firmware` environment, which only runs from `main` can read. Only the
release job sees it, and that job runs no build code: it signs the images
the build jobs produced. Anyone who can push to `main` (or approve a change
to the workflow) can therefore have an image signed; that is the same group
who can change the firmware source, so it adds nothing they couldn't
already do.

By hand, with the key in `~/.config/photopainter/ota-signing-key.pem` (or
`OTA_SIGNING_KEY` naming the file):

```sh
nix develop -c tools/release-fw.sh xiao13in3e                 # or photopainter
nix develop .#esp8266 -c tools/release-fw.sh esp8266-bwr42
tools/release-fw.sh <board> --select <version>                # go back to a published version
```

Frames pick a release up at their next cold boot or about an hour later.
Pressing a frame's reset button makes it check now.

## Tested (December 2026)

On the XIAO (Sienna) and the ESP8266 (Mini2):

| case | XIAO | ESP8266 |
| --- | --- | --- |
| normal update | 1.2 MB in ~20 s, confirmed after reporting in | 565 KB in ~30 s |
| image signed with another key | refused by `esp_ota_end` ("signature bad") | refused by `Update.end` ("Signature verification failed") |
| image that crashes at startup | bootloader went back; `firmwareRollback` reported; version skipped | n/a (no rollback) |

The tests found and fixed: the image's embedded version must be
`FW_VERSION` (the build now sets `PROJECT_VER` from it, and the release tool
checks it), the attempt count must survive until the new image confirms
itself, and on the ESP8266 the download's TLS buffers must be freed before
reporting. They also exposed two older ESP8266 problems, fixed in the same
releases: an out-of-memory abort in TLS setup on cold boots (Firestore
requests now use an 8 KB receive buffer, falling back to 16 KB), and wakes
lost when NTP was slow (the clock is now carried across deep sleep in RTC
memory).

The first release through the workflow found one more: 0.3.8 kept its
clock in the first 128 bytes of RTC user memory, where the ESP8266 core's
bootloader expects its "copy the new image" command. Saving the clock just
before the post-update restart erased the command, so the frame rebooted
into the old image and downloaded the update again, in a loop. Our RTC data
now starts at byte 128, and the attempt count is only cleared once the new
version is running, so an install that doesn't take stops after 3 tries.
0.3.8 itself can't install updates; a frame on it needs one USB flash.

## Not in this version

Staged rollouts and per-frame versions (one board = one version for now;
every board type has one frame), the Raspberry Pi frame, and showing the
published version beside the running one on the admin site.
