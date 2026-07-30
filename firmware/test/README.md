# Firmware host unit tests

Host-side tests for the OTA trust anchor in `firmware/main/ota_version.c`: the
upgrade-only version comparison, canonical download-URL pinning, release-tag
validation, image/tag agreement, and the streaming `tag_name` scanner that reads
the GitHub Releases response without buffering it.

`ota_version.c` has no ESP-IDF HTTP or TLS dependency, so it compiles and runs
on the ESP-IDF `linux` target without hardware.

Run it in the container the rest of the firmware is built with:

```bash
docker run --rm -v "$PWD/firmware:/project" -w /project/test \
    espressif/idf:release-v5.5 bash -c \
    '. /opt/esp/idf/export.sh >/dev/null && \
     idf.py --preview set-target linux && idf.py build && \
     ./build/ota_version_host_test.elf'
```

`app_main` exits non-zero when any Unity case fails, so the command's exit
status gates the suite. `.github/workflows/ci.yml` runs exactly this.
