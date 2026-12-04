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
| frame | `boot` | firmware/IDF version, reset reason, battery mV/%, USB power, charging, display geometry, short device ID |
| frame | `wifiConnected` | SSID, RSSI, channel, IP, time to connect |
| frame | `displayRefreshed` | which screen, success, duration |
| user | `renamed` | new name |
| user | `contentUrlSet` | URL (empty clears it) |
| frame (telemetry) | `status` | heartbeat every 15 min: battery, USB, charging, RSSI, free heap, dropped log count |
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

Health is about communication, not proof of life: **online** if the frame
reported within a heartbeat (15 min) plus 5 min grace, **quiet** within three
heartbeats, otherwise **overdue**.

## Identity and security

- A frame signs up as a Firebase anonymous user on first connection (REST
  `accounts:signUp`) and keeps the refresh token in NVS (`cloud` namespace).
  Its UID is its frame ID. Reflashing the app keeps it; erasing NVS creates a
  new frame. If the refresh token is revoked, the frame registers a new identity.
- The browser also uses a persistent anonymous identity; there is no sign-in screen.
- Rules (`firebase/firestore.rules`): signed-in users can read everything; a
  frame can only append frame events with its own UID; any signed-in user can
  append `renamed` / `contentUrlSet`; everything is append-only and validated.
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
npm run build && npm run deploy:pages   # publish web/build to gh-pages
```

After a Pages deploy, `https://anicolao.github.io/photopainter/version.json`
records the source commit.
