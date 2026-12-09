# MusicHA firmware v2.6.0
Version string: `2.6.0` (`FIRMWARE_VERSION`). Target chip: ESP32-P4, 16 MB flash, partition table `default_16MB.csv`
(application slots of 0x640000 bytes).
Checksums: see `SHA256SUMS.txt` (`shasum -a 256 -c SHA256SUMS.txt`).
## Files
| File | Role | Size (bytes) | Board |
|---|---|---|---|
| `firmware-4inch.bin` | OTA image (application only) | 2854240 | 4" board, chip revision below v3 (v0.x, v1.0, v1.3) |
| `firmware-4inch-r3.bin` | OTA image (application only) | 2856016 | 4" board, chip revision v3.x |
| `firmware-7inch.bin` | OTA image (application only) | 2908000 | 7" board, chip revision below v3 |
| `factory-esp32_4inch-v2.6.0.bin` | Factory image (bootloader, partition table, otadata, application) | 2919776 | 4" board, chip revision below v3 |
| `factory-esp32_4inch_r3-v2.6.0.bin` | Factory image | 2921552 | 4" board, chip revision v3.x |
| `factory-esp32_7inch-v2.6.0.bin` | Factory image | 2973536 | 7" board, chip revision below v3 |
Factory images are written at offset `0x0` over USB-C and replace everything in flash except NVS (unless you erase first).
OTA images keep settings. No `.elf` or `.map` files are shipped.
Build memory use (linker report): 4": RAM 33148 B, flash 2744035 B; 4" r3: RAM 160908 B, flash 2751836 B; 7": RAM 35240 B, flash 2803904 B.
## Chip revision v1.3
There is no separate v1.3 file. A v1.3 chip belongs to the pre-rev3 family (v0.x to v1.99), so it uses
`firmware-4inch.bin` (4" board) or `firmware-7inch.bin` (7" board), and the matching `factory-esp32_4inch-v2.6.0.bin` or
`factory-esp32_7inch-v2.6.0.bin`. The build environment `esp32_4inch_v13` is a named build target for that hardware. It uses
the same libraries, board definition, 360 MHz CPU clock and flash/PSRAM settings as `esp32_4inch`, plus the define
`SONOS_SILICON_V13=1`. Its output is published under the `firmware-4inch.bin` name. The `firmware-4inch.bin` in this
release comes from `esp32_4inch`; the `esp32_4inch_v13` build (2854512 bytes) is not shipped as a separate file.
Never flash `firmware-4inch-r3.bin` to a v1.3 chip.
## What is in this release
- Wi-Fi: the saved password is kept, Settings > WiFi > Reconnect rejoins in one tap, Wi-Fi power save is never enabled, and a Restart button sits at the foot of the settings rail.
- Sonos link reliability: link state (OK, Slow, Reconnecting, Lost) with a probe before a loss is declared, back-off retries, a supervisor that no longer cycles Wi-Fi for a silent speaker, and six link entities in Home Assistant Debug information.
- Amber player relayout: larger volume ring above the tiles, clock on top, artwork under it, and favorites in place of the artwork when idle.
- Time zone and units from the public IP address (ip-api.com), with manual override and a switch to turn the lookup off.
- Home Assistant control over ESPHome (play, pick music and room, volume), with Noise NNpsk0 encryption required for control.
- Everything else is as in 2.5.1. Auto-update checks the `NickBNY/MusicHA-ESP32` releases (Stable channel only, installs only when idle).
- Update path: panels on 2.5.1 are offered 2.6.0 automatically, or via Settings > Firmware Update > Check for Updates.
- Reproducibility: the images were built with `-ffile-prefix-map`, `-fdebug-prefix-map` and `-fmacro-prefix-map` mapping the build directory to `/home/builder`, so no local paths are embedded.
## Warnings
- A chip at revision v3.x must never receive the pre-rev3 image, and a pre-rev3 chip must never receive the r3 image. The image header does not enforce this. Check the revision first (see FLASHING.md).
- The board has two USB-C ports and only one talks to a computer.
- Nothing in this release was run on hardware. The images are built only; the host tests (747 cases) passed. Home Assistant control has not been tried against a real Home Assistant.
- ESPHome / Home Assistant integration, Debug and UPnP event subscriptions are off by default. ESPHome and Debug are enabled in Settings; UPnP event subscriptions have no Settings switch and need a build with `-DSONOS_EVENTS_DEFAULT_ON=1`.
- The LVGL -O2 build option is off in these images.
