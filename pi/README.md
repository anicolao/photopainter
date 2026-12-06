# Raspberry Pi frame (Waveshare 5.65" 7-colour ACeP)

A frame client for a Raspberry Pi driving a **Waveshare 5.65" e-Paper (F)**
(600×448, 7-colour ACeP). Towards the admin site it behaves like the ESP32 and
ESP8266 firmware (`docs/ADMIN.md`): its Firebase anonymous UID is its frame
ID, it reports `boot`, `wifiConnected`, `displayRefreshed` (with the PNG),
`contentFailed`/`contentRecovered`, `status` heartbeats and warning/error
`log` lines, and it shows whatever URL was last set for it on the site.

Running on a Pi Zero W with Raspbian 9 (stretch): Python 3.5, `requests`,
Pillow, `spidev` and `RPi.GPIO` from the OS image, nothing else to install.

## Behaviour

- Mains powered, always on: every 5 minutes (sooner if the server's
  `X-Next-Wake-In` says so, never more often than once a minute) it queries
  its content URL and does a conditional GET. The panel is redrawn only when
  the image changes (ETag, then SHA-256 of the bytes), about 14 s per refresh.
- An indexed PNG of exactly 600×448 whose palette entries are the panel's
  colour codes (0 black, 1 white, 2 green, 3 blue, 4 red, 5 yellow, 6 orange —
  the hm chart with `target=acep565`) is shown exactly. Anything else Pillow
  can read is fitted to the panel (rotated if it is portrait 448×600), centred
  on white and Floyd–Steinberg dithered to the seven colours; the event then
  carries `converted: true`.
- The panel is put into deep sleep after every refresh; a panel that never
  signals ready is reported (`displayRefreshed` with `ok: false` and an
  `error`) instead of hanging the frame.
- State lives in `/var/lib/photopainter`: `identity.json` (frame UID and
  refresh token; delete it to register as a new frame) and `display.json`
  (what is on the panel). Logs: `journalctl -u photopainter-frame`.

## Wiring (BCM numbering)

| Panel | Pi pin | BCM |
| --- | --- | --- |
| VCC | 1 (3.3 V) | |
| GND | any GND | |
| DIN | 19 | 10 (MOSI) |
| CLK | 23 | 11 (SCLK) |
| CS | 24 | 8 |
| DC | 22 | 25 |
| RST | 11 | 17 |
| BUSY | 18 | 24 (high = idle) |

The same pins as Waveshare's e-Paper HATs, so a HAT plugs straight on. SPI must
be enabled (`raspi-config` → Interfaces).

## Install / update

```sh
scp -r pi pi@raspberrypi.local:
ssh pi@raspberrypi.local sudo sh pi/install.sh
```

The installer copies the client to `/opt/photopainter`, enables and restarts
`photopainter-frame.service`, and removes the 2018 `frame.sh` boot script
(which drove a 7.5" panel on the same pins) from the runlevels.
