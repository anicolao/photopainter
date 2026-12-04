# E-ink display firmware and management — discussion summary

## 1. Goal and architectural philosophy

Create generic, replaceable firmware for assembled, battery-powered e-ink displays such as the Waveshare PhotoPainter and Seeed Studio reTerminal E series. The device should behave as a programmable network-attached display, rather than a product tied to a proprietary application or cloud service.

The display firmware should not need to understand the application it serves. A content server generates the image and determines when the device should wake again. This allows the same firmware to support calendars, personal dashboards, charts, status displays, photographs, and other uses without recompiling it.

The device normally spends almost all of its time in deep sleep. Being asleep is expected behavior, not a loss of availability. It must be reachable while being configured and communicate with its management and content servers whenever it wakes.

## 2. Hardware discussed

The original target is the Waveshare PhotoPainter, particularly the newer ESP32-S3 version with an E Ink Spectra 6 color panel. Its photographic color reproduction was disappointing, but it is suitable for typeset documents, charts, and dashboard content.

The discussion identified the following alternative assembled devices. Prices are approximate USD figures quoted during the conversation, not verified current offers; specifications and individual board revisions should be checked before implementation or purchase.

| Device | Display | Approximate price discussed | Notes |
| --- | --- | ---: | --- |
| Waveshare PhotoPainter (newer model) | 7.3 in, 800 × 480, Spectra 6 color | $83 | Existing target; distinguish from the older seven-color ACeP model. |
| Seeed reTerminal E1001 | 7.5 in, 800 × 480, monochrome/grayscale | $69 | Partial refresh; potentially well suited to text-heavy dashboards. |
| Seeed reTerminal E1002 | 7.3 in, 800 × 480, Spectra 6 color | $99 | Closest PhotoPainter alternative; ESP32-S3, integrated battery, finished enclosure. |
| Seeed reTerminal E1003 | 10.3 in, 1872 × 1404, grayscale touchscreen | $136–160 | Higher resolution for documents and dense dashboards. |
| Seeed reTerminal E1004 | 13.3 in, 1600 × 1200, Spectra 6 color | $280 | Larger color display. |
| Elecrow CrowPanel e-paper | Smaller 4.2 and 5.79 in monochrome models | $27–32 | Lower-cost option; may require a separate battery or additional integration. |

The E1001/E1002 were discussed as white, photo-frame-like devices with integrated 2,000 mAh batteries, USB-C, a stand and wall mounting. Unlike a design with no accessible controls, these boards reportedly have three physical buttons and a power switch. A button or switch can therefore provide a useful hardware-specific recovery mechanism, but the generic provisioning experience should not depend on one being available.

The newer PhotoPainter and E1002 were identified in the discussion as using the same GDEP073E01 panel. If confirmed for the actual units, they can share server-side image generation, palette and dithering, and potentially much of the display driver. GPIO assignments, controller setup, power sequencing, battery measurement and wake controls remain board-specific. The six native Spectra 6 colors are black, white, red, yellow, green and blue; color refresh takes on the order of 15–20 seconds and is not normally partial. Exact timings and supported modes need hardware verification.

Expose display capabilities to the server: resolution, orientation, native palette or grayscale depth, supported image formats, and partial-refresh capability. Keep hardware-specific details behind a small board/display abstraction.

## 3. Device registration and management

The DiceTower project provides a useful precedent: it uses Firebase anonymous authentication, persists an identity across restarts, creates a named device record keyed by its UID, and allows observers to discover devices and their event streams. It uses periodic heartbeats to infer availability.

Adapt the registration model for sleeping displays, without adopting DiceTower's continuous heartbeat policy. Firebase is a candidate management backend, not a mandatory dependency of the content protocol.

Proposed management record:

- Stable device ID and human-readable name.
- Model, board revision, firmware version, and display capabilities.
- Configured content URL and configuration revision.
- Battery percentage, charging/external-power status where available.
- Last check-in, last successful content refresh, and expected next wake time.
- Current status, recent errors, and pending firmware update information.

On first successful network connection, the device should register itself and become discoverable. If not yet configured, it should advertise that it is awaiting configuration, remain awake for a bounded configuration window, and accept its name and content URL through the management interface or local provisioning interface. On subsequent wakes it should check for updated configuration, apply it safely, and report status.

Persist the identity, network credentials and last valid management configuration independently of firmware slots. A temporary management-server outage should not prevent a previously configured display from fetching content from its cached URL. Distinguish local Wi-Fi setup from remote device claiming/management; the final authorization and ownership mechanism is not yet decided. DiceTower-style anonymous authentication is a useful starting point, but management writes and private content should be restricted to authorized owners/devices.

### Availability semantics

A device is healthy while it is asleep if it checked in successfully and has not missed its scheduled next check-in (allow a grace period for clock drift and network delays). The server should distinguish:

- Awake and awaiting configuration.
- Awake and refreshing/updating.
- Sleeping normally until a known time.
- Late or missed check-in.
- Degraded (last check-in succeeded but content or another operation failed).
- Last reported critically low battery, if applicable.

A missing check-in indicates overdue communication, not proof that a device is physically dead.

## 4. Server-driven content and sleep protocol

The device is configured with a URL. On each normal wake it should connect to a known Wi-Fi network, check management configuration when possible, fetch content from the URL, update the display if needed, report the result and the next expected wake, then deep-sleep.

The content response supplies two essential things:

1. The image to display, generated to suit the particular panel.
2. The next wake-up time or sleep duration chosen by the content provider.

An image response with an HTTP header specifying the next refresh interval is one possible simple protocol. A JSON manifest containing an image URL and next wake time is another. The exact wire format, field names, absolute versus relative time, image formats and cache semantics remain to be defined. An absolute UTC timestamp is useful for management, while a validated relative delay is convenient for the ESP32 sleep timer. Conditional requests or image digests could avoid unnecessary full refreshes.

The server can schedule a weather dashboard every 30 minutes, a calendar just before an appointment, or a weight-tracking display once per day. The firmware is application-independent. Enforce reasonable local minimum/maximum wake intervals, a fallback retry schedule, and timeouts to avoid a faulty server causing a tight loop or indefinite unreachability. Store and report the actual next scheduled wake after applying those safeguards.

## 5. First boot, Wi-Fi connection and local provisioning

### Desired normal connection sequence

Maintain a persistent list of known Wi-Fi networks and credentials, not just one SSID. On waking:

1. Scan for visible SSIDs.
2. If any known network is present, try to connect (try other visible known networks if appropriate).
3. If none is found, wait approximately three seconds and rescan. Use bounded attempts/timeouts for association failures as well.
4. If there are no saved credentials, no known networks are visible after retry, or connection attempts fail, enter local provisioning/recovery mode.

This covers both an unconfigured device and a device moved to a new location or experiencing an outage.

### Provisioning mode

Start a temporary, device-specific Wi-Fi access point and serve a configuration website locally. Display a standard Wi-Fi QR code containing the access point's SSID, security type and password so a phone can join easily. Prefer a protected setup AP with unique credentials; never expose saved home-network passwords on the e-ink screen.

Use captive-portal detection to attempt to open the configuration page automatically. Since automatic opening is not guaranteed on iPhone or Android, print an explicit fallback URL such as `http://192.168.4.1/` alongside the QR code. Standard Wi-Fi QR codes do not provide a broadly supported "join and then open this URL" field.

The configuration page should list nearby Wi-Fi networks discovered by the device, let the user select one, and request the password. Support manual SSID entry for hidden networks. It should also allow the user to inspect and manage saved networks, rescan, test new credentials, and initiate appropriate reset/recovery actions. Preserve previously working credentials; commit new credentials only after successful validation or clearly report an untested configuration.

The user should not need a dedicated phone app or a physical on-device interface. Everything interactive can be in the web portal reached through the QR code. If hardware buttons are available, they are optional shortcuts rather than prerequisites.

Two possible convenience enhancements discussed, not core requirements:

- Wi-Fi Easy Connect (DPP) on compatible Android devices and supported ESP32-S3 firmware. Check the actual configurator/enrollee support and interoperability before relying on it; no general iPhone equivalent was established in the discussion.
- Import a QR image containing credentials from the phone's saved Wi-Fi network settings (for example, the iPhone Passwords app where supported). The portal could decode the screenshot locally, avoiding manual password entry. Treat such QR images as sensitive credentials and do not upload them to an external service.

## 6. Diagnostic display during setup and network failure

The e-ink display itself should explain the problem, rather than merely showing a QR code. Show:

- A clear reason for entering setup: first boot/no saved networks, saved networks not found, connection failure, etc. Avoid claiming a password was rejected unless the failure is known to be authentication-related.
- Nearby visible SSIDs the device does not have credentials for, optionally with signal strength.
- Saved SSIDs that were not found, and saved networks that were visible but failed to connect, as separate categories.
- The setup AP QR code, its human-readable SSID, and the fallback URL.
- Battery percentage, and charging/power status if supported.
- The next expected wake or next setup availability window when the device will sleep.
- Instructions specific to the hardware for forcing an immediate boot/wake, if possible (power switch, reset/wake button, or power cycling where it actually works).

Label the network list and battery reading with the last scan/check time when useful: e-ink retains old information while the radio and processor are asleep. The screen must not imply the temporary AP is continuously active when it is not.

## 7. Power budgeting and recovery windows

Do not stay awake indefinitely in Wi-Fi failure mode on battery power. Equally, do not enter indefinite sleep with an inaccessible configuration portal when there is no physical recovery control.

The proposed starting policy was:

- First provisioning/failure window: approximately 30 minutes with the AP available.
- Extend the window when the user is actively configuring the device, subject to a battery reserve and hard safety limit.
- If unused, sleep for approximately five minutes, wake, retry known networks, and if still unsuccessful reopen the same setup AP for approximately two minutes.
- Repeat, with longer sleeps or shorter AP windows as the battery gets low. Keep QR credentials stable across recovery cycles so users do not have to scan a new code each time.
- On external power, configuration mode can remain available for longer, potentially indefinitely.
- A deliberate force-wake/restart should reopen the initial configuration window, rather than waiting for the next scheduled wake. Distinguish a timer wake from a manual restart.

These timings are proposals to tune on hardware. With a nominal 2,000 mAh battery and an assumed 100–150 mA average setup-mode draw, continuous setup would consume roughly 2.5–3.75% of a full battery in 30 minutes, or 5–7.5% in an hour. This is an engineering estimate only, not a measured AP-mode current. The illustrative two-minute-on/five-minute-off retry cycle would still consume significant energy over multiple days; add progressively longer backoff and a critical battery cutoff rather than leaving that duty cycle unchanged indefinitely.

Before battery exhaustion, deliberately refresh to a low-battery screen showing the last known battery percentage and a clear charging instruction. Reserve enough energy to complete the refresh. E-ink preserves the final image after shutdown, making this especially valuable. For devices with a built-in battery, unplugging USB may not actually reboot the device; the force-wake instructions must be validated for each board.

## 8. Failure modes outside provisioning

| Failure | Desired response |
| --- | --- |
| No known Wi-Fi network visible, or association fails | Retry briefly, then present the diagnostic setup screen and temporary AP according to the recovery schedule. |
| Management server unavailable | Use last valid cached configuration and continue to the content server if possible. Report the error when management connectivity returns. |
| Content server unreachable or returns an error | Preserve the last good display and schedule a bounded retry with backoff. |
| Invalid/incomplete/incompatible image | Validate before beginning a refresh; preserve the last good image and report the failure. |
| Missing or unreasonable wake instruction | Use a firmware-defined fallback and clamp the resulting sleep interval. |
| Power loss during refresh | If sufficient persistent storage is available, retain a known-good image that can be restored on the next successful boot. Do not promise atomic physical panel refresh. |
| Critically low battery | Display the low-battery notice while there is sufficient energy, then minimize activity or shut down safely. |
| Failed OTA | Continue running the previous image or let the bootloader roll back if the candidate firmware fails validation. |

Do not overwrite useful dashboard content for transient content-server errors unnecessarily; a diagnostic screen is particularly valuable when local user intervention is required (Wi-Fi provisioning or charging).

## 9. Native firmware and OTA updates

Prefer native C/C++ with ESP-IDF. The ESP32-S3 supports a bootloader-managed A/B OTA mechanism, so use the platform's existing features rather than building a custom bootloader.

Initial installation may require USB flashing and a custom partition table. Reserve sufficient flash for two complete firmware images, OTA metadata, and separate persistent configuration/data partitions. Back up the stock firmware before replacing it if retaining a recovery path to the vendor firmware matters; confirm the exact board's flash layout, flash capacity, and security settings first.

Proposed OTA sequence:

1. Device checks in and reports its installed firmware version.
2. Management server optionally specifies a desired compatible version and authenticated download location.
3. Device checks battery level, available power and hardware compatibility before updating.
4. Download firmware over HTTPS to the inactive OTA partition; verify image integrity and authenticity. Require cryptographically signed release artifacts and appropriate ESP-IDF verification configuration.
5. Mark the candidate boot partition and reboot into it.
6. Run bounded health checks, including recovery/configuration and communication paths as appropriate. Mark the new application valid only after successful checks.
7. If it crashes or resets before confirmation, or explicitly rejects itself, bootloader rollback restores the previous valid image when rollback is configured. Use a watchdog/deadline so a hung candidate cannot remain unconfirmed forever. Avoid rolling back solely because of an unrelated temporary Internet outage.

An ordinary content server should not be implicitly authorized to install arbitrary firmware. Management/OTA authorization, signature verification, release channels, and staged rollout should be separate from image delivery. Preserve network credentials, device identity and configuration across upgrades and rollbacks; migrations need to remain compatible with the previous version.

This makes it possible to maintain a fleet of displays at different locations without repeated physical access once the initial installation is complete.

## 10. Related projects and shared components

The discussion identified a common architectural philosophy across three projects:

- **DiceTower:** Firebase-backed named devices, discovery and event streams; useful reference for the display management plane.
- **espnowcam:** Generic ESP32-S3 camera firmware in native C/ESP-IDF, with a camera hardware abstraction, QR-based Wi-Fi provisioning, local AP/web configuration, NVS credential storage, HTTP endpoints, and mDNS discovery. This is on the `bootstrap` branch; generic config, ESP-NOW and OTA were still planned rather than implemented. Its host tests, QEMU/mock-hardware setup and Nix development environment are relevant precedents.
- **Nestbox:** Solar/battery-powered remote camera nodes with an existing MicroPython ESP-NOW mesh. Its networking, image forwarding and topology requirements differ from a display's ordinary Wi-Fi/HTTP requirements and are outside this document's scope.

A shared native ESP32 platform library could eventually provide Wi-Fi configuration, device identity, management client, safe credential persistence, health reporting, watchdog/recovery, battery-aware scheduling, and A/B OTA. Keep application and transport modules separate: e-ink display rendering and scheduled HTTP fetching versus camera capture and, where required, mesh transport. Avoid making ESP-NOW a dependency of the e-ink project just because it is useful elsewhere.

## 11. Open implementation decisions and validation

- Choose the initial hardware revision and verify its GPIO mapping, panel driver, flash capacity, battery sensing, deep-sleep current and physical wake options.
- Define a versioned content protocol, image format/palette handling, cache validation, and sleep scheduling bounds.
- Define management backend, device claiming/ownership, authentication, and configuration update semantics.
- Choose local provisioning AP security, captive portal behavior, and network-list UI; test on iPhone and Android.
- Measure actual AP-mode, connection, refresh and sleep energy use. Tune timeout/backoff and low-battery thresholds accordingly.
- Define OTA partition layout, signing, health confirmation, rollback, persistent-data migration and staged rollout policies.
- Exercise first boot, moving between networks, bad credentials, no Internet, missing servers, corrupt images, unexpected resets, depleted battery and failed OTA on real hardware.
- Consider whether a common platform library should be extracted early or only after camera and display implementations reveal the genuinely reusable parts.

## References discussed

- Seeed reTerminal E1002 hardware documentation: https://wiki.seeedstudio.com/getting_started_with_reterminal_e1002/
- DiceTower registration and stream design: https://github.com/anicolao/dicetower/blob/main/docs/FIREBASE.md
- DiceTower native registration implementation: https://github.com/anicolao/dicetower/blob/main/apps/ios/DiceTower/CloudTowerService.swift
- ESPNowCam bootstrap branch: https://github.com/anicolao/espnowcam/tree/bootstrap
- ESPNowCam implementation status: https://github.com/anicolao/espnowcam/blob/bootstrap/FIRMWARE_TODO.md

This document captures the design discussion, not a completed implementation or independently verified hardware specification. Suggested timings, protocols and backend choices are starting points unless explicitly described as requirements.
