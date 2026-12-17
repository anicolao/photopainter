# PhotoPainter e-ink firmware

Replacement ESP-IDF firmware for the Waveshare ESP32-S3 PhotoPainter
(7.3" 800×480 Spectra 6 panel). The same firmware also builds for a Seeed XIAO
ESP32S3 driving a Waveshare 13.3" e-Paper HAT+ (E) (1200×1600 Spectra 6); see
"Other boards" below. See `docs/DESIGN_DISCUSSION.md` for the design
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
  red < 30%), and deep-sleeps between checks: every 3 hours on the hour, or sooner when the
  content server's `X-Next-Wake-In` asks. See the wake cycle in `docs/ADMIN.md`.

Over-the-air updates: see `docs/OTA_DESIGN.md`. Not yet: longer sleeps.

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

For the XIAO + 13.3" board, prefix `BOARD=xiao13in3e` (first time:
`BOARD=xiao13in3e tools/flash.sh --full`); for the XIAO + 5.65" board,
`BOARD=xiao5in65f`.

Deployed frames update themselves over the air from signed releases: bump
`FW_VERSION` in a PR and the Firmware workflow publishes it on merge (see
`docs/OTA_DESIGN.md`). USB-flashed apps are signed too, with
`~/.config/photopainter/ota-signing-key.pem` (keep a backup).

If the chip stops responding over USB, put it in download mode: power it fully
off, hold BOOT while powering on, then release BOOT.

## Layout

- `firmware/components/epd` – Spectra 6 panel drivers: `epd.c` (7.3", pins/init from Waveshare's BSP), `epd_13in3e.c` (13.3" HAT+)
- `firmware/components/pmic` – AXP2101 rails, battery voltage/percentage
- `firmware/components/gfx` – text (generated DejaVu bitmap fonts) and QR codes
- `firmware/components/cloud` – Firebase anonymous auth + Firestore event outbox
- `web/` – SvelteKit admin site; `firebase/` – rules, indexes, client config
- `functions/` – private photos from a Google Photos album for the 13.3" frame (`docs/GOOGLE_PHOTOS_DESIGN.md`)
- `firmware/main` – Wi-Fi manager, saved networks (NVS), portal, screens
- `firmware/partitions.csv` – 16 MB: NVS, two 4 MB OTA slots, 8 MB storage (`partitions-8mb.csv` for the XIAO)
- `tools/gen_font.py` – regenerate fonts: `nix develop .#tools -c python3 tools/gen_font.py $DEJAVU/DejaVuSans.ttf font_sans20 20`

## Other boards

`CONFIG_PP_BOARD_*` (menu "PhotoPainter frame") picks the board. The default is
the PhotoPainter; `sdkconfig.defaults.xiao13in3e` selects:

**Seeed XIAO ESP32S3 (Sense) + Waveshare 13.3" e-Paper HAT+ (E)**: 1200×1600
portrait Spectra 6 split across two controllers (`components/epd/epd_13in3e.c`),
8 MB flash (`partitions-8mb.csv`: two 3 MB OTA slots), 8 MB octal PSRAM. Power
(Seeed schematic, XIAO ESP32-S3 Sense rev 1.3): an SGM40567 linear Li-ion
charger at 110 mA from USB, with power path (USB feeds the board through a
Schottky diode while a P-MOSFET disconnects the battery), and an SGM6029 buck
to 3.3 V rated 600 mA, shared by the ESP32 and the panel. The battery is not
wired to any GPIO and there is no fuel gauge, so the firmware has no battery
readings or battery icon unless a divider is added. The panel's supply is
switched by the HAT's PWR line and held off through deep sleep. Content URLs must serve a
1200×1600 indexed PNG. Wiring (HAT wire → XIAO pad, GPIO):

| HAT+ | XIAO | GPIO | |
| --- | --- | --- | --- |
| VCC | 3V3 | | |
| GND | GND | | |
| DIN | D10 | 9 | SPI MOSI |
| SCLK | D8 | 7 | SPI SCK |
| CS_M | D5 | 6 | left half |
| CS_S | D4 | 5 | right half |
| RST | D3 | 4 | |
| DC | D7 | 44 | unused by this panel, held low |
| BUSY | D1 | 2 | low = busy |
| PWR | D0 | 1 | high = panel powered |

D2 (GPIO3) is the microSD chip select on the Sense expansion board, which
shares D8/D9/D10 with the panel; the firmware drives it high so the card ignores
the panel's traffic.

**Seeed XIAO ESP32S3 + Waveshare 5.65" e-Paper HAT (F)** (`sdkconfig.defaults.xiao5in65f`):
600×448 7-colour ACeP (`components/epd/epd_5in65f.c`, the same command
sequence as the Pi frame's `pi/epd5in65f.py`), same XIAO flash, PSRAM and power
circuit as above; the plain XIAO ESP32S3 is enough (no Sense board needed).
The HAT has no power switch: between refreshes the panel controller is in deep
sleep, with RST held high. Content URLs must serve a 600×448 indexed PNG in the
ACeP reference colours (the hm chart with `target=acep565`); unlike the Pi frame
it doesn't fit or dither other images. Wiring:

| HAT | XIAO | GPIO | |
| --- | --- | --- | --- |
| VCC | 3V3 | | |
| GND | GND | | |
| DIN | D10 | 9 | SPI MOSI |
| CLK | D8 | 7 | SPI SCK |
| CS | D5 | 6 | |
| DC | D4 | 5 | |
| RST | D3 | 4 | |
| BUSY | D1 | 2 | high = idle |

Battery: a cell on the XIAO's BAT pads, and a divider to read it: 1 MΩ from
BAT+ to D9 (GPIO8), 1 MΩ from D9 to GND, and 100 nF (ceramic) from D9 to GND.
The firmware reads it at each wake (`CONFIG_PP_BATTERY_ADC_GPIO`,
`CONFIG_PP_BATTERY_DIVIDER_X1000`), reports `batteryMv`/`batteryPercent` and
shows the battery icon. Without a cell, on USB alone, the reading is whatever
the charger's output does; set `CONFIG_PP_BATTERY_ADC_GPIO=-1` for a frame
with no divider. The same divider on D9 works for the 13.3" frame once fitted
(its defaults leave the reading off).

## Stock firmware backup

`backup/photopainter_stock_16MB.bin` is a full 16 MB read of the device as
shipped (not committed to git; keep a copy elsewhere). It was checked against
the device with `esptool verify_flash`. Its SHA-256 is in `backup/SHA256SUMS`, and
`backup/stock_partitions.csv` is its partition table (an eFuse summary is kept locally, uncommitted). The
board has no secure boot or flash encryption.

## Hardware notes (verified on this unit)

- ESP32-S3R8: 8 MB **octal** PSRAM, 16 MB flash, USB-Serial/JTAG console.
- Panel SPI: DC 8, CS 9, SCK 10, MOSI 11, RST 12, BUSY 13 (low = busy).
- AXP2101 on I2C SDA 47 / SCL 48 (0x34). DCDC1 is the 3.3 V rail (ESP32, SD
  card, SHTC3, RTC); ALDO4 is the panel's EPD_VCC and must be on before it
  will refresh; ALDO3 feeds the audio codecs and microphones, which share the
  PMIC's I2C bus and clamp it low when unpowered, so ALDO3 must stay on;
  ALDO1 and ALDO2 are unconnected. The PMIC keeps its rails through ESP deep
  sleep: our firmware turns ALDO1-2 off on every wake and ALDO4 off before
  sleeping. If ALDO3 is ever off, the PMIC is unreachable until it is power
  cycled (hold PWR to turn the frame off, then on again). An idle SD card draws
  from DCDC1 all the time; leave the slot empty on battery.
- Full colour refresh: about 20 s.
