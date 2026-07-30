# Over-the-air updates

## One-time USB reflash

Enabling OTA changed the flash layout. The single `factory` partition was
replaced by `otadata` plus two app slots, and the application moved from
`0x10000` to `0x20000`:

| Partition  | Type | Offset     | Size       |
|------------|------|------------|------------|
| `nvs`      | data | `0x9000`   | `0x6000`   |
| `otadata`  | data | `0xF000`   | `0x2000`   |
| `phy_init` | data | `0x11000`  | `0x1000`   |
| `ota_0`    | app  | `0x20000`  | `0x1F0000` |
| `ota_1`    | app  | `0x210000` | `0x1F0000` |

A device running an older build therefore has to be flashed once over USB —
bootloader, partition table and application together. The build that turns OTA
on cannot itself arrive over OTA. Use the web flasher on the project's GitHub
Pages site, or `idf.py flash`.

`nvs` keeps its offset and size, so stored WiFi credentials, targets and the PSK
survive as long as the flash is not fully erased. The old `phy_init` data sits
where `otadata` now lives; its checksum will not validate, and the bootloader
correctly falls through to `ota_0`.

## What the device trusts

The device asks `api.github.com` for the latest release of the repository named
in `firmware/main/ota_version.h`, and reads exactly one field out of the answer:
`tag_name`. It builds the download URLs itself from the compiled-in repository
slug and asset names, so a hostile or misconfigured response can at most name a
different tag of this same repository — and an older tag is refused by the
upgrade-only comparison.

The install order matters:

1. Fetch the signature first. A release published without one costs nothing.
2. Stream the image into the inactive slot, hashing the bytes as they are
   written, so the signature covers what actually landed in flash.
3. `esp_ota_end()` — validates the image, but deliberately does **not** make it
   bootable.
4. Verify the ECDSA P-256 signature against the public key embedded in the
   running image.
5. Confirm the new image's own app descriptor reports the tag it was published
   under.
6. Only then `esp_ota_set_boot_partition()`, and restart.

This is why the raw `esp_ota_*` API is used instead of `esp_https_ota()`: that
function finishes the transaction and switches the boot partition itself, which
leaves no point at which a signature can be checked first.

Any failure aborts the write, so a partially downloaded image is never bootable.

## Rollback

A freshly installed image boots as `PENDING_VERIFY`. It confirms itself once the
local subsystems are up — NVS, the LED, auth and button drivers, the WiFi
supervisor, the OTA worker and a readable app descriptor — and explicitly **not**
on connectivity. If any of those fail to start, the image stays unconfirmed and
the bootloader rolls back on the next restart, which is what an image that broke
the WiFi stack or the updater deserves.

Connectivity is deliberately left out of that list. An image that boots during an
access point outage is still a healthy image; rolling it back because the network
is down would be exactly wrong, and the firmware already restarts itself after
fifteen minutes offline.

`/api/v1/ota/status` reports `pending_verify` and, separately,
`network_validated`, so it is still visible whether the network has been proven
since the boot.

## API

| Method | Path                  | Response | Notes |
|--------|-----------------------|----------|-------|
| `GET`  | `/api/v1/ota/status`  | `200`    | Current state, versions, progress |
| `POST` | `/api/v1/ota/check`   | `202`    | Queued; poll status |
| `POST` | `/api/v1/ota/update`  | `202`    | Queued; runs its own check first |

All three require authentication. A second request while an operation is running
is refused with `409`, as is a WiFi credential change during an install —
dropping the link mid-download would abort it.

`POST /api/v1/ota/update` always re-checks before installing, so it never acts on
a stale result.
