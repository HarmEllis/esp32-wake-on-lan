# AGENTS.md

Working notes for this repository. Read this before making changes.

## Layout

- `firmware/` — ESP-IDF 5.5 application for the ESP32 (plain CMake, not
  PlatformIO or Arduino). `firmware/main/` holds all sources.
- `firmware/test/` — host unit tests for the OTA trust anchor, built on the
  ESP-IDF `linux` target. No hardware needed.
- `webapp/` — Preact + Vite single-page app, deployed to GitHub Pages. Includes
  a WebSerial flasher (`FirmwareFlash.tsx`).
- `.github/workflows/ci.yml` — the pre-merge gate.
- `.github/workflows/build-firmware.yml` — the release pipeline.
- `docs/OTA_SIGNING.md` — how the signing keys work.

## Building

The firmware builds in a container, so no local ESP-IDF install is required:

```bash
docker run --rm -v "$PWD/firmware:/project" -w /project \
    espressif/idf:release-v5.5 \
    bash -c '. /opt/esp/idf/export.sh >/dev/null && idf.py build'
```

Host tests:

```bash
docker run --rm -v "$PWD/firmware:/project" -w /project/test \
    espressif/idf:release-v5.5 bash -c \
    '. /opt/esp/idf/export.sh >/dev/null && \
     idf.py --preview set-target linux && idf.py build && \
     ./build/ota_version_host_test.elf'
```

The container writes `build/` as root. Remove it from inside a container rather
than with `sudo` on the host.

Webapp: `cd webapp && npm ci && npm run build` (`build` runs `tsc` first, so it
is also the typecheck).

## Constraints that are easy to break

- **The WiFi supervisor owns the driver.** `wifi.c` runs one task that is the
  only caller of every mutating `esp_wifi_*` operation. Do not call
  `esp_wifi_connect()`, `esp_wifi_disconnect()`, `esp_wifi_scan_start()` or
  `esp_wifi_set_config()` from anywhere else — including event handlers, where a
  connect blocks scanning and therefore breaks roaming. Talk to it through the
  message queue.
- **Nothing may give up on the network.** There is no retry cap by design. If
  you add a failure path, route it through `fail_attempt()` so the outage clock
  and the 15-minute recovery restart still apply.
- **Flash offsets are duplicated.** `firmware/partitions.csv` and `OFFSETS` in
  `webapp/src/components/FirmwareFlash.tsx` must agree, or the web flasher
  writes the app to the wrong address.
- **Long work never runs in the httpd task.** Both the WiFi reconnect and the
  OTA install are queued; the handler answers 202 or 200 and returns.
- **`ota_version.c` stays free of `esp_*`.** The host tests link it directly.

## Release And Tag Prep

When asked to prepare or create a release tag, complete every step below before
the tag exists.

1. Find the previous tag with `git describe --tags --abbrev=0`, then review
   `git log --oneline <previous-tag>..HEAD` and
   `git diff --stat <previous-tag>..HEAD`.
2. Update `CHANGELOG.md`:
   - add a section at the top as `## [x.y.z] - YYYY-MM-DD`
   - open with a short prose summary, then group entries under `Added`,
     `Changed` and `Fixed` where that fits
   - add the comparison link at the bottom, `<previous-tag>...v<x.y.z>`
3. Bump `webapp/package.json` (and keep `webapp/package-lock.json` in sync — both
   the top-level `version` and `packages[""].version`). The firmware version is
   **not** stored anywhere: `CONFIG_APP_PROJECT_VER_FROM_CONFIG` is off, so IDF
   bakes `git describe` into the app descriptor. The tag is the only source of
   truth.
4. Verify before tagging:
   - build the firmware in the container and confirm `esp32-wol.bin` leaves at
     least 64 KiB of headroom in the `0x1F0000` slot
   - run the host tests
   - `cd webapp && npm run build`
   - confirm `partitions.csv` still has `otadata`, `ota_0` and `ota_1`
5. Keep the release edits commit-ready, but do not push the tag yet.
6. **Ask the user before pushing.** Only proceed on explicit approval.
   - push a release branch and merge it to `main` through a PR
   - wait for `CI` to pass on the merged `main` commit; if it fails or is
     cancelled, stop — do not tag and do not create a release
   - create a GitHub **draft** release for `v<x.y.z>` on that commit, using the
     new changelog section as the body but without the `## [x.y.z] - ...`
     heading. Keep the summary paragraph above any `### Added` headings, and end
     with
     `**Full Changelog**: https://github.com/HarmEllis/esp32-wake-on-lan/compare/<previous-tag>...v<x.y.z>`
   - the draft must exist first: `build-firmware.yml` only generates notes when
     no release is present, so a curated draft would otherwise be replaced
   - only then create and push the tag
   - `build-firmware.yml` re-checks the tag format, refuses a tag ref that does
     not exist, requires a successful `CI` run on that exact commit, and refuses
     to publish without a valid signature. It uploads `firmware-esp32.bin`,
     `firmware-esp32.sig`, `bootloader-esp32.bin`,
     `partition-table-esp32.bin` and `SHA256SUMS`
   - `deploy-webapp.yml` then deploys Pages, triggered by the published release
   - publish the draft only after both workflows have succeeded
7. If the user does not approve, stop after the local commit and say plainly
   that nothing was pushed, tagged or drafted.

`OTA_SIGNING_KEY` must be present as a repository secret. Without it the release
job fails on purpose: an unsigned release is one every device refuses.

## Version Format

- Git tags: `v0.1.0`.
- `webapp/package.json`: plain semver, `0.1.0`.
- The device compares versions numerically and installs upgrades only, so a tag
  must be strictly `vMAJOR.MINOR.PATCH`.
