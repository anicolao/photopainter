# Frame ownership and secrets (design)

Frames get an owner. A frame is claimed at setup by someone who can see its
panel. After that, everything about the frame (what it shows, its history,
its settings) is visible to and editable by the owner only. The owner can give
the frame secrets, such as a Google Photos album link, through the registry,
encrypted so that only the frame can read them. To move a frame to another
owner, the owner factory-resets it from the admin site, and the frame starts
again as if freshly flashed.

The components keep their jobs:

- **Registry** (admin site + Firestore in photopainter-anicolao): frames,
  owners, content URLs, encrypted secrets. It knows nothing about photos.
- **Frame firmware**: shows its content URL. It sends its secrets only to the
  site they belong to, and keeps content fetched with secrets private.
- **Content services** (e.g. the photo function): get what they need from the
  request (the frame's identity, its secrets, query-string settings). No
  per-frame configuration lives in them.

## Today, for comparison

- The album link is a Secret Manager secret in hm-anicolao
  (`GPHOTOS_ALBUM_URL`): one album for the whole service. The function decides
  which frames get photos (`functions/src/config.ts` `FRAMES`).
- The registry is open: any signed-in (anonymous) visitor can read every
  frame's events, telemetry and images, and append user events (rename, content
  URL) for any frame.
- The photo endpoint's address is built into the firmware
  (`CONFIG_PP_PRIVATE_CONTENT_URLS`) and the admin site (`privacy.ts`) so that
  photos are never uploaded or shown.

## Identities

- **Owners** sign in to the admin site with Google. Anonymous sign-in goes
  away for people: an anonymous identity belongs to one browser and can't
  really own anything.
- **Frames** keep their Firebase anonymous identities (photopainter-anicolao).
  A frame's ID (its anonymous UID) is its registry ID, as now.
- **Frame encryption key**: on first connecting (and after a factory reset) a
  frame generates a P-256 key pair; it waits for Wi-Fi because the ESP32's
  random numbers need the radio on. The private key stays in NVS. The public
  key is in every `wifiConnected` event (`data.encKey`, uncompressed point,
  base64).

## Claiming

1. When a frame is online and has no owner, it makes a one-time claim code
   (6 upper-case letters, about 28 bits) and writes
   `claimOffers/{frameId} = { codeHash: sha256("<frameId>:<code>"), expiresAt }`
   (24 h). Only the frame itself may write its offer. It renews the offer when
   it expires, and deletes it once claimed.
2. The frame shows the code on its **Connected** screen, as text and as a QR
   code of `https://anicolao.github.io/photopainter/claim#f=<frameId>&c=<code>`.
   The part after `#` never leaves the browser. Seeing the panel is the proof
   of ownership. A frame only offers itself while it shows the Connected
   screen (no content URL yet); frames already showing content are claimed
   during migration (below).
3. The owner opens the link, signs in with Google, and the site creates
   `owners/{frameId} = { owner: <uid>, claimedAt, code }`. The rules allow this
   only if no owner exists, `hashing.sha256("<frameId>:<code>")` matches the
   offer's hash, and the offer hasn't expired. No server is involved.
4. The frame sees its owner document on its next wake (it may read its own),
   deletes the offer, and the Connected screen stops showing the code.

Frame IDs aren't visible to anyone but the owner (below), so a stranger has
neither the ID nor the code of an unclaimed frame. Guessing a code would take
millions of attempts at a frame ID they don't have, within 24 hours.

## Everything owner-only

New rules (sketch):

```
function ownerOf(frameId) { return get(/databases/$(db)/documents/owners/$(frameId)).data.owner; }
function canSee(frameId) { return request.auth.uid == frameId || request.auth.uid == ownerOf(frameId); }

match /owners/{frameId}      { read: owner or the frame; create: claim rule above; delete: owner; no update }
match /claimOffers/{frameId} { read: none; create/update/delete: the frame itself }
match /events/{id}           { read: canSee(resource.data.frameId)
                               create: frame events as now (frameId == auth.uid);
                                       user events only by ownerOf(frameId) }
match /telemetry/{id}        { read: canSee(...); create: as now }
match /images/{id}           { read: any signed-in owner; create: as now }
```

- **Queries:** every query must filter on `frameId ==`, so that the rules can
  check it. The frames already do (ESP32, ESP8266 and Pi all query
  `frameId == <own uid>, type == contentUrlSet`), so these rules don't break
  existing firmware. The admin site lists `owners where owner == me`, then
  queries each frame.
- **Images** stay content-addressed and shared between frames, which caches
  well. Any signed-in owner may read them. That's not a leak: reading one
  needs its hash, which only someone who has (or had) the same image knows,
  and private content is never uploaded.
- **Unclaimed frames** write events as now, but nobody can read them. After
  the claim, the owner sees the full history from the frame's first boot.

## Secrets

- **Setting one** (admin site, owner only): the browser encrypts the value to
  the frame's `encKey`, using an ephemeral P-256 ECDH key, HKDF-SHA256 and
  AES-256-GCM. The HKDF info is `"pp-secret-v1|<frameId>|<origin>|<name>"`, so
  a ciphertext can't be moved to another frame, site or name. The browser
  writes an event:
  `secretSet { origin: "https://us-central1-hm-anicolao.cloudfunctions.net", name: "album", epk, iv, ct }`.
  `secretDeleted { origin, name }` removes one. The site never shows secret
  values: an owner can replace one, not read it back.
- **The frame** reads its `secretSet` and `secretDeleted` events on wake (with
  its content-URL query; new events only), decrypts them with its private key,
  and keeps the plaintext in NVS. A secret it can't decrypt (written for an
  older key) is reported (`secretFailed`) and ignored.
- **Using them:** for a content URL whose origin has secrets, the frame sends
  each one as `X-Frame-Secret-<name>: <value>`, plus
  `Authorization: Bearer <ID token>`. It never puts them in the URL, and never
  sends them to any other origin, redirects included.
- **Privacy:** content fetched from an origin with secrets is private: it is
  never uploaded, and the admin site says "private: shown only on the frame".
  This replaces the hard-coded `CONFIG_PP_PRIVATE_CONTENT_URLS` and
  `privacy.ts` lists.
- **Note:** the ID token lets its holder read that frame's registry data
  (encrypted secrets included, which it can't decrypt) and write events as the
  frame. Only origins the owner gave secrets to receive it.

## The photo function afterwards

- **Album link:** it takes the link from `X-Frame-Secret-album`. The link is
  itself the permission (a Google share link lets anyone view the album), so
  there's no allow-list: `GPHOTOS_ALBUM_URL` and `FRAMES` go away.
- **Checks:**
  - It verifies the frame's ID token, as now.
  - It checks that the frame has an owner (one read of `owners/{frameId}`),
    so strangers can't use it as a free dithering service. This needs
    `roles/datastore.viewer` on photopainter-anicolao for the function's
    service account.
- **Settings** (orientation, schedule, tuning, panel) come from the query
  string, with panel-type defaults from code. A fingerprint of the settings
  goes into the cache key and the ETag, so editing the URL redraws the current
  photo with the new settings.
- **Albums are now per request**, so the manifest and prepared images are
  keyed by a hash of the album link (`albums/<hash>/…`) and refreshed on
  demand when older than 15 minutes. `syncAlbum` refreshes albums requested in
  the last few days. Rotation state stays per frame. Logs carry only hashes,
  never the link.

## Factory reset

- **Requesting one:** the owner clicks **Factory reset** on the frame's admin
  page and confirms (it says what is lost). This writes a `factoryReset` user
  event, owner-only.
- **The frame** sees it on its next wake (same query as its content URL;
  events newer than its last boot), then:
  1. writes `factoryResetDone`;
  2. erases its NVS: Wi-Fi networks, Firebase identity, encryption key,
     secrets, content URL cache, screen record. The firmware and OTA state
     stay;
  3. restarts into setup mode with the first-boot setup screen, exactly as
     freshly flashed. On reconnecting it gets a **new** anonymous identity and
     key, and offers a new claim code.
- **The old identity's** history stays readable by the old owner, who can
  remove it from their list. Nobody can act as that identity any more, because
  its refresh token was erased.
- **Physical reset** stays available for a frame its owner can't reach:
  `tools/flash.sh --full` already erases NVS.
- **ESP8266 frames:** the same, by erasing their settings and identity.
  **Pi frame:** being retired; not covered.

## Migration

1. Firmware with claim offers, `encKey` in boot events, secrets and factory
   reset, released to the ESP32 and ESP8266 boards. Old frames keep working:
   nothing is locked yet.
2. Admin site with Google sign-in, claim page, frame list from `owners`,
   secrets and factory reset.
3. Claim the existing frames: a one-time script with your own credentials
   writes `owners/` documents for them directly (a frame showing content
   doesn't display a claim code). Clearing a frame's content URL would also
   bring up its Connected screen with a code.
4. Set Sienna's album secret from the admin site; check the frame sends it
   (photo function logs a hash).
5. Deploy the photo function reading the header (falling back to
   `GPHOTOS_ALBUM_URL` while frames migrate), then remove the fallback, the
   secret and `FRAMES`.
6. Deploy the owner-only rules last, once every frame is claimed. From then
   on, unclaimed frames are invisible until claimed.

## Decided

- Images stay content-addressed and shared, readable by any owner.
- Claim codes: 6 upper-case letters, valid 24 h.
- No sharing of frames with other accounts.
