# Changelog

All notable changes to this project are documented here.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and
this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-07-30

First tagged release, and the first that can update itself.

The device used to lose its WiFi connection and never come back — the disconnect
handler counted to ten and then gave up permanently, so any outage longer than
about thirty seconds meant unplugging the device. That is fixed, along with the
absence of any roaming behaviour on a network with more than one access point.
This release also adds signed over-the-air updates, which changes the flash
layout: **existing devices must be flashed once over USB.** The build that turns
OTA on cannot itself arrive over OTA.

### Added

- Signed OTA updates. The device reads only the release tag from the GitHub
  Releases API and builds the download URL itself from a compiled-in repository
  slug, so a hostile response can at most name a different tag of this
  repository. Updates are upgrade-only, the ECDSA P-256 signature is verified
  before the boot partition is switched, and the image's own version has to
  agree with the tag it was published under. A new image confirms itself only
  after every local subsystem has started; if one fails, the bootloader rolls
  back.
- `GET /api/v1/ota/status`, `POST /api/v1/ota/check` and
  `POST /api/v1/ota/update`. The last two answer 202 and run on a worker task;
  poll the status endpoint for progress.
- A firmware panel in the webapp settings, showing the installed and available
  versions, download progress, and a rollback warning while an image is still on
  probation.
- Roaming between access points on one SSID: every connection attempt scans and
  pins the strongest BSSID, and a live link is re-evaluated on low RSSI.
- Host unit tests for the OTA trust anchor (`firmware/test/`), run on the
  ESP-IDF `linux` target.
- `.github/workflows/ci.yml` — builds the firmware and webapp, runs the host
  tests, and enforces the OTA partition layout plus 64 KiB of slot headroom.
- `AGENTS.md` with a release runbook and the constraints that are easy to break.
- `/api/v1/health` now reports `version`, `ssid`, `bssid`, `channel`, `rssi`,
  `wifi_uptime_s`, `disconnect_count`, `reconnect_count`, `roam_count`,
  `last_disconnect_reason`, `reset_reason` and a `last_recovery` record kept in
  RTC memory across a recovery restart.

### Changed

- `wifi.c` is rewritten around a single supervisor task that owns the entire
  connection lifecycle and is the only caller of every mutating `esp_wifi_*`
  operation. Commands and driver events travel as messages on one queue.
- The partition table replaces the single `factory` partition with `otadata`
  plus two `0x1F0000` OTA slots. The application moved from `0x10000` to
  `0x20000`; the web flasher was updated to match.
- ESP-IDF 5.3 → 5.5, with managed component versions pinned exactly and
  `dependencies.lock` committed.
- `PUT /api/v1/settings/wifi` queues the reconnect instead of blocking the HTTP
  task for up to two minutes and tearing down its own connection, and now
  reports 500 or 503 rather than a false 200 when something fails. It refuses
  with 409 while a firmware install is running.
- Network services start from IP events rather than a five-second poll loop, with
  a heartbeat so no single event is load-bearing. mDNS is advertised only once
  the HTTP server is actually accepting connections.
- The release pipeline refuses to publish without a valid signature, requires the
  tag to be a real tag ref matching `vMAJOR.MINOR.PATCH`, requires a successful
  CI run on that exact commit, verifies the embedded public key against the
  committed one, and publishes `SHA256SUMS`. All actions are pinned by SHA.
- Improv reports the real firmware version from the app descriptor instead of a
  hardcoded `1.0.0`, and starts after the WiFi stack is up.

### Fixed

- The device now reconnects indefinitely. Backoff grows from one second to sixty
  and continues; the driver is restarted every six failed attempts; after fifteen
  minutes without a connection the device restarts, having first written a
  recovery record to RTC memory so `/health` can explain why.
- A flapping access point no longer resets the backoff and the outage clock on
  every cycle: an association has to hold for thirty seconds before it counts.
- `IP_EVENT_STA_LOST_IP` is handled, so the device no longer claims to be
  reachable after losing its lease while still associated.
- `esp_wifi_set_ps(WIFI_PS_NONE)` is applied on every association rather than
  only the first, so the radio does not sleep through inbound requests after a
  reconnect.
- Runtime `ESP_ERROR_CHECK` calls in the WiFi path are replaced with real error
  handling; a transient driver error no longer aborts the firmware.
- `esp_wifi_set_storage(WIFI_STORAGE_RAM)` stops the driver mirroring
  credentials into `nvs.net80211` on every reconnect.
- The DHCP hostname is the configured one instead of `espressif`, and the
  country code is set so channels 12 and 13 are not passive-only.
- `uptime_s` in `/health` is device uptime rather than time since the HTTP
  server started.
- Two dead Kconfig symbols were removed from `sdkconfig.defaults`
  (`CONFIG_HTTPD_URI_MATCH_WILDCARD`, `CONFIG_LWIP_SO_BROADCAST`); neither
  exists in ESP-IDF and both were silently ignored.

[Unreleased]: https://github.com/HarmEllis/esp32-wake-on-lan/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/HarmEllis/esp32-wake-on-lan/releases/tag/v0.1.0
