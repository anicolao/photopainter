# Design: a frame that shows the latest photos from a shared Google Photos album

Status: implemented December 2026 (`functions/`, firmware `CONFIG_PP_PRIVATE_CONTENT_URLS`,
admin-site placeholder). Where the build differs from the proposal below, the
"As built" section wins.

## As built

- **Hosting:** the functions run in **hm-anicolao**, not photopainter-anicolao:
  the frames' project is on the free plan, which can't run functions. They are
  a separate codebase (`photos`) beside hm's chart function, deployed from this
  repo with `firebase deploy --only functions:photos -P photos` (`.firebaserc`
  alias `photos` = hm-anicolao). Frame tokens are still verified against
  photopainter-anicolao: a second Admin app with that project ID.
- **Secret:** `GPHOTOS_ALBUM_URL` in hm-anicolao's Secret Manager.
- **Bucket:** `hm-anicolao-frame-photos`, created by the function on first use
  with uniform access and public access prevention enforced. It holds:
  - `manifest.json`: the album listing, including photo URLs;
  - `state/<frameId>.json`: the frame's rotation state;
  - `png/<frameId>/<sha256(item)[:16]>-v<prep>.png`: prepared images.
- **Configuration:** per-frame settings are in `functions/src/config.ts`, not a
  bucket object. `panel` picks the inks and colour codes (`dither.ts`
  `PANELS`): `spectra6`, or `acep7` for the 5.65" ACeP frame, whose ink
  appearance is Pimoroni's palette for that panel until it is scanned. The 13.3" frame is set up as portrait, full bleed (crop),
  America/Toronto, 3 h per photo, newest 30, 07:00–22:00.
- **Old photos:** every 100th photo shown is an old one. It must have been
  taken at least ~10 months ago, and the choice is the one taken nearest to
  today's date in an earlier year, preferring a year ago. Each old photo is
  used once before any repeats.
- **Cropping:** the photo is fetched from Google at the size that covers the
  frame (`=wW-hH`), then:
  - sideways excess is cut evenly;
  - vertical excess is cut 40% from the top and 60% from the bottom, because
    faces sit high.
- **Preparing ahead:** `syncAlbum` also prepares the current photo, the next
  one and up to four new ones. Downloading from Google sometimes takes longer
  than the frame's 30 s request timeout.
- **Unchanged photos:** the frame's request is answered with 304 before any
  image is loaded.
- **Firmware:** `CONFIG_PP_PRIVATE_CONTENT_URLS` (default: the photo
  endpoint). For those URLs only, the frame:
  - sends `Authorization: Bearer <ID token>`;
  - follows no redirects;
  - never uploads the image to Firestore. The firmware otherwise uploads any
    displayed image ≤ 64 KB for the admin-site preview, and a small dithered
    photo could qualify.
- **Admin site:** previews come from those uploaded images, not from the
  content URL. For a private content URL the site says "Private photo: shown
  only on the frame" (`web/src/lib/privacy.ts`, kept in step with the firmware
  list).
- **Trying it locally:** `GPHOTOS_ALBUM_URL=… npx tsx tools/local.ts OUT_DIR N`
  writes the first N picks and previews in the measured inks. Use private
  scratch space for OUT_DIR.

## Goal

The 13.3" frame (XIAO ESP32S3 + 13.3" Spectra 6 HAT+, 1200×1600) shows the
newest photos from a Google Photos album that family members add to from their
phones. Adding a photo to the album is the only step anyone takes; the frame
picks it up by itself.

**Privacy requirement:** the photos are seen on the frame and nowhere else. They
must not be published (no GitHub Pages, no public bucket, no public URL), must
not appear on the fleet admin site, in Firestore, or in logs, and must not be
fetchable by anyone who learns a frame's content URL.

## What Google allows (checked December 2026)

| Route | Status | Fits? |
| --- | --- | --- |
| Library API: `albums.list`, `sharedAlbums.list`, `mediaItems.search` with `photoslibrary.readonly` / `.sharing` | **Removed 31 March 2025.** These calls now return 403. Apps can only read items they uploaded themselves (`photoslibrary.readonly.appcreateddata`). | No |
| Picker API (`photospicker.mediaitems.readonly`) | Open to every developer. A person picks photos in the Google Photos UI. The app sees **only what was picked in that session**: a snapshot that never updates. Base URLs last 60 minutes and need the OAuth token. The session expires, so the app must copy the bytes. | Only with a manual pick for each new batch |
| Ambient API (made for photo frames and TVs) | Partner program only: you apply and Google accepts or not. | Not for us |
| The album's **share link** (`photos.app.goo.gl/…`) | When link sharing is on, anyone with the link can view the album without signing in. The page carries each photo's `lh3.googleusercontent.com` URL, which can be fetched at any size (`=w1600-h1600`). Not an API: Google can change the page at any time. | Automatic, but unofficial |
| Signing a headless browser into a Google account | Credentials on a server; breaks often; against the terms. | **Rejected** |

There is no longer an official way for a server to notice new photos in an
album nobody picked them from. The proposal below uses the share link, because
that is the only automatic route. It keeps the album reader behind one small
interface, with a Picker fallback that needs no change to the rest.

## Proposal

```
 phones ──add──▶ Google Photos shared album
                        │  share link (a secret, in Secret Manager)
                        ▼
  Cloud Scheduler ─▶ syncAlbum (every 15 min) ──▶ private Cloud Storage bucket
                        │  new photos: fetch at 1600 px, crop, dither, save PNG
                        ▼
  frame ──GET /photo, Authorization: Bearer <frame ID token>──▶ photo function
        ◀── chosen 1200×1600 indexed PNG (ETag, X-Next-Wake-In) ──┘
```

### 1. Album source: the share link

- **The link is a secret.** It lives in Secret Manager (`GPHOTOS_ALBUM_URL`)
  and is never put in git, Firestore, frame content URLs, or logs. Anyone
  holding it can see the whole album, so it is treated like a password.
- **Making the link:** someone with permission (the album owner, or a
  contributor if the owner allows it) turns on *Link sharing* in the album's
  options. Turning it off later stops the frame and anyone else who has the
  link. It doesn't affect the people the album is shared with.
- **What `syncAlbum` reads:** it follows the short link and parses each item's
  ID, base URL, width/height and creation time from the page's embedded data.
  It keeps the result as `manifest.json` in the private bucket. It skips
  videos. It never logs the link or item URLs; it logs only counts and item IDs
  in hashed form.
- **If parsing fails** (Google changed the page), it keeps the last manifest,
  logs an error, and the frame keeps showing photos it already has. A
  `syncFailed` status is reported (see Monitoring). Today's base URLs need no
  sign-in. The code also assumes they can expire, so a URL is used only right
  after it is read.
- **Interface:** the reader returns `[{id, created, width, height,
  fetch(size) → JPEG bytes}]`. A Picker reader (option B below) is a second
  implementation of the same interface.

### 2. Preparing images (at sync time, not per request)

For each new item:
1. **Fetch** at `=w1600-h1600` (or `=w2400-h2400` for crops), which is much
   less than the original.
2. **Orient and crop** to the frame's viewing orientation (a per-frame
   setting; see Configuration):
   - The default fills the frame, cropping the long side around the centre.
   - Option: `fit` shows the whole photo on white instead.
   - Later: face-aware cropping.
3. **Dither** with the method from `framephotos/tools/dither.py`, ported to
   TypeScript so it runs in the function:
   - Floyd–Steinberg against the 13.3" panel's measured inks.
   - Error diffused in sRGB with gamma 0.72.
   - Neutral white.
   - Weights .3/.4/.3.
   - Saturation 1.5, contrast 1.1.
   - The error is clamped to the ink range.

   One 1.92 MP pass with typed arrays should take well under a second in Node.
4. **Encode** as a 1200×1600 4-bit indexed PNG in the firmware's reference
   palette. A dithered photo compresses to about 0.3 byte/pixel (the 7.3" test
   photo was 111 KB), so about 0.6 MB. That fits the firmware's download buffer
   for this board, `EPD_WIDTH * EPD_HEIGHT / 2 + 64 KB` ≈ 1.0 MB. The function
   refuses to store anything over 950 KB; it re-dithers with a light blur, or
   falls back to the `packed4` raw framebuffer if the firmware gains support for
   it.
5. **Store** as `frames/<frameId>/<itemId>.png` in a bucket with uniform
   bucket-level access and **no public principals**. Only the functions'
   service account can read it.
6. **Removed photos:** when a photo is deleted from the album, its PNG and
   manifest entry are deleted at the next sync. When the frame stops being
   configured, a cleanup removes all of that frame's files. The bucket holds
   only dithered panel images, never originals.

### 3. Serving: `GET /photo`

- **Authentication.** The frame sends `Authorization: Bearer <Firebase ID
  token>`, the same anonymous-user token it already uses for Firestore
  (`cloud.c` keeps `s_id_token`). The function:
  - verifies the token with the Admin SDK;
  - requires its UID to be in `PHOTO_FRAMES`, a list of allowed frame IDs held
    in function config, not Firestore;
  - answers 401/403 otherwise, with no body.

  A leaked content URL is therefore useless. The admin site's anonymous users
  aren't on the list either.
- **Which photo.** A new photo is shown first. After that, the frame rotates
  through the newest *N* photos (default 30), changing every *P* (default 3
  hours), but only while people are around (07:00–22:00 local time).
  - The choice is deterministic: slot = ⌊now / P⌋. The newest photo not yet
    shown takes the slot; otherwise the slot steps through the newest *N*.
  - The state ("shown" set, last slot) lives in the bucket next to the manifest.
- **Caching:**
  - The ETag is the item ID plus the dither version, so the frame's conditional
    GET skips unchanged images, as it does for charts.
  - `X-Next-Wake-In` points at the next slot boundary, or at 07:00 overnight.
  - Every response carries `Cache-Control: private, no-store`.
- **Nothing identifying** is logged: no URLs, filenames, EXIF, or image bytes.
  The response image itself carries no EXIF.

### 4. Firmware change (small)

`content.c` adds the `Authorization` header **only** when the content URL's
host is the photo function's host:
- the host list is compiled in (`CONFIG_PP_AUTH_CONTENT_HOSTS`);
- the token is never sent to other hosts, such as the hm chart function;
- `cloud.h` gains `bool cloud_id_token(char *buf, size_t len)`, which refreshes
  the token if it has expired.

Frame reports are unchanged. `displayRefreshed` already records the URL (which
has no secret in it, e.g. `https://…/photo`) and an MD5 of the image bytes.
That MD5 reveals nothing about the photo.

### 5. Admin site

`Displayed.svelte` previews a frame's content by loading its URL in an `<img>`.
For the photo URL that request has no token and gets 401, which is exactly
what's wanted. The site should notice the photo function's host and show a
"Private photos (shown only on the frame)" placeholder instead of a broken
image. No preview of private photos is planned.

### 6. Configuration

Per frame, in function config (or a private bucket object), never Firestore:
- **album:** which secret to read, so a second album or frame can be added
  later;
- **orientation:** how the frame is mounted, `landscape` or `portrait`;
- **fit:** `crop` or `fit`;
- **rotation:** *N* and *P*;
- **quiet hours.**

The frame's content URL is set as usual from the admin site to
`https://<region>-photopainter-anicolao.cloudfunctions.net/photo`.

### 7. Where it runs

The functions run in the **photopainter-anicolao** Firebase project, next to
the frames' identities, so the Admin SDK can verify their tokens without
crossing projects:
- `syncAlbum`, on a schedule;
- `photo`, over HTTPS;
- the bucket, of the form `<project>-frame-photos`.

Cloud Functions need the Blaze plan on that project (hm-anicolao already has
it). Expected cost is close to zero: about 3,000 scheduler runs a month, a few
hundred frame requests a day, and storage in megabytes.

Code lives in this repo under `functions/` with a Nix dev shell like hm's. The
dither port has tests that compare its output with `dither.py` on a fixed image.

### 8. Monitoring

- `syncAlbum` appends a status record with counts only: `{items, new, removed,
  ok, error}`.
- That record goes in a function-only collection, or a Firestore event without
  details, if the admin site should show "album last synced 10 min ago, 214
  photos".
- Failures do not affect what the frame shows; it keeps the last good photos.

## Fallback B: Picker, if the share link stops working

If Google changes the share page beyond repair, or the family prefers not to
turn on link sharing:
- A small page, also on the admin site and requiring Google sign-in, has an
  **Add photos** button. It opens the Google Photos picker, where anyone can
  open the shared album and tick new photos.
- The server lists the picked items and copies them within the 60-minute
  window, then runs the same prepare, store and serve path.
- It's official and works with any album. The cost is a manual step, about one
  tap a week, instead of an automatic one.

The OAuth app can stay in "testing" mode with the family's accounts as test
users, since each grant is used once, right away.

## Not chosen

- **A frame that downloads from Google itself:** the ESP32 would need the
  album secret, could not dither a 1600 px JPEG well in its RAM and time
  budget, and would spend battery on it.
- **Publishing dithered images to a public URL with a hard-to-guess name**
  (like framephotos): this conflicts with the privacy requirement.
- **Another service** (a shared iCloud album, Dropbox, a NAS): possible, but it
  changes what family members do. The share link keeps their habit of adding
  to the Google Photos album.

## Risks

- **Share-page parsing breaks without warning.** The frame keeps old photos and
  sync reports the error; fallback B is ready.
- **Google may consider automated reading of share pages against its terms.**
  The volume is one page every 15 minutes for one album the family owns.
- **Link sharing exposes the album** to anyone the link reaches. It is stored
  only in Secret Manager. Turning link sharing off, then on again, gives a new
  link.
- **Device theft:** the frame's flash isn't encrypted, so a thief gets its
  refresh token and can download the current photo until the frame is removed
  from `PHOTO_FRAMES`. The same is true of the photo on the glass.

## Decisions (December 2026)

1. The album already has a share link; it is kept outside git (locally in an
   untracked `.env`; in production in Secret Manager).
2. The frame hangs portrait and photos fill it, cropped to full bleed.
3. Rotation is as proposed (newest 30, 3 h, 07:00–22:00), plus one old photo
   in every 100.
