# PhotoPainter firmware for the 4.2" black/white/red frame (ESP8266)

The same frame design as `firmware/` (Wi-Fi setup portal with a QR code on the
panel, event reporting to the admin site, content from a URL set there),
ported to a 4.2" 400×300 black/white/red e-paper panel driven by Waveshare's
**e-Paper ESP8266 Driver Board**.

## Build and flash

Everything comes from the flake: the ESP8266 Arduino core 3.1.2 and its
toolchain are pinned there (no Arduino IDE or board manager downloads).

```sh
nix develop .#esp8266 -c tools/build8266.sh                       # build
nix develop .#esp8266 -c tools/build8266.sh backup /dev/cu.usbserial-XXXX backup.bin
nix develop .#esp8266 -c tools/build8266.sh flash  /dev/cu.usbserial-XXXX
```

`flash` writes the app only; settings on the filesystem survive. Make a
`backup` of a board's original firmware before the first flash (the whole
4 MB; it may contain Wi-Fi credentials, so keep it out of the repository).
Restore it with `esptool --chip esp8266 -p PORT write-flash 0 backup.bin`.

## How it differs from the ESP32-S3 PhotoPainter

- **RAM.** The ESP8266 has about 30 KB of heap with Wi-Fi up and a TLS
  connection takes most of it, so a 30 KB framebuffer can't live in RAM. The
  frame is a file on flash (`/fb.bin`, 2 bits per pixel): screens are drawn
  into it 50 rows at a time, the PNG decoder streams rows into it, and the
  panel driver reads it back once per colour plane.
- **Images.** Content must be an indexed PNG of exactly 400×300 at 1 or 2 bits
  per pixel, compressed with a zlib window of 4 KB or less (inflate runs
  through a small circular dictionary). The hm chart's `target=bwr42` makes
  exactly that (512-byte window). Anything else is reported as a content
  error on the admin site, saying why.
- **TLS.** Certificates are checked against a few embedded roots (Google
  Trust Services R1/R4 for Firebase and Cloud Functions, ISRG X1/X2 for Let's
  Encrypt), taken from the nixpkgs CA bundle by `tools/gen8266.py`.
- **Power.** It runs from a battery and deep-sleeps between checks (GPIO16
  is wired to RST on this board, so the RTC timer wakes it). A timer wake goes
  straight to the saved network, checks the content (304 if unchanged),
  reports one status record and sleeps again: about 15 s awake, every 3
  hours on the hour, or sooner when the server's `X-Next-Wake-In` asks
  (never past the chip's own deep-sleep limit, about 3.5 h). Without Wi-Fi
  the frame shows the setup screen, saying until when setup is open and when
  it opens next: 10 minutes (30 after a reset), then again at the next whole
  hour, every hour, trying the saved networks first. Press the reset button
  to get the setup screen at any time.
- **Battery.** Wire the cell's + through a **120k** resistor to header
  **J4 pin 1 (A0)**. The board already has 220k (R13) and 100k (R17) from
  there to the ADC and ground, so the ADC (0–1.0 V) sees the cell ÷ 4.4: a
  full 4.2 V cell gives 0.95 V. Boot and status records carry `batteryMv`,
  `batteryPercent` (resting Li-ion curve) and `batteryRaw` (0–1023, to
  calibrate `BATT_DIVIDER_X1000` against a meter). With nothing wired the
  board's 100k holds A0 near 0 and no battery is reported. (The chip's
  internal supply reading, `supplyMv` before 0.3.11, is gone: it only works
  with A0 unconnected.) Updates wait while the battery is below 3.6 V.
- **Memory.** TLS needs ~25 KB of contiguous-ish DRAM; long-lived data (trust
  anchors, tokens, queued reports, image uploads) lives in the second heap in
  IRAM (`mmu=4816H`), and BearSSL's 6 KB stack is allocated once at boot.
- **Updates.** Over the air from the admin site (`docs/OTA_DESIGN.md`):
  signed images, checked first thing once online on a cold boot and every
  12th wake, only with the battery at 3.6 V or more. A wake stuck for 180 s
  is cut short and reported by the next one (`wakeDeadline`). There's no rollback: test an ESP8266 release on a frame on
  the desk first.
- **TLS memory.** A connection with BearSSL's default 16 KB receive buffer
  plus its certificate context is ~24 KB of the ~28 KB free; Firestore
  requests use 8 KB (Google sizes records to the data) and fall back to
  16 KB if a server needs it.
- **Time.** Certificates need the time; NTP sometimes answers too slowly for
  a short wake, so the clock is saved in RTC memory before deep sleep and
  restored on waking.
- **Panel controller.** Waveshare's original 4.2" (B) uses a UC8176, the V2 an
  SSD1683; the driver detects which from the BUSY line's idle level after
  reset and reports it in each `displayRefreshed` event (`controller`).

## Wiring (fixed on the driver board)

| Signal | GPIO |
|---|---|
| BUSY | 5 |
| RST | 2 |
| DC | 4 |
| CS | 15 |
| CLK | 14 (HSPI) |
| DIN | 13 (HSPI) |

## Layout

- `firmware8266.ino` → `src/app.cpp`: boot, Wi-Fi, setup mode, main loop
- `src/epd.*`: panel driver and the flash-backed frame
- `src/png.*`: streaming PNG decoder
- `src/content.cpp`, `src/cloud.*`, `src/portal.cpp`, `src/screens.cpp`,
  `src/store.*`: as in `firmware/`, adapted to the Arduino core
- `src/font_*.h`: generated by `tools/gen_font.py` (sizes for 400×300)
- `src/index_html.h`, `src/certs.h`: generated by `tools/gen8266.py`
- `src/vendor/`: cJSON (MIT), Nayuki's QR code generator (MIT), miniz inflate (MIT)
