# PhotoPainter e-ink firmware

Replacement ESP-IDF firmware for the Waveshare ESP32-S3 PhotoPainter
(7.3" 800×480 Spectra 6 panel). See `docs/DESIGN_DISCUSSION.md` for the design
background.

## Current stage

- Boots, enables the AXP2101 power rails, drives the e-paper panel.
- Tries saved Wi-Fi networks (scan, rescan once after 3 s, try visible saved
  networks strongest-first).
- If there are no saved networks or none connect, starts a WPA2 setup
  access point `PhotoPainter-XXXX` with a stable per-device password and shows
  a screen with a Wi-Fi QR code, the AP name/password, the fallback URL
  `http://192.168.4.1/`, why setup is needed, and nearby networks.
- Captive portal: a catch-all DNS server and redirect of unknown URLs so phones
  open the setup page after joining.
- Setup page: scan list, hidden-network entry, credentials tested before being
  saved, saved-network list with forget, restart.
- When connected: shows a "Connected" screen with the device's IP,
  `photopainter-xxxx.local` (mDNS) and a QR code to the same management page.
- Skips the ~20 s panel refresh if the screen content hasn't changed.

- Reports boot, Wi-Fi, display and log events to the fleet admin site at
  <https://anicolao.github.io/photopainter/> (Firestore, anonymous auth,
  event-sourced; see `docs/ADMIN.md`).

- Shows the frame's content URL (an 800×480 indexed PNG, e.g. the hm weight
  chart) with a battery icon in the lower right (green > 60%, yellow 30–60%,
  red < 30%), and deep-sleeps between checks (5 minutes for now). See the
  wake cycle in `docs/ADMIN.md`.

Not yet: longer sleeps, OTA.

Other frames using the same admin site: `firmware8266/` (Waveshare ESP8266
driver board, 4.2" black/white/red) and `pi/` (Raspberry Pi with a Waveshare
5.65" 7-colour ACeP panel).

## Build and flash

Everything comes from the Nix flake:

```sh
nix develop                       # ESP-IDF 5.5 (xtensa), esptool, idf.py
tools/flash.sh                    # build + flash app, then show the console
tools/flash.sh --full             # first flash after stock firmware
tools/flash.sh --restore          # put the stock firmware back
```

If the chip stops responding over USB, put it in download mode: power it fully
off, hold BOOT while powering on, then release BOOT.

## Layout

- `firmware/components/epd` – Spectra 6 panel driver (pins/init from Waveshare's BSP)
- `firmware/components/pmic` – AXP2101 rails, battery voltage/percentage
- `firmware/components/gfx` – text (generated DejaVu bitmap fonts) and QR codes
- `firmware/components/cloud` – Firebase anonymous auth + Firestore event outbox
- `web/` – SvelteKit admin site; `firebase/` – rules, indexes, client config
- `firmware/main` – Wi-Fi manager, saved networks (NVS), portal, screens
- `firmware/partitions.csv` – 16 MB: NVS, two 4 MB OTA slots, 8 MB storage
- `tools/gen_font.py` – regenerate fonts: `nix develop .#tools -c python3 tools/gen_font.py $DEJAVU/DejaVuSans.ttf font_sans20 20`

## Stock firmware backup

`backup/photopainter_stock_16MB.bin` is a full 16 MB read of the device as
shipped (not committed to git; keep a copy elsewhere). It was checked against
the device with `esptool verify_flash`. Its SHA-256 is in `backup/SHA256SUMS`, and
`backup/stock_partitions.csv` is its partition table (an eFuse summary is kept locally, uncommitted). The
board has no secure boot or flash encryption.

## Hardware notes (verified on this unit)

- ESP32-S3R8: 8 MB **octal** PSRAM, 16 MB flash, USB-Serial/JTAG console.
- Panel SPI: DC 8, CS 9, SCK 10, MOSI 11, RST 12, BUSY 13 (low = busy).
- AXP2101 on I2C SDA 47 / SCL 48 (0x34). ALDO rails must be switched on before
  the panel will refresh; the stock firmware turns them off before it sleeps.
- Full colour refresh: about 20 s.
