# Fleet admin site and event log

The admin / health-check site lives at <https://anicolao.github.io/photopainter/>.
It lists every frame that has reported, lets you rename a frame and set the URL
it should fetch images from, and shows each frame's event history and log.

## Event sourcing

Firestore holds **only immutable events**; nothing is ever updated or deleted.
Every value the UI shows (a frame's name, content URL, last-seen time, health,
battery) is computed by replaying events (`web/src/lib/projection.ts`). An event
records something that cannot be recomputed later:

| Source | Type | Facts |
| --- | --- | --- |
| frame | `boot` | cold boots only: firmware/IDF version, reset reason, battery mV/%, USB power, charging, display geometry, short device ID, AXP2101 power on/off latches, whether the PMIC kept power through the restart (`pmicKept`, from a marker in its scratch registers) and what the frame was doing then (`pmicPrev`: awake/asleep), and a crash summary (task, PC, backtrace) if the previous run panicked |
| frame | `wifiConnected` | cold boots only: SSID, RSSI, channel, IP, time to connect |
| frame | `displayRefreshed` | which screen, success, duration; for `content`: URL, image ID (`images/<id>`, the PNG if ≤ 64 KB), size, fetch time, server's suggested wake, battery icon colour drawn over it |
| frame | `contentFailed` / `contentRecovered` | a content problem (URL, HTTP status, message), reported once; and its end |
| user | `renamed` | new name |
| user | `contentUrlSet` | URL (empty clears it) |
| user | `removed` / `restored` | — (hides the frame from the list until it reports again / shows it) |
| frame (telemetry) | `status` | once per wake (and every 15 min while awake): battery, USB, charging, RSSI, free heap, dropped log count; wake kind, wakes since cold boot, connect time, time awake, upcoming sleep; wakes since the last report that couldn't get online (`missedWakes`, `missedWhy`) |
| frame (telemetry) | `log` | ESP_LOGW/ESP_LOGE lines (rate-limited to 20/min) and notable info lines |

Two collections, same document shape:

```text
events/{id}      low volume; replayed in full by the UI
telemetry/{id}   high volume; read per frame, newest first, with a limit
  schema: 1
  frameId        frame's Firebase anonymous UID
  type, source   'frame' | 'user'
  actor          writer's UID (must equal request.auth.uid)
  receivedAt     server timestamp (must equal request.time): the ordering key
  clientTime     writer's clock at the event, when known (optional)
  bootId         frame only: random per boot, groups events from one boot
  uptimeMs       frame only: ms since boot when the event happened
  data           type-specific map
```

Ordering is `receivedAt`, then document ID. Events from the frame are created
with a client-chosen random ID and `currentDocument.exists = false`, so a retry
after a lost acknowledgement cannot duplicate an event. The UI drops any
malformed document rather than guessing.

A frame appears in the list once it has sent a frame-sourced event. User
events for an ID that has never reported are kept and applied if it reports.

Health is about communication, not proof of life. The expected interval is
the sleep the frame announced in its latest status (else 15 min): **online**
if it reported within that plus 3 min, **quiet** within three intervals plus
3 min, otherwise **overdue**.

## Wake cycle

(ESP32 PhotoPainter. The ESP8266 frame follows the same cycle with its own
limits, see `firmware8266/README.md`; the Raspberry Pi frame in `pi/` is mains
powered and never sleeps, but checks its content on the same schedule.)

A cold boot (power button, USB plug, flash) reports `boot` and
`wifiConnected`, shows content, then stays awake 2 minutes for the local web
UI. After that the frame deep-sleeps; each timer wake connects, checks the
content URL (conditional GET; the panel is only redrawn when the image or
the battery icon colour changes), sends one `status` record, waits for its
reports to be delivered and sleeps again: for the server's `X-Next-Wake-In` if
that is sooner (the hm weight chart asks for 07:00, then every 15 or 10
minutes until the day's reading is in), else for its own heartbeat of 3 hours,
moved to the nearest whole hour. If Wi-Fi is unavailable, the frame shows
the setup screen, saying until when setup is open and when it opens next, and
opens setup for 10 minutes (30 after a cold boot; a visitor keeps it open),
then sleeps until the next whole hour and tries again.

## Identity and security

- A frame signs up as a Firebase anonymous user on first connection (REST
  `accounts:signUp`) and keeps the refresh token in NVS (`cloud` namespace).
  Its UID is its frame ID. Reflashing the app keeps it; erasing NVS creates a
  new frame. If the refresh token is revoked, the frame registers a new identity.
- The browser also uses a persistent anonymous identity; there is no sign-in screen.
- Rules (`firebase/firestore.rules`): signed-in users can read everything; a
  frame can only append frame events with its own UID; any signed-in user can
  append `renamed` / `contentUrlSet` / `removed` / `restored`; everything is append-only and validated.
- **Current limitation:** anyone who opens the site can read all frames' events
  (including Wi-Fi SSIDs and LAN IPs) and rename or reconfigure any frame.
  Device claiming / ownership is still to be designed.

## Firebase resources

- Project **photopainter-anicolao**, Firestore `(default)` in `nam5`, anonymous auth enabled.
- `firebase/client-config.json` and the constants in `firmware/components/cloud/cloud.c`
  are the public web config; they carry no administrative credential.

## Develop and deploy

```sh
nix develop .#web            # node 24, firebase-tools, JDK 21
cd web && npm ci
npm run dev                  # http://127.0.0.1:8771
npm test                     # projection/parsing unit tests
npm run test:rules           # rules against the Firestore + Auth emulators
npm run check                # svelte-check / TypeScript
npm run deploy:firebase      # rules, indexes, auth providers
npm run build && npm run deploy:pages   # manual publish of web/build (keeps PR previews)
```

The Pages workflow (`.github/workflows/pages.yml`) checks, tests and publishes
the site: every push to `main` replaces `https://anicolao.github.io/photopainter/`,
and each pull request gets a preview at `https://anicolao.github.io/photopainter/pr<N>/`
(rebuilt on every push, removed when the PR closes). Previews use the production
Firebase project. `version.json` in each records the source commit and run.
